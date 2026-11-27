// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/session.hpp"
#include "adi/ui/midi_output.hpp"
#include "app_midi_ports.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <map>
#include <optional>
#include <vector>

namespace adi::ui {

// The owner thread opens, drains and closes JUCE endpoints. The engine only
// publishes fixed-size messages and never calls into the platform MIDI API.
class MidiOutputPump final : private juce::Timer {
public:
    explicit MidiOutputPump(MidiPortHost &ports) : ports_(ports) {}
    ~MidiOutputPump() override { stopTimer(); releaseAll(); }

    void bind(engine::Session *session) {
        if (session_ == session)
            return;
        stopTimer();
        releaseAll();
        bindings_.clear();
        routes_.clear();
        session_ = session;
        updateTimer();
    }

    const MidiOutputRoute *route(std::int64_t track) const noexcept {
        const auto found = routes_.find(track);
        return found == routes_.end() ? nullptr : &found->second;
    }

    bool canChoose(std::int64_t track, const std::optional<MidiOutputRoute> &desired) {
        return session_ && (!desired || (session_->midiOutputEligible(track) &&
            resolveMidiOutput(ports_.trackOutputs(), *desired) && desired->channel >= 1 && desired->channel <= 16));
    }

    bool choose(std::int64_t track, std::optional<MidiOutputRoute> desired) {
        if (!canChoose(track, desired))
            return false;
        const auto *current = route(track);
        const std::optional<MidiOutputRoute> previous = current ? std::optional(*current) : std::nullopt;
        if (previous == desired)
            return true;
        if (desired)
            routes_[track] = std::move(*desired);
        else
            routes_.erase(track);
        if (refresh())
            return true;
        if (previous)
            routes_[track] = *previous;
        else
            routes_.erase(track);
        return false;
    }

    bool refresh() {
        retryReleaseDebt();
        if (!session_)
            return false;
        if (routes_.empty() && bindings_.empty())
            return true;
        std::vector<engine::MidiOutputDestination> destinations;
        std::map<std::int64_t, Binding> replacement;
        for (const auto &[track, route] : routes_) {
            const auto *port = resolveMidiOutput(ports_.trackOutputs(), route);
            if (!port || !session_->midiOutputEligible(track) || !session_->midiOutputAudible(track))
                continue;
            const auto opening = ports_.trackOutputOpening(port->first);
            if (opening == 0)
                continue;
            const auto previous = bindings_.find(track);
            if (previous != bindings_.end() && previous->second.port == port->first &&
                previous->second.channel == route.channel && previous->second.opening == opening) {
                replacement.emplace(track, previous->second);
            } else {
                if (++token_ == 0)
                    ++token_;
                replacement.emplace(track, Binding{port->first, route.channel, token_, opening, {}, {}});
            }
            destinations.push_back({track, replacement.at(track).token});
        }
        if (!session_->setMidiOutputDestinations(destinations))
            return false;
        for (auto &[track, active] : bindings_) {
            const auto next = replacement.find(track);
            if (next == replacement.end() || next->second.token != active.token)
                release(active);
        }
        bindings_.swap(replacement);
        if (bindings_.empty()) {
            session_->resetMidiOutput();
            (void)session_->drainMidiOutput({});
        }
        updateTimer();
        return true;
    }

    void follow(const engine::Snapshot &snapshot) {
        std::erase_if(routes_, [&](const auto &entry) { return !snapshot.findTrack(entry.first); });
        (void)refresh();
    }

    bool load(std::map<std::int64_t, TrackMidiOutput> routes) {
        routes_ = std::move(routes);
        return refresh();
    }

    void closingPort(std::string_view id) {
        for (auto &[track, binding] : bindings_)
            if (binding.port == id) {
                release(binding);
                binding.opening = 0; // stale queued attacks must not reach the next opening
            }
        updateTimer();
    }

    // One owner-thread drain, also used by the timer. Work stays bounded by the engine queue.
    void pump() {
        if (session_) {
            std::array<engine::MidiOutputEvent, 512> events;
            const auto drain = session_->drainMidiOutput(events);
            if (drain.release)
                releaseAll();
            retryReleaseDebt();
            const auto end = events.begin() + static_cast<std::ptrdiff_t>(drain.count);
            std::stable_sort(events.begin(), end, [](const auto &a, const auto &b) { return a.sample < b.sample; });
            for (auto event = events.begin(); event != end; ++event)
                send(*event);
        } else {
            retryReleaseDebt();
        }
        updateTimer();
    }

private:
    static constexpr std::array<std::uint8_t, 3> pedalControllers{64, 66, 69};
    struct Binding {
        std::string port;
        int channel;
        std::uint64_t token;
        std::uint64_t opening;
        std::bitset<128> held;
        std::bitset<pedalControllers.size()> pedals;
    };
    struct ReleaseDebt {
        std::bitset<128> notes;
        std::bitset<pedalControllers.size()> pedals;
        [[nodiscard]] bool empty() const noexcept { return notes.none() && pedals.none(); }
    };

    static std::size_t channelIndex(const Binding &binding) noexcept {
        return static_cast<std::size_t>(binding.channel - 1);
    }
    static std::uint8_t statusFor(const Binding &binding, unsigned status) noexcept {
        return static_cast<std::uint8_t>(status | channelIndex(binding));
    }

    bool pedalHeldElsewhere(const Binding &binding, std::size_t pedal) const {
        return std::any_of(bindings_.begin(), bindings_.end(), [&](const auto &entry) {
            const auto &other = entry.second;
            return other.token != binding.token && other.port == binding.port && other.channel == binding.channel &&
                   other.pedals[pedal];
        });
    }

    bool sendToOpening(const Binding &binding, unsigned family, std::uint8_t first, std::uint8_t second) {
        return binding.opening != 0 &&
               ports_.sendTrackOutput(binding.port, statusFor(binding, family), first, second, binding.opening);
    }

    ReleaseDebt &debtFor(const Binding &binding) {
        return releaseDebt_[binding.port][channelIndex(binding)];
    }

    bool hasReleaseDebt(const Binding &binding) const {
        const auto found = releaseDebt_.find(binding.port);
        return found != releaseDebt_.end() && !found->second[channelIndex(binding)].empty();
    }

    void releasePedal(Binding &binding, std::size_t pedal, std::uint8_t value = 0) {
        const bool held = binding.pedals[pedal];
        binding.pedals.reset(pedal);
        if (!pedalHeldElsewhere(binding, pedal) &&
            !sendToOpening(binding, 0xb0, pedalControllers[pedal], value) && held)
            debtFor(binding).pedals.set(pedal);
    }

    void releaseNote(Binding &binding, unsigned family, std::uint8_t key, std::uint8_t velocity) {
        const bool held = binding.held[key];
        binding.held.reset(key);
        if (!sendToOpening(binding, family, key, velocity) && held)
            debtFor(binding).notes.set(key);
    }

    void release(Binding &binding) {
        for (std::size_t pedal = 0; pedal < pedalControllers.size(); ++pedal)
            if (binding.pedals[pedal]) releasePedal(binding, pedal);
        for (std::size_t note = 0; note < binding.held.size(); ++note)
            if (binding.held[note]) releaseNote(binding, 0x80, static_cast<std::uint8_t>(note), 0);
    }

    void releaseAll() {
        for (auto &[track, binding] : bindings_)
            release(binding);
    }

    void retryReleaseDebt() {
        for (auto entry = releaseDebt_.begin(); entry != releaseDebt_.end();) {
            const auto opening = ports_.trackOutputOpening(entry->first);
            if (opening == 0) {
                ++entry;
                continue;
            }
            bool outstanding = false;
            for (std::size_t channel = 0; channel < entry->second.size(); ++channel) {
                auto &debt = entry->second[channel];
                if (debt.empty()) continue;
                for (std::size_t pedal = 0; pedal < pedalControllers.size(); ++pedal)
                    if (debt.pedals[pedal] && ports_.sendTrackOutput(entry->first, static_cast<std::uint8_t>(0xb0 | channel),
                                                                    pedalControllers[pedal], 0, opening))
                        debt.pedals.reset(pedal);
                for (std::size_t note = 0; note < debt.notes.size(); ++note)
                    if (debt.notes[note] && ports_.sendTrackOutput(entry->first, static_cast<std::uint8_t>(0x80 | channel),
                                                                  static_cast<std::uint8_t>(note), 0, opening))
                        debt.notes.reset(note);
                outstanding = outstanding || !debt.empty();
            }
            if (outstanding) ++entry;
            else entry = releaseDebt_.erase(entry);
        }
    }

    void send(const engine::MidiOutputEvent &event) {
        const auto found = std::find_if(bindings_.begin(), bindings_.end(), [&](const auto &entry) {
            return entry.second.token == event.routeToken;
        });
        if (found == bindings_.end() || event.size < 2)
            return;
        auto &binding = found->second;
        if (binding.opening == 0 || ports_.trackOutputOpening(binding.port) != binding.opening)
            return;
        const auto family = static_cast<unsigned>(event.bytes[0] & 0xf0);
        const auto key = event.bytes[1];
        const auto value = event.bytes[2];
        if (key >= binding.held.size())
            return;
        if (family == 0x80 || (family == 0x90 && value == 0)) {
            releaseNote(binding, family, key, value);
            return;
        }
        if (family == 0xb0) {
            const auto pedal = std::find(pedalControllers.begin(), pedalControllers.end(), key);
            if (pedal != pedalControllers.end()) {
                const auto index = static_cast<std::size_t>(pedal - pedalControllers.begin());
                if (value < 64) {
                    releasePedal(binding, index, value);
                } else if (!hasReleaseDebt(binding) && sendToOpening(binding, family, key, value)) {
                    binding.pedals.set(index);
                }
                return;
            }
        }
        if (hasReleaseDebt(binding) || !sendToOpening(binding, family, key, value))
            return;
        if (family == 0x90 && value != 0)
            binding.held.set(key);
    }

    void timerCallback() override { pump(); }

    void updateTimer() {
        const auto interval = !bindings_.empty() ? 1 : !releaseDebt_.empty() ? 50 : 0;
        if (interval == 0) stopTimer();
        else if (!isTimerRunning() || getTimerInterval() != interval) startTimer(interval);
    }

    MidiPortHost &ports_;
    engine::Session *session_ = nullptr;
    std::map<std::int64_t, MidiOutputRoute> routes_;
    std::map<std::int64_t, Binding> bindings_;
    std::map<std::string, std::array<ReleaseDebt, 16>> releaseDebt_;
    std::uint64_t token_ = 0;
};

} // namespace adi::ui
