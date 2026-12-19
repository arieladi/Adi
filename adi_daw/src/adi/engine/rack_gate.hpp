// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/mixer.hpp"
#include "adi/engine/realize.hpp"
#include "adi/rack_zones.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace adi::engine {

struct RackGateSettings {
    rack::Zones zones;
    rack::RackKind kind = rack::RackKind::AudioEffect;
    rack::FadeLaw law = rack::FadeLaw::Gain;
    int selector = 0;
    bool enabled = true;
    bool audible = true;
    std::optional<rack::DrumMapping> drum{};
};

// DEV-02. A gate belongs to its chain across graph generations. Route releases
// by the admitted note identity even when the zones have changed since attack.
class RackGate final : public Node {
public:
    explicit RackGate(RackActivity& activity) : activity_(activity) { enableNoteOutput(true); }

    // prepare() also runs when rebuilding a playing graph. The driver still
    // owns its admitted notes then, including releases due in later blocks.
    void release() override { count_ = 0; }
    bool canProcessOnWorker() const noexcept override { return true; }
    bool processesDouble() const noexcept override { return true; }
    std::int64_t tailSamples() const noexcept override { return 0; }
    const char* name() const noexcept override { return "rack chain gate"; }

    void apply(const RackGateSettings& settings) noexcept {
        settings_ = settings;
        open_ = settings.enabled && rack::zoneWeight(settings.zones.selector, settings.selector, settings.law).has_value();
    }

    void process(const NodeIo& io) noexcept override {
        auto audio = io;
        if (!open_) {
            audio.in = nullptr;
            audio.in64 = nullptr;
        }
        copy_.process(audio);
        if (!io.noteOutput) return;
        bool attack = false;
        for (auto event : io.events) {
            if (!isNoteStream(event.type)) continue;
            if (event.type == EventType::NoteOn) {
                if (!open_ || count_ == admitted_.size()) continue;
                const auto sourceKey = event.dim;
                if (settings_.drum && settings_.drum->receive) {
                    if (sourceKey != *settings_.drum->receive) continue;
                    if (settings_.drum->play) event.dim = static_cast<std::uint16_t>(*settings_.drum->play);
                }
                const int velocity = static_cast<int>(std::lround(std::clamp(event.value, 0.0, 1.0) * 127));
                const auto weights = rack::evaluateZones(settings_.zones, settings_.kind, event.dim, velocity,
                                                         settings_.selector, settings_.law);
                if (!weights) continue;
                event.value *= weights->key * weights->velocity;
                if (event.value <= 0.0) continue;
                event.paramId = io.noteOutput->owner;
                if (io.noteOutput->events.push(event)) {
                    admitted_[count_++] = {event.noteId, sourceKey, event.dim, event.channel};
                    attack = true;
                }
            } else if (event.type == EventType::NoteOff || event.type == EventType::NoteExpression) {
                std::size_t i = 0;
                for (; i < count_; ++i) {
                    const auto& voice = admitted_[i];
                    if (voice.id == event.noteId && (voice.id != 0 ||
                        (voice.key == event.dim && voice.channel == event.channel))) break;
                }
                if (i == count_) continue;
                if (event.type == EventType::NoteOff) {
                    // Preserve the key that reached this voice, even after remapping the pad.
                    event.dim = admitted_[i].playedKey;
                    event.paramId = io.noteOutput->owner;
                    if (io.noteOutput->events.push(event)) admitted_[i] = admitted_[--count_];
                } else {
                    (void)io.noteOutput->events.push(event);
                }
            } else if (settings_.enabled) {
                // Live 12 section 24.5.4 leaves controllers unfiltered by default.
                (void)io.noteOutput->events.push(event);
            }
        }
        // Note admission also covers a silent attack before an instrument starts.
        if (settings_.audible && (attack || count_ != 0) &&
            (settings_.kind == rack::RackKind::Instrument || settings_.kind == rack::RackKind::Drum))
            activity_.signal();
    }

private:
    RackActivity& activity_;
    struct Voice {
        std::uint64_t id;
        std::uint16_t key, playedKey;
        std::uint8_t channel;
    };
    std::array<Voice, HeldNotes::kCapacity> admitted_{};
    std::size_t count_ = 0;
    RackGateSettings settings_;
    bool open_ = true;
    MixNode copy_;
};

struct RackControl {
    StripNode* strip;
    StripControlImage image;
    RackGate* gate = nullptr;
    RackGateSettings settings{};

    void apply() const noexcept {
        if (gate) gate->apply(settings);
        strip->applyPublishedControls(image);
    }
};

}  // namespace adi::engine
