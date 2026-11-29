// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/launcher.hpp"
#include "adi/engine/live_midi_input.hpp"
#include "adi/engine/session.hpp"
#include "adi/engine/slot_recording.hpp"

#include <limits>
#include <utility>

namespace adi::engine {

struct Session::SlotRecorder {
    using State = launch::SlotRecordingState;

    bool arm(AudioRecordingSpec format, std::span<const launch::SlotRecordingTarget> targets,
             std::uint64_t incarnation, bool startWhileStopped, std::string& error) {
        if (input.state() != State::Idle) {
            error = "Finish and drain the previous slot recording first";
            return false;
        }
        expectedIncarnation = incarnation;
        ++takeToken;
        autoStart = startWhileStopped;
        stoppedDevice = false;
        interruptedAtBoundary = false;
        pendingTick.reset();
        pendingSample = 0;
        beginStream.reset();
        endStream.reset();
        tempoEndStream.reset();
        firstBpm = 0;
        stopRequested.store(false, std::memory_order_relaxed);
        cancelRequested.store(false, std::memory_order_relaxed);
        return input.start(std::move(format), targets, error);
    }

    [[nodiscard]] std::uint64_t stopToken() const noexcept {
        const auto state = input.state();
        return state == State::Armed || state == State::Recording ? takeToken : 0;
    }

    void maybeStart(Transport& transport, std::uint64_t incarnation) noexcept {
        if (input.state() != State::Armed || !autoStart || incarnation != expectedIncarnation ||
            stopRequested.load(std::memory_order_acquire) || cancelRequested.load(std::memory_order_acquire) ||
            transport.countInRemaining() != 0)
            return;
        autoStart = false;
        if (!transport.playing() && !transport.looping())
            transport.play();
    }

    void deviceStopped() noexcept {
        if (input.state() != State::Idle) stoppedDevice = true;
        if (cancelRequested.load(std::memory_order_acquire)) input.cancel();
        input.interrupt(true);
    }

    std::optional<launch::SlotRecordingResult> poll() {
        auto take = input.poll(stoppedDevice);
        if (take) {
            take->performedBpm = firstBpm;
            if (interruptedAtBoundary && take->state == State::Complete)
                take->state = State::Interrupted;
        }
        return take;
    }

    const LiveMidiInput::CaptureTap* prepareTap(const AudioIo& io, const Transport& transport,
                                               const TimingView& timing) noexcept {
        sliceToken = 0;
        performedStop.reset();
        midiEpoch.reset();
        const auto state = input.state();
        if (state == State::Idle) return nullptr;
        if (state != State::Armed && state != State::Recording) {
            input.process({}, std::nullopt); // acknowledge final publication without consuming MIDI
            return nullptr;
        }
        const auto stopping = stopRequested.load(std::memory_order_acquire);
        if (cancelRequested.load(std::memory_order_acquire) || (state == State::Armed && stopping)) {
            input.cancel();
            input.process({}, std::nullopt);
            return nullptr;
        }
        if (!timing.launchAudio || timing.launchAudio->incarnation() != expectedIncarnation ||
            io.streamTimeSamples < 0 || io.streamTimeSamples > limit - io.frames || transport.looping()) {
            input.interrupt();
            return nullptr;
        }
        if (!transport.playing()) {
            if (state == State::Recording)
                input.process(io, launch::SlotRecordingWindow{*beginStream, io.streamTimeSamples});
            else if (transport.countInRemaining() == 0)
                input.interrupt();
            return nullptr;
        }

        auto clock = timing.launchBlock(io.frames, 0);
        clock.sample = transport.sampleAt(0);
        const auto gridTick = [&] { return launchGridTick(clock, clock.global, clock.sample); };
        const auto gridSample = [&](std::int64_t tick) {
            return clock.global == LaunchQuantization::None ? clock.sample : timing.sampleForTick(tick);
        };
        if (!pendingTick) {
            pendingTick = gridTick();
            pendingSample = gridSample(*pendingTick);
            capturedTempoRevision = timing.tempoRevision;
            capturedTransportRevision = transport.revision();
        } else if (timing.tempoRevision != capturedTempoRevision || transport.revision() != capturedTransportRevision) {
            input.interrupt();
            return nullptr;
        }
        if (!beginStream) {
            const auto due = pendingSample;
            if (due < clock.sample || due == limit) {
                input.interrupt();
                return nullptr;
            }
            if (due - clock.sample >= io.frames) {
                sliceToken = takeToken; // Stop All can cancel a take before its first sample.
                return nullptr;
            }
            beginStream = io.streamTimeSamples + (due - clock.sample);
            firstBpm = timing.tempo.bpmAt(*pendingTick);
            int openingCurve = timing.tempo.events.empty() ? 0 : timing.tempo.events.front().curve;
            for (std::size_t index = 0; index < timing.tempo.events.size(); ++index) {
                const auto& point = timing.tempo.events[index];
                if (point.posTicks <= *pendingTick) {
                    openingCurve = point.curve;
                    continue;
                }
                if (point.bpm == firstBpm && point.curve == 0) continue;
                const auto changedSample = timing.sampleForTick(point.posTicks);
                if (changedSample >= due && changedSample - due <= limit - *beginStream)
                    tempoEndStream = *beginStream + (changedSample - due);
                break;
            }
            if (openingCurve != 0) {
                input.interrupt();
                return nullptr;
            }
        }
        if (stopping && !endStream) {
            const auto due = gridSample(gridTick());
            if (due < clock.sample || due == limit || due - clock.sample > limit - io.streamTimeSamples) {
                input.interrupt();
                return nullptr;
            }
            endStream = io.streamTimeSamples + (due - clock.sample);
        }
        sliceToken = takeToken;
        eventCount = 0;
        tap.context = this;
        return &tap;
    }

    void performStop(std::uint64_t token, std::int64_t streamSample) noexcept {
        if (token == sliceToken)
            performedStop = streamSample;
    }

    void finishTap(const AudioIo& io) noexcept {
        if (performedStop && (!beginStream || *performedStop <= *beginStream)) {
            input.cancel();
            input.process({}, std::nullopt);
            return;
        }
        if (!midiEpoch) return;
        if (performedStop && (!endStream || *performedStop < *endStream))
            endStream = performedStop;
        const bool tempoEndsFirst = tempoEndStream && (!endStream || *tempoEndStream < *endStream);
        if (tempoEndsFirst && *tempoEndStream <= io.streamTimeSamples + io.frames)
            interruptedAtBoundary = true;
        input.process(io, launch::SlotRecordingWindow{*beginStream, tempoEndsFirst ? tempoEndStream : endStream},
                      std::span(events.data(), eventCount), *midiEpoch);
    }

    launch::SlotInputRecorder input;
    std::atomic<bool> stopRequested{false}, cancelRequested{false};

private:
    static constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    std::uint64_t expectedIncarnation = 0, capturedTransportRevision = 0, capturedTempoRevision = 0;
    std::uint64_t takeToken = 0, sliceToken = 0;
    bool autoStart = false, stoppedDevice = false, interruptedAtBoundary = false;
    std::optional<std::int64_t> pendingTick, beginStream, endStream, tempoEndStream;
    std::int64_t pendingSample = 0;
    double firstBpm = 0;
    std::optional<std::int64_t> performedStop;
    std::optional<std::uint64_t> midiEpoch;
    std::array<launch::SlotMidiInput, LiveMidiInput::maximumSliceEvents> events{};
    std::size_t eventCount = 0;
    // LiveMidiInput takes one FIFO snapshot, bounded by maximumSliceEvents.
    LiveMidiInput::CaptureTap tap{nullptr,
        [](void* opaque, std::int64_t scheduled, std::int64_t received, const Event& event,
           std::uint64_t port) noexcept {
            auto& self = *static_cast<SlotRecorder*>(opaque);
            self.events.data()[self.eventCount++] = {scheduled, received, event, port};
        },
        [](void* opaque, std::uint64_t epoch) noexcept {
            static_cast<SlotRecorder*>(opaque)->midiEpoch = epoch;
        }};
};

} // namespace adi::engine
