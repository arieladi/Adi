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
#include <string>
#include <string_view>
#include <vector>

namespace adi::ui {

// The owner thread opens, drains and closes JUCE endpoints. The engine only
// publishes fixed-size messages and never calls into the platform MIDI API.
class MidiOutputPump final : private juce::Timer {
public:
    explicit MidiOutputPump(MidiPortHost &ports) : ports_(ports) {}
    ~MidiOutputPump() override {
        bind(nullptr);
        stopTimer();
    }

    void bind(engine::Session *session) {
        if (session_ == session)
            return;
        stopTimer();
        releaseAll(true);
        bindings_.clear();
        routes_.clear();
        session_ = session;
        pendingRefresh_ = false;
        schedulePump();
    }

    const MidiOutputRoute *route(std::int64_t track) const noexcept {
        const auto found = routes_.find(track);
        return found == routes_.end() ? nullptr : &found->second;
    }

    bool canChoose(std::int64_t track, const std::optional<MidiOutputRoute> &desired) {
        if (!session_ || !desired)
            return session_ != nullptr;
        const auto *port = resolveMidiOutput(ports_.trackOutputs(), *desired);
        if (!session_->midiOutputEligible(track) || !port || desired->channel < 1 || desired->channel > 16 ||
            (desired->mpeZone && !desired->mpeZone->valid()))
            return false;
        return std::none_of(routes_.begin(), routes_.end(), [&](const auto &entry) {
            const auto &other = entry.second;
            const auto *otherPort = resolveMidiOutput(ports_.trackOutputs(), other);
            return track != entry.first && port == otherPort &&
                   overlaps(desired->channel, desired->mpeZone, other.channel, other.mpeZone);
        });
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
        if (!session_)
            return false;
        (void)settleReleaseDebt();
        if (routes_.empty() && bindings_.empty()) {
            schedulePump();
            return true;
        }
        std::vector<engine::MidiOutputDestination> destinations;
        std::map<std::int64_t, Binding> replacement;
        for (const auto &[track, route] : routes_) {
            const auto *port = resolveMidiOutput(ports_.trackOutputs(), route);
            const auto opening = port ? ports_.trackOutputOpening(port->first) : 0;
            if (!opening || releaseDebt_.contains(port->first) ||
                !session_->midiOutputEligible(track) || !session_->midiOutputAudible(track) ||
                route.channel < 1 || route.channel > 16 || (route.mpeZone && !route.mpeZone->valid()))
                continue;
            if (std::any_of(replacement.begin(), replacement.end(), [&](const auto &entry) {
                    const auto &other = entry.second;
                    return port->first == other.port && overlaps(route.channel, route.mpeZone, other.channel, other.zone);
                }))
                continue;
            const auto previous = bindings_.find(track);
            if (previous != bindings_.end() && previous->second.port == port->first &&
                previous->second.channel == route.channel && previous->second.zone == route.mpeZone &&
                previous->second.opening == opening) {
                replacement.emplace(track, previous->second);
            } else {
                if (++token_ == 0)
                    ++token_;
                replacement.emplace(track, Binding{port->first, route.channel, route.mpeZone, opening, token_});
            }
            destinations.push_back({track, replacement.at(track).token, route.mpeZone});
        }
        if (!session_->setMidiOutputDestinations(destinations))
            return false;
        for (auto &[track, active] : bindings_) {
            const auto next = replacement.find(track);
            if (next == replacement.end() || next->second.token != active.token)
                release(active, true);
        }
        bindings_.swap(replacement);
        if (bindings_.empty()) {
            session_->resetMidiOutput();
            (void)session_->drainMidiOutput({});
        }
        schedulePump();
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
            if (binding.port == id && binding.opening != 0) {
                release(binding, true);
                binding.opening = 0;
            }
        schedulePump();
    }

    // One owner-thread pass. The timer and the fixed-port fixture use the same drain.
    void pump() {
        const bool settled = settleReleaseDebt();
        if (session_ && (pendingRefresh_ || settled))
            pendingRefresh_ = !refresh();
        if (session_ && !bindings_.empty()) {
            std::array<engine::MidiOutputEvent, 512> events;
            const auto drain = session_->drainMidiOutput(events);
            if (drain.release)
                releaseAll();
            const auto end = events.begin() + static_cast<std::ptrdiff_t>(drain.count);
            std::stable_sort(events.begin(), end, [](const auto &a, const auto &b) { return a.sample < b.sample; });
            for (auto event = events.begin(); event != end; ++event)
                send(*event);
        }
        schedulePump();
    }

private:
    struct Binding {
        std::string port;
        int channel;
        std::optional<engine::MpeOutputZone> zone;
        std::uint64_t opening;
        std::uint64_t token;
        std::array<std::bitset<128>, 16> held{};
        std::array<std::bitset<16>, 3> pedals{};
        bool mpeConfigured = false;
    };

    struct ReleaseDebt {
        std::array<std::bitset<128>, 16> held{};
        std::array<std::bitset<16>, 3> pedals{};
        std::bitset<16> zones{};

        bool empty() const noexcept {
            return std::none_of(held.begin(), held.end(), [](const auto &notes) { return notes.any(); }) &&
                   std::none_of(pedals.begin(), pedals.end(), [](const auto &pedal) { return pedal.any(); }) &&
                   zones.none();
        }
    };

    static unsigned channelMask(int channel, std::optional<engine::MpeOutputZone> zone) noexcept {
        if (zone && zone->valid()) {
            const auto members = static_cast<unsigned>(zone->memberCount);
            const auto contiguous = (1u << (members + 1)) - 1u;
            return zone->upper ? contiguous << (15u - members) : contiguous;
        }
        return channel >= 1 && channel <= 16 ? 1u << static_cast<unsigned>(channel - 1) : 0u;
    }

    static bool overlaps(int first, std::optional<engine::MpeOutputZone> firstZone,
                         int second, std::optional<engine::MpeOutputZone> secondZone) noexcept {
        return (firstZone || secondZone) && (channelMask(first, firstZone) & channelMask(second, secondZone)) != 0u;
    }

    static std::uint8_t statusFor(std::size_t channel, unsigned status) noexcept {
        return static_cast<std::uint8_t>(status | static_cast<unsigned>(channel));
    }

    bool heldElsewhere(const Binding &binding, std::size_t channel, std::size_t note) const {
        return std::any_of(bindings_.begin(), bindings_.end(), [&](const auto &entry) {
            const auto &other = entry.second;
            return other.token != binding.token && other.port == binding.port &&
                   other.opening == binding.opening && other.held[channel][note];
        });
    }

    bool pedalHeldElsewhere(const Binding &binding, std::size_t pedal, std::size_t channel) const {
        return std::any_of(bindings_.begin(), bindings_.end(), [&](const auto &entry) {
            const auto &other = entry.second;
            return other.token != binding.token && other.port == binding.port &&
                   other.opening == binding.opening && other.pedals[pedal][channel];
        });
    }

    static constexpr std::array<std::uint8_t, 3> pedalControllers{64, 66, 69};

    bool sendReleaseDebt(const std::string &port, std::uint64_t opening, ReleaseDebt &debt) {
        if (opening == 0)
            return false;
        const auto write = [&](std::size_t channel, unsigned family, std::uint8_t key, std::uint8_t value) {
            return ports_.sendTrackOutput(port, statusFor(channel, family), key, value, opening);
        };
        for (std::size_t channel = 0; channel < debt.held.size(); ++channel) {
            for (std::size_t pedal = 0; pedal < pedalControllers.size(); ++pedal) {
                if (!debt.pedals[pedal][channel])
                    continue;
                if (!write(channel, 0xb0, pedalControllers[pedal], 0))
                    return false;
                debt.pedals[pedal].reset(channel);
            }
            auto &held = debt.held[channel];
            if (held.none())
                continue;
            for (std::size_t note = 0; note < held.size(); ++note) {
                if (!held[note])
                    continue;
                if (!write(channel, 0x80, static_cast<std::uint8_t>(note), 0))
                    return false;
                held.reset(note);
            }
        }
        for (std::size_t manager = 0; manager < debt.zones.size(); ++manager) {
            if (!debt.zones[manager])
                continue;
            if (!write(manager, 0xb0, 101, 0) || !write(manager, 0xb0, 100, 6) ||
                !write(manager, 0xb0, 6, 0) || !write(manager, 0xb0, 101, 127) ||
                !write(manager, 0xb0, 100, 127))
                return false;
            debt.zones.reset(manager);
        }
        return true;
    }

    bool settleReleaseDebt() {
        bool settled = false;
        for (auto at = releaseDebt_.begin(); at != releaseDebt_.end();) {
            if (sendReleaseDebt(at->first, ports_.trackOutputOpening(at->first), at->second)) {
                at = releaseDebt_.erase(at);
                settled = true;
            } else {
                ++at;
            }
        }
        return settled;
    }

    void release(Binding &binding, bool disconnect = false) {
        ReleaseDebt released;
        for (std::size_t channel = 0; channel < binding.held.size(); ++channel) {
            for (std::size_t pedal = 0; pedal < pedalControllers.size(); ++pedal) {
                if (binding.pedals[pedal][channel] && !pedalHeldElsewhere(binding, pedal, channel))
                    released.pedals[pedal].set(channel);
                binding.pedals[pedal].reset(channel);
            }
            auto &held = binding.held[channel];
            if (held.none())
                continue;
            for (std::size_t note = 0; note < held.size(); ++note)
                if (held[note] && !heldElsewhere(binding, channel, note))
                    released.held[channel].set(note);
            held.reset();
        }
        if (disconnect && binding.zone && binding.mpeConfigured) {
            released.zones.set(binding.zone->masterChannel());
            binding.mpeConfigured = false;
        }
        if (released.empty())
            return;
        auto &debt = releaseDebt_[binding.port];
        for (std::size_t channel = 0; channel < debt.held.size(); ++channel)
            debt.held[channel] |= released.held[channel];
        for (std::size_t pedal = 0; pedal < pedalControllers.size(); ++pedal)
            debt.pedals[pedal] |= released.pedals[pedal];
        debt.zones |= released.zones;
        if (sendReleaseDebt(binding.port, binding.opening, debt))
            releaseDebt_.erase(binding.port);
    }

    void releaseAll(bool disconnect = false) {
        for (auto &[track, binding] : bindings_)
            release(binding, disconnect);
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
        const auto channel = binding.zone ? static_cast<std::size_t>(event.bytes[0] & 0x0f)
                                          : static_cast<std::size_t>(binding.channel - 1);
        auto &held = binding.held[channel];
        if (key >= held.size())
            return;
        const bool noteOff = family == 0x80 || (family == 0x90 && value == 0);
        if (noteOff && heldElsewhere(binding, channel, key)) {
            held.reset(key);
            return;
        }
        if (releaseDebt_.contains(binding.port) ||
            !ports_.sendTrackOutput(binding.port, statusFor(channel, family), key, value, binding.opening)) {
            // The receiver may have missed part of an MPE configuration.
            // Resume with a fresh token and a full configuration after cleanup.
            release(binding, true);
            binding.opening = 0;
            pendingRefresh_ = true;
            return;
        }
        if (noteOff)
            held.reset(key);
        if (family == 0x90 && value != 0)
            held.set(key);
        if (event.mpeConfiguration)
            binding.mpeConfigured = true;
        if (family == 0xb0) {
            const auto pedal = std::find(pedalControllers.begin(), pedalControllers.end(), key);
            if (pedal != pedalControllers.end())
                binding.pedals[static_cast<std::size_t>(pedal - pedalControllers.begin())][channel] = value >= 64;
        }
    }

    void schedulePump() {
        const auto interval = !bindings_.empty() || pendingRefresh_ ? 1 : releaseDebt_.empty() ? 0 : 50;
        if (interval == 0)
            stopTimer();
        else if (getTimerInterval() != interval)
            startTimer(interval);
    }

    void timerCallback() override { pump(); }

    MidiPortHost &ports_;
    engine::Session *session_ = nullptr;
    std::map<std::int64_t, MidiOutputRoute> routes_;
    std::map<std::int64_t, Binding> bindings_;
    std::map<std::string, ReleaseDebt> releaseDebt_;
    std::uint64_t token_ = 0;
    bool pendingRefresh_ = false;
};

} // namespace adi::ui
