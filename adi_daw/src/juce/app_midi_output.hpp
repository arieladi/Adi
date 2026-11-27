// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/session.hpp"
#include "adi/ui/midi_output.hpp"
#include "app_midi_ports.hpp"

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
    ~MidiOutputPump() override { bind(nullptr); }

    void bind(engine::Session *session) {
        if (session_ == session)
            return;
        stopTimer();
        releaseAll();
        bindings_.clear();
        routes_.clear();
        session_ = session;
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
            const auto previous = bindings_.find(track);
            if (previous != bindings_.end() && previous->second.port == port->first &&
                previous->second.channel == route.channel) {
                replacement.emplace(track, previous->second);
            } else {
                if (++token_ == 0)
                    ++token_;
                replacement.emplace(track, Binding{port->first, route.channel, token_, {}, false});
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
            stopTimer();
            session_->resetMidiOutput();
            (void)session_->drainMidiOutput({});
        } else if (!isTimerRunning()) {
            startTimer(1);
        }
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
            if (binding.port == id)
                release(binding);
    }

private:
    struct Binding {
        std::string port;
        int channel;
        std::uint64_t token;
        std::bitset<128> held;
        bool sustain;
    };

    static std::uint8_t statusFor(const Binding &binding, unsigned status) noexcept {
        return static_cast<std::uint8_t>(status | static_cast<unsigned>(binding.channel - 1));
    }

    bool heldElsewhere(const Binding &binding, std::size_t note) const {
        return std::any_of(bindings_.begin(), bindings_.end(), [&](const auto &entry) {
            const auto &other = entry.second;
            return other.token != binding.token && other.port == binding.port && other.channel == binding.channel &&
                   other.held[note];
        });
    }

    void release(Binding &binding) {
        if (binding.sustain) {
            ports_.sendTrackOutput(binding.port, statusFor(binding, 0xb0), 64, 0);
            binding.sustain = false;
        }
        for (std::size_t note = 0; note < binding.held.size(); ++note) {
            if (!binding.held[note])
                continue;
            if (!heldElsewhere(binding, note))
                ports_.sendTrackOutput(binding.port, statusFor(binding, 0x80), static_cast<std::uint8_t>(note), 0);
            binding.held.reset(note);
        }
    }

    void releaseAll() {
        for (auto &[track, binding] : bindings_)
            release(binding);
    }

    void send(const engine::MidiOutputEvent &event) {
        const auto found = std::find_if(bindings_.begin(), bindings_.end(), [&](const auto &entry) {
            return entry.second.token == event.routeToken;
        });
        if (found == bindings_.end() || event.size < 2)
            return;
        auto &binding = found->second;
        const auto family = static_cast<unsigned>(event.bytes[0] & 0xf0);
        const auto key = event.bytes[1];
        const auto value = event.bytes[2];
        if (key >= binding.held.size())
            return;
        if (family == 0x80 || (family == 0x90 && value == 0)) {
            binding.held.reset(key);
            if (heldElsewhere(binding, key))
                return;
        }
        if (!ports_.sendTrackOutput(binding.port, statusFor(binding, family), key, value))
            return;
        if (family == 0x90 && value != 0)
            binding.held.set(key);
        if (family == 0xb0 && key == 64)
            binding.sustain = value >= 64;
    }

    void timerCallback() override {
        if (!session_)
            return;
        std::array<engine::MidiOutputEvent, 512> events;
        const auto drain = session_->drainMidiOutput(events);
        if (drain.release)
            releaseAll();
        const auto end = events.begin() + static_cast<std::ptrdiff_t>(drain.count);
        std::stable_sort(events.begin(), end, [](const auto &a, const auto &b) { return a.sample < b.sample; });
        for (auto event = events.begin(); event != end; ++event)
            send(*event);
    }

    MidiPortHost &ports_;
    engine::Session *session_ = nullptr;
    std::map<std::int64_t, MidiOutputRoute> routes_;
    std::map<std::int64_t, Binding> bindings_;
    std::uint64_t token_ = 0;
};

} // namespace adi::ui
