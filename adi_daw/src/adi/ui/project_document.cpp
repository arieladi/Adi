// SPDX-License-Identifier: GPL-3.0-or-later
#include "project_document.hpp"
#include "arrangement_geometry.hpp"
#include "adi/audio/decode.hpp"
#include "adi/json_reader.hpp"
#include "adi/bounce_commands.hpp"
#include "adi/consolidate.hpp"
#include "adi/controller_data.hpp"
#include "adi/panel_axes.hpp"
#include "adi/applied_batches.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/drum_pad.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/midi_input_capture.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/gesture_navigation_detail.hpp"
#include "adi/history_content.hpp"
#include "adi/media/collect_export.hpp"
#include "adi/media/blake3.hpp"
#include "adi/midi_capture.hpp"
#include "adi/midi_output_route.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/mix_function_edit.hpp"
#include "adi/plugin_editor_save.hpp"
#include "adi/row_capture.hpp"
#include "adi/op_transaction_resources_detail.hpp"
#include "adi/row_ids.hpp"
#include "adi/rack_presets.hpp"
#include "adi/device_key_routes.hpp"
#include "adi/recording_commands.hpp"
#include "adi/engine/recording_recovery_plan.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/render/host_dispatch.hpp"
#include "adi/automation_splice_store.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/automation_lanes.hpp"
#include "adi/clip_image.hpp"
#include "adi/note_stream_detail.hpp"
#include "adi/session_launch_copy.hpp"
#include "adi/edit_time.hpp"
#include "adi/device_param_ref.hpp"
#include "adi/gesture_presentation.hpp"
#include "adi/ui/automation_mode.hpp"
#include "adi/library/index.hpp"
#include "adi/sample_defaults.hpp"
#include "juce/builtin_host.hpp"
#include "juce/builtin_samples.hpp"
#include "juce/builtin_values.hpp"
#include "juce/mix_function_host.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <set>
#include <thread>
#include <utility>
#include <variant>
namespace adi::ui {
// Where the document's file is now. The message thread moves it at Save As; the waveform worker
// reads it at each build.
struct WaveformSource {
    explicit WaveformSource(std::filesystem::path file) : path(std::move(file)) {}
    void waitForReader(const std::filesystem::path &retiredFile) {
        std::unique_lock lock(mutex);
        readerReleased.wait(lock, [&] { return activeReader != retiredFile; });
    }

    struct Read {
        explicit Read(WaveformSource &owner) : source(owner) {
            std::lock_guard lock(source.mutex);
            file = source.path;
            source.activeReader = file;
            store = std::move(source.idleReader);
        }
        ~Read() {
            {
                std::lock_guard lock(source.mutex);
                if (source.path == file)
                    source.idleReader = std::move(store);
                else
                    store.reset();
                source.activeReader.reset();
            }
            source.readerReleased.notify_all();
        }

        WaveformSource &source;
        std::filesystem::path file;
        std::unique_ptr<Store> store;
    };

    std::mutex mutex;
    std::condition_variable readerReleased;
    std::filesystem::path path;
    std::optional<std::filesystem::path> activeReader;
    std::unique_ptr<Store> idleReader;
};
struct ProjectDocument::MidiRecording {
    struct Track {
        struct Held {
            std::size_t index = 0;
            bool monitored = false;
            std::size_t pass = 0; // the pass that recorded the onset; completed.size() is the current one
        };
        std::optional<engine::Session::MidiRecordMonitor> monitor;
        engine::MidiInputFilter filter;
        RecordQuantizeGrids quantizeGrid;
        ControllerLayout layout = ControllerLayout::All;
        struct Pass {
            std::vector<notes::NoteValues> notes;
            std::map<std::pair<std::uint64_t, ExpressionDim>, std::vector<ExpressionPoint>> expression;
            std::map<std::pair<int, int>, std::vector<controllers::Point>> controllerPoints;
        };
        Pass capture;
        std::vector<Pass> completed;
        std::map<std::uint64_t, Held> held;
    };
    std::shared_ptr<const engine::TempoMap> tempo;
    double sampleRate = 0;
    std::vector<Track> tracks;
    std::vector<LiveMidiTake> preview;
    bool started = false, overdub = false;
    std::int64_t firstStreamSample = 0;
    engine::MidiCaptureState state = engine::MidiCaptureState::Waiting;
    engine::RecordingPunchWindow punchWindow;
    std::optional<engine::AudioRecordingLoop> loop;
    std::int64_t loopBeginTick = 0, loopEndTick = 0;
    std::int64_t capturedStart = 0, capturedEnd = 0;
    std::uint64_t pass = 0;
    std::filesystem::path recoveryDir;
    std::string recoveryId, recoveryProjectUuid;
    std::shared_ptr<media::ProjectFileLease> recoveryOwnership;
    bool ownsRecoveryDir = false, recoveredTake = false, hasDurableEvents = false;
    bool recoveredWithoutAudio = false;
    std::int64_t journaledEnd = -1;
    std::vector<engine::recording_recovery::MidiJournalRecord> pendingJournal;

    void discardRecovery() noexcept {
        if (!ownsRecoveryDir)
            return;
        ownsRecoveryDir = false;
        (void)engine::recording_recovery::discardMidiTake(recoveryId, recoveryDir, recoveryOwnership);
        recoveryId.clear();
        recoveryDir.clear();
    }
    void queueSpanRecord() {
        if (recoveryDir.empty() || !started)
            return;
        engine::recording_recovery::MidiJournalRecord rec;
        rec.kind = engine::recording_recovery::MidiJournalRecord::Kind::Span;
        rec.span.capturedStart = capturedStart;
        rec.span.capturedEnd = capturedEnd;
        rec.span.starts.reserve(preview.size());
        rec.span.ends.reserve(preview.size());
        for (const auto &take : preview) {
            rec.span.starts.push_back(take.start);
            rec.span.ends.push_back(take.end);
        }
        // A crash can leave any prefix on disk. Put this pass's covering
        // span ahead of its events, including when the pass ends at a wrap.
        using Kind = engine::recording_recovery::MidiJournalRecord::Kind;
        auto first = pendingJournal.end();
        while (first != pendingJournal.begin() && (first - 1)->kind != Kind::Wrap &&
               (first - 1)->kind != Kind::Span)
            --first;
        pendingJournal.insert(first, std::move(rec));
        journaledEnd = capturedEnd;
    }
    void flushJournal() {
        if (recoveryDir.empty() || recoveryId.empty()) {
            pendingJournal.clear();
            return;
        }
        if (started && hasDurableEvents && capturedEnd != journaledEnd)
            queueSpanRecord();
        if (pendingJournal.empty())
            return;
        try {
            engine::recording_recovery::appendMidiRecords(recoveryDir, recoveryId, pendingJournal);
        } catch (const std::exception &) {
            // Advisory persistence failure never tears down live capture.
        }
        pendingJournal.clear();
    }

    std::int64_t tickAt(std::int64_t sample) const noexcept {
        const double seconds = static_cast<double>(std::max<std::int64_t>(0, sample)) / sampleRate;
        const auto tick = tempo->secondsToTicks(seconds);
        if (tick == (std::int64_t{1} << 50))
            return tick;
        const auto next = tempo->ticksToSeconds(tick + 1);
        return next - seconds < seconds - tempo->ticksToSeconds(tick) ? tick + 1 : tick;
    }

    bool monitorsAt(const Track &track) const noexcept {
        // SC-245: armed Monitor Auto hears live input over existing clips during both overdub and replace.
        return track.monitor.has_value();
    }

    // A key held across the loop end stays with the pass that recorded its onset and keeps its whole length.
    static Track::Pass &owner(Track &track, const Track::Held &held) {
        return held.pass == track.completed.size() ? track.capture : track.completed[held.pass];
    }
    static std::size_t shownIndex(const Track &track, const Track::Held &held) {
        auto index = held.index;
        for (std::size_t earlier = 0; earlier < held.pass; ++earlier)
            index += track.completed[earlier].notes.size();
        return index;
    }
    std::int64_t unwrap(const Track &track, std::int64_t at, const Track::Held &held,
                        std::optional<std::int64_t> sample = {}) const noexcept {
        auto laps = track.completed.size() - held.pass;
        // SC-50, SC-239: a delayed release or expression can belong to an earlier pass. Go back in samples
        // before converting to ticks, as the tempo at the two loop edges can differ.
        if (sample && loop && laps && *sample < loop->beginSample) {
            do {
                *sample += loop->endSample - loop->beginSample;
                --laps;
            } while (laps && *sample < loop->beginSample);
            at = tickAt(*sample);
        }
        return at + static_cast<std::int64_t>(laps) * (loopEndTick - loopBeginTick);
    }

    void closeHeldNotes() {
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            auto &track = tracks[i];
            for (const auto &[id, held] : track.held) {
                auto &shown = preview[i].notes[shownIndex(track, held)];
                if (held.pass == track.completed.size())
                    shown.end = capturedEnd;
                owner(track, held).notes[held.index].duration = unwrap(track, capturedEnd, held) - shown.start;
            }
        }
    }

    void quantizePass(Track &track, std::int64_t clipStart) const {
        if (track.quantizeGrid.grid == 0)
            return;
        for (auto &note : track.capture.notes) {
            const auto songStart = clipStart + note.start;
            if (const auto move = recordQuantizeMove(songStart, songStart - capturedStart,
                                                     capturedEnd - songStart - note.duration, track.quantizeGrid))
                note.start += *move;
        }
    }

    void nextPass() {
        if (!recoveryDir.empty() && started) {
            queueSpanRecord();
            engine::recording_recovery::MidiJournalRecord rec;
            rec.kind = engine::recording_recovery::MidiJournalRecord::Kind::Wrap;
            pendingJournal.push_back(std::move(rec));
        }
        closeHeldNotes();
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            auto &track = tracks[i];
            quantizePass(track, preview[i].start);
            track.completed.push_back(std::exchange(track.capture, {}));
        }
    }

    // Live 12 starts the clip with a key held when recording starts, but not with one released before it.
    // That release can be heard after the key began the take.
    void dropNote(std::size_t trackIndex, Track &track, LiveMidiTake &take,
                  std::map<std::uint64_t, Track::Held>::iterator held) {
        if (!recoveryDir.empty()) {
            engine::recording_recovery::MidiJournalRecord rec;
            rec.kind = engine::recording_recovery::MidiJournalRecord::Kind::NoteDrop;
            rec.note.track = trackIndex;
            rec.note.pass = held->second.pass;
            rec.note.index = held->second.index;
            pendingJournal.push_back(std::move(rec));
        }
        // SC-563: the release can arrive after a wrap. Only the onset's pass loses a note.
        const auto dropped = held->second;
        track.held.erase(held);
        auto &material = owner(track, dropped);
        auto &notes = material.notes;
        const auto index = dropped.index;
        take.notes.erase(take.notes.begin() + static_cast<std::ptrdiff_t>(shownIndex(track, dropped)));
        notes.erase(notes.begin() + static_cast<std::ptrdiff_t>(index));
        // A note's id is its place in the pass, which also keys its expression.
        for (auto later = index; later < notes.size(); ++later)
            notes[later].id = later + 1;
        for (auto &entry : track.held)
            if (entry.second.pass == dropped.pass && entry.second.index > index)
                --entry.second.index;
        decltype(material.expression) expression;
        for (auto &[lane, points] : material.expression)
            if (lane.first != index + 1)
                expression.emplace(std::pair{lane.first > index + 1 ? lane.first - 1 : lane.first, lane.second},
                                   std::move(points));
        material.expression = std::move(expression);
    }

    void ingest(const engine::MidiCapturePacket &packet) {
        if (packet.kind == engine::MidiCapturePacket::Kind::Span) {
            const bool wrapped = started && packet.pass != pass;
            if (!started)
                firstStreamSample = packet.streamSample;
            if (wrapped)
                nextPass();
            pass = packet.pass;
            const auto firstSample = packet.timelineSample;
            const auto lastSample = firstSample + packet.frames;
            // The authored brace can share a sample with several nearby ticks.
            const auto start = loop && firstSample == loop->beginSample ? loopBeginTick
                : punchWindow.in && firstSample == punchWindow.in->sample ? punchWindow.in->tick
                : tickAt(firstSample);
            const auto end = loop && lastSample == loop->endSample ? loopEndTick
                : punchWindow.out && lastSample == punchWindow.out->sample ? punchWindow.out->tick
                : tickAt(lastSample);
            if (!started && loop && start >= loopEndTick)
                loop.reset();
            if (!started || wrapped)
                capturedStart = start;
            capturedEnd = std::max(capturedStart + 1, end);
            if (loop)
                capturedEnd = std::min(capturedEnd, loopEndTick);
            for (auto &take : preview) {
                if (!started)
                    take.start = loop ? std::min(loopBeginTick, start) : start;
                take.end = loop ? loopEndTick : capturedEnd;
            }
            const bool firstSpan = !started;
            started = true;
            if (firstSpan || wrapped)
                queueSpanRecord();
            return;
        }
        const auto &event = packet.event;
        const bool channelPitch = capture::isChannelPitchWheel(event);
        const bool control = event.type == engine::EventType::Controller || channelPitch;
        if (!started || (!control && event.noteId == 0))
            return;
        const auto address = channelPitch ? controllers::kPitchBend : event.paramId;
        const auto controlValue = channelPitch ? capture::channelPitchWheelValue(event.value) : event.value;
        if (control && (event.channel >= 16 || !controllers::validController(address) ||
                        !std::isfinite(controlValue) || controlValue < 0. || controlValue > 1.))
            return;
        const auto playedSample = packet.timelineSample - (packet.streamSample - packet.inputSample);
        const auto played = tickAt(playedSample);
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            auto &track = tracks[i];
            if (!track.filter.matches(packet.port, event.channel))
                continue;
            auto &take = preview[i];
            const auto held = track.held.find(event.noteId);
            // Latch the onset's clock for its release and expression, even if the note spans a clip edge.
            const bool monitored = control || event.type == engine::EventType::NoteOn
                ? monitorsAt(track)
                : held != track.held.end() && held->second.monitored;
            // Live input goes directly to the instrument. A replayed clip passes through the upstream nodes first.
            // Keep the monitoring buffer, but undo any extra delay from late delivery.
            const auto sample = monitored ? packet.timelineSample - packet.lateFrames - track.monitor->instrumentArrival
                                          : playedSample;
            const auto tick = monitored ? tickAt(sample) : played;
            const auto at = std::clamp(tick, capturedStart, capturedEnd - 1);
            const bool beforeStart =
                (monitored ? packet.streamSample - packet.lateFrames : packet.inputSample) < firstStreamSample;
            if (control) {
                if (beforeStart)
                    continue;
                auto &lane = track.capture.controllerPoints[{event.channel, static_cast<int>(address)}];
                lane.push_back({lane.size() + 1, at - take.start, controlValue});
                if (!recoveryDir.empty()) {
                    hasDurableEvents = true;
                    engine::recording_recovery::MidiJournalRecord rec;
                    rec.kind = engine::recording_recovery::MidiJournalRecord::Kind::Controller;
                    rec.cc = {i, track.completed.size(), event.channel, static_cast<int>(address), at - take.start, controlValue};
                    pendingJournal.push_back(std::move(rec));
                }
            } else if (event.type == engine::EventType::NoteOn) {
                const auto pitch = packet.attack[static_cast<std::size_t>(track.layout)];
                if (held != track.held.end() || pitch.key < 0)
                    continue;
                const auto index = track.capture.notes.size();
                const auto velocity = static_cast<int>(std::lround(std::clamp(event.value, 0.0, 1.0) * 127.0));
                track.held.emplace(event.noteId, Track::Held{index, monitored, track.completed.size()});
                track.capture.notes.push_back({at - take.start, 1, index + 1, pitch.key, std::max(1, velocity), 0, event.channel});
                track.capture.notes.back().cents = pitch.cents;
                take.notes.push_back({at, capturedEnd, pitch.key});
                if (!recoveryDir.empty()) {
                    hasDurableEvents = true;
                    engine::recording_recovery::MidiJournalRecord rec;
                    rec.kind = engine::recording_recovery::MidiJournalRecord::Kind::NoteOn;
                    rec.note = {i, track.completed.size(), index, at - take.start, 1, pitch.key,
                                std::max(1, velocity), 0, event.channel, pitch.cents};
                    pendingJournal.push_back(std::move(rec));
                }
            } else if (event.type == engine::EventType::NoteOff && held != track.held.end() && beforeStart) {
                dropNote(i, track, take, held);
            } else if (held != track.held.end()) {
                auto &material = owner(track, held->second);
                auto &note = material.notes[held->second.index];
                auto &shown = take.notes[shownIndex(track, held->second)];
                const auto unwrapped = unwrap(track, at, held->second, sample);
                if (event.type == engine::EventType::NoteOff) {
                    note.duration = std::max<std::int64_t>(1, unwrapped - shown.start);
                    shown.end = std::min(take.end, shown.start + note.duration);
                    note.releaseVelocity = static_cast<int>(std::lround(std::clamp(event.value, 0.0, 1.0) * 127.0));
                    if (!recoveryDir.empty()) {
                        engine::recording_recovery::MidiJournalRecord rec;
                        rec.kind = engine::recording_recovery::MidiJournalRecord::Kind::NoteOff;
                        rec.note.track = i;
                        rec.note.pass = held->second.pass;
                        rec.note.index = held->second.index;
                        rec.note.duration = note.duration;
                        rec.note.releaseVelocity = note.releaseVelocity;
                        pendingJournal.push_back(std::move(rec));
                    }
                    track.held.erase(held);
                } else if (event.type == engine::EventType::NoteExpression && event.dim <= static_cast<std::uint16_t>(ExpressionDim::Timbre)) {
                    const auto dimension = static_cast<ExpressionDim>(event.dim);
                    const auto value = dimension == ExpressionDim::Pitch ? std::clamp(event.value, -48.0, 48.0)
                                                                         : std::clamp(event.value, 0.0, 1.0);
                    auto &lane = material.expression[{note.id, dimension}];
                    ExpressionPoint point{};
                    point.time_ticks = std::max(shown.start, unwrapped) - shown.start;
                    point.value = static_cast<float>(value);
                    point.curve = static_cast<std::uint8_t>(Curve::Hold);
                    if (!lane.empty() && point.time_ticks <= lane.back().time_ticks) {
                        point.time_ticks = lane.back().time_ticks;
                        lane.back() = point;
                    } else {
                        lane.push_back(point);
                    }
                    if (!recoveryDir.empty()) {
                        engine::recording_recovery::MidiJournalRecord rec;
                        rec.kind = engine::recording_recovery::MidiJournalRecord::Kind::Expression;
                        rec.expr = {i, held->second.pass, held->second.index, event.dim, point.time_ticks, point.value};
                        pendingJournal.push_back(std::move(rec));
                    }
                }
            }
        }
    }

    void drain(engine::MidiInputCapture &capture) {
        std::array<engine::MidiCapturePacket, 128> packets;
        // The callback publishes its last packets before its terminal state. Observing the state
        // first lets the final drain collect everything before releasing the take.
        state = capture.state();
        while (const auto count = capture.drain(packets, &punchWindow))
            for (const auto &packet : std::span(packets).first(count))
                ingest(packet);
        closeHeldNotes();
        flushJournal();
    }

    static std::unique_ptr<MidiRecording> fromRecovered(const recording::RecoveredMidi &recovered) {
        auto midi = std::make_unique<MidiRecording>();
        midi->sampleRate = static_cast<double>(recovered.sampleRate);
        midi->overdub = recovered.plan.overdub;
        if (recovered.plan.loop) {
            midi->loop = engine::AudioRecordingLoop{0, 1, 1};
            midi->loopBeginTick = recovered.plan.loopBeginTick;
            midi->loopEndTick = recovered.plan.loopEndTick;
        }
        midi->tracks.resize(recovered.plan.tracks.size());
        midi->preview.resize(recovered.plan.tracks.size());
        for (std::size_t i = 0; i < recovered.plan.tracks.size(); ++i) {
            midi->preview[i].track = recovered.plan.tracks[i].trackId;
            midi->tracks[i].quantizeGrid = {recovered.plan.tracks[i].quantizeGrid,
                                            recovered.plan.tracks[i].quantizeAlternate};
        }
        midi->recoveryDir = recovered.directory;
        midi->recoveryId = recovered.recordingId;
        midi->recoveryProjectUuid = recovered.projectUuid;
        midi->recoveryOwnership = recovered.ownership;
        midi->ownsRecoveryDir = recovered.ownership != nullptr;
        midi->recoveredTake = true;
        midi->recoveredWithoutAudio = recovered.audioMissing;
        midi->state = engine::MidiCaptureState::Complete;
        using Kind = engine::recording_recovery::MidiJournalRecord::Kind;
        const auto heldKey = [](std::size_t p, std::size_t idx) noexcept -> std::uint64_t {
            return (static_cast<std::uint64_t>(p) << 32) | static_cast<std::uint64_t>(idx);
        };
        for (const auto &rec : recovered.journal.records) {
            switch (rec.kind) {
            case Kind::Span:
                midi->started = true;
                midi->capturedStart = rec.span.capturedStart;
                midi->capturedEnd = rec.span.capturedEnd;
                for (std::size_t i = 0; i < midi->preview.size() && i < rec.span.starts.size(); ++i) {
                    midi->preview[i].start = rec.span.starts[i];
                    midi->preview[i].end = rec.span.ends[i];
                }
                break;
            case Kind::Wrap:
                midi->closeHeldNotes();
                for (std::size_t i = 0; i < midi->tracks.size(); ++i) {
                    auto &track = midi->tracks[i];
                    midi->quantizePass(track, midi->preview[i].start);
                    track.completed.push_back(std::move(track.capture));
                    track.capture = {};
                }
                break;
            case Kind::NoteOn:
                if (rec.note.track < midi->tracks.size()) {
                    auto &track = midi->tracks[rec.note.track];
                    auto &take = midi->preview[rec.note.track];
                    if (rec.note.pass == track.completed.size() && rec.note.index == track.capture.notes.size()) {
                        track.held.emplace(heldKey(rec.note.pass, rec.note.index),
                                           Track::Held{rec.note.index, false, rec.note.pass});
                        track.capture.notes.push_back({rec.note.startTicks, 1, rec.note.index + 1, rec.note.key,
                                                       rec.note.velocity, 0, rec.note.channel});
                        track.capture.notes.back().cents = rec.note.cents;
                        take.notes.push_back({take.start + rec.note.startTicks, midi->capturedEnd, rec.note.key});
                    }
                }
                break;
            case Kind::NoteOff:
                if (rec.note.track < midi->tracks.size()) {
                    auto &track = midi->tracks[rec.note.track];
                    auto &take = midi->preview[rec.note.track];
                    const auto it = track.held.find(heldKey(rec.note.pass, rec.note.index));
                    if (it != track.held.end()) {
                        auto &material = owner(track, it->second);
                        auto &note = material.notes[it->second.index];
                        auto &shown = take.notes[shownIndex(track, it->second)];
                        note.duration = std::max<std::int64_t>(1, rec.note.duration);
                        if (it->second.pass == track.completed.size())
                            shown.end = shown.start + note.duration;
                        note.releaseVelocity = rec.note.releaseVelocity;
                        track.held.erase(it);
                    }
                }
                break;
            case Kind::NoteDrop:
                if (rec.note.track < midi->tracks.size()) {
                    auto &track = midi->tracks[rec.note.track];
                    auto &take = midi->preview[rec.note.track];
                    const auto it = track.held.find(heldKey(rec.note.pass, rec.note.index));
                    if (it != track.held.end()) {
                        midi->dropNote(rec.note.track, track, take, it);
                        // SC-680: live keys use stable input IDs. Journal keys use the pass and
                        // note index, so follow the renumbered notes before the next release.
                        auto later = track.held.upper_bound(heldKey(rec.note.pass, rec.note.index));
                        while (later != track.held.end() && later->second.pass == rec.note.pass) {
                            auto node = track.held.extract(later++);
                            node.key() = heldKey(rec.note.pass, node.mapped().index);
                            track.held.insert(std::move(node));
                        }
                    }
                }
                break;
            case Kind::Expression:
                if (rec.expr.track < midi->tracks.size() &&
                    rec.expr.dim <= static_cast<std::uint16_t>(ExpressionDim::Timbre)) {
                    auto &track = midi->tracks[rec.expr.track];
                    if (rec.expr.pass <= track.completed.size()) {
                        auto &material = rec.expr.pass == track.completed.size() ? track.capture : track.completed[rec.expr.pass];
                        if (rec.expr.index < material.notes.size()) {
                            const auto noteId = material.notes[rec.expr.index].id;
                            const auto dim = static_cast<ExpressionDim>(rec.expr.dim);
                            auto &lane = material.expression[{noteId, dim}];
                            ExpressionPoint point{};
                            point.time_ticks = rec.expr.timeTicks;
                            point.value = rec.expr.value;
                            point.curve = static_cast<std::uint8_t>(Curve::Hold);
                            if (!lane.empty() && point.time_ticks <= lane.back().time_ticks) {
                                point.time_ticks = lane.back().time_ticks;
                                lane.back() = point;
                            } else {
                                lane.push_back(point);
                            }
                        }
                    }
                }
                break;
            case Kind::Controller:
                if (rec.cc.track < midi->tracks.size()) {
                    auto &track = midi->tracks[rec.cc.track];
                    if (rec.cc.pass <= track.completed.size()) {
                        auto &material = rec.cc.pass == track.completed.size() ? track.capture : track.completed[rec.cc.pass];
                        auto &lane = material.controllerPoints[{rec.cc.channel, rec.cc.controller}];
                        lane.push_back({lane.size() + 1, rec.cc.timeTicks, rec.cc.value});
                    }
                }
                break;
            }
        }
        // Older journals wrote events before the span covering them. Recover
        // the shortest interval that still includes all surviving material.
        if (midi->started) {
            auto requiredEnd = midi->capturedEnd;
            for (std::size_t i = 0; i < midi->tracks.size(); ++i) {
                const auto &material = midi->tracks[i].capture;
                const auto start = midi->preview[i].start;
                const auto cover = [&](std::int64_t offset, std::int64_t length) {
                    constexpr auto limit = (std::numeric_limits<std::int64_t>::max)();
                    if (offset > limit - start || start + offset > limit - length) return;
                    requiredEnd = std::max(requiredEnd, start + offset + length);
                };
                for (const auto &note : material.notes)
                    cover(note.start, note.duration);
                for (const auto &[key, points] : material.expression) {
                    if (points.empty() || key.first == 0 || key.first > material.notes.size()) continue;
                    const auto &note = material.notes[static_cast<std::size_t>(key.first - 1)];
                    cover(note.start, points.back().time_ticks);
                }
                for (const auto &lane : material.controllerPoints)
                    for (const auto &point : lane.second)
                        cover(point.timeTicks, 1);
                if (midi->loop && midi->loopEndTick > midi->loopBeginTick) {
                    const auto lapTicks = midi->loopEndTick - midi->loopBeginTick;
                    for (const auto &[heldId, held] : midi->tracks[i].held) {
                        (void)heldId;
                        if (held.pass >= midi->tracks[i].completed.size()) continue;
                        const auto &earlier = midi->tracks[i].completed[held.pass];
                        if (held.index >= earlier.notes.size()) continue;
                        const auto &note = earlier.notes[held.index];
                        const auto laps = static_cast<std::int64_t>(midi->tracks[i].completed.size() - held.pass);
                        if (laps > (std::numeric_limits<std::int64_t>::max)() / lapTicks) continue;
                        const auto wrapped = laps * lapTicks;
                        for (const auto &[key, points] : earlier.expression) {
                            if (points.empty() || key.first != note.id) continue;
                            const auto tail = points.back().time_ticks - wrapped;
                            // closeHeldNotes measures from the recorded onset, even when
                            // quantizePass has already moved the note in its completed pass.
                            const auto onset = midi->preview[i].notes[shownIndex(midi->tracks[i], held)].start;
                            if (tail <= 0 || onset <= (std::numeric_limits<std::int64_t>::max)() - tail)
                                requiredEnd = std::max(requiredEnd, onset + tail);
                        }
                    }
                }
            }
            if (midi->loop)
                requiredEnd = std::min(requiredEnd, midi->loopEndTick);
            if (requiredEnd > midi->capturedEnd) {
                midi->capturedEnd = requiredEnd;
                for (auto &take : midi->preview)
                    take.end = midi->loop ? midi->loopEndTick : std::max(take.end, requiredEnd);
            }
        }
        midi->closeHeldNotes();
        return midi;
    }

    bool finished() const noexcept {
        return state != engine::MidiCaptureState::Waiting && state != engine::MidiCaptureState::Recording;
    }

    struct PassPlacement {
        std::vector<std::vector<recording::MidiExpressionLane>> expressions;
        std::vector<std::vector<recording::MidiControllerLane>> controllers;
        std::vector<recording::MidiLinearTake> takes;
    };
    struct Placement {
        std::vector<PassPlacement> passes;
        std::vector<recording::MidiLoopOverdubPass> loopPasses;

        std::span<const recording::MidiLinearTake> linear() const {
            return passes.empty() ? std::span<const recording::MidiLinearTake>{} : passes.front().takes;
        }
    };
    bool canTryCapture(const engine::Session &session) const {
        // Capture is a separate, bounded live history. A recovered journal
        // or an empty armed track cannot tell us that the performance is in it.
        if (recoveredTake)
            return false;
        const auto played = [](const Track::Pass &part) {
            return !part.notes.empty() || !part.controllerPoints.empty();
        };
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            const auto &track = tracks[i];
            if ((played(track.capture) || std::ranges::any_of(track.completed, played)) &&
                session.midiHistoryAvailable(preview[i].track))
                return true;
        }
        return false;
    }

    Placement placements(RowIds &rows, const SnapshotReader &current) {
        Placement placement;
        const auto passCount = loop ? tracks.front().completed.size() + 1 : 1;
        placement.passes.resize(passCount);
        for (auto &result : placement.passes) {
            result.expressions.resize(tracks.size());
            result.controllers.resize(tracks.size());
            result.takes.reserve(tracks.size());
        }
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            auto &track = tracks[i];
            const auto &span = preview[i];
            const auto clip = rows.next("clips");
            const auto name = shownTrackName(current, span.track);
            for (std::size_t passIndex = 0; passIndex < passCount; ++passIndex) {
                auto &result = placement.passes[passIndex];
                const bool last = passIndex + 1 == passCount;
                auto &material = last ? track.capture : track.completed[passIndex];
                for (auto &[key, points] : material.expression) {
                    const auto &note = material.notes[static_cast<std::size_t>(key.first - 1)];
                    std::erase_if(points, [&note](const auto &point) { return point.time_ticks > note.duration; });
                    if (!points.empty())
                        result.expressions[i].push_back({key.first, key.second, points});
                }
                for (auto &[address, points] : material.controllerPoints) {
                    // Crossing a Monitor Auto boundary can change the clock for the next control.
                    std::stable_sort(points.begin(), points.end(), [](const auto &a, const auto &b) {
                        return a.timeTicks < b.timeTicks;
                    });
                    result.controllers[i].push_back({address.first, address.second, points});
                }
                result.takes.push_back({span.track, clip, span.start, span.end - span.start,
                                        name.empty() ? "Take" : name, material.notes, result.expressions[i],
                                        overdub, result.controllers[i]});
            }
        }
        if (loop)
            for (const auto &result : placement.passes)
                placement.loopPasses.push_back({result.takes});
        return placement;
    }
};

struct ProjectDocument::TakePublication {
    engine::AudioRecordingResult recorded;
    std::unique_ptr<MidiRecording> midi;
    std::string midiProblem;
    std::stop_source stop;
    std::future<recording::StagedTake> staging;
    recording::StagedTake staged;
    std::future<recording::RecordingEdit> publication;
    std::future<std::string> cleanup;
    TakeLanded outcome;
    std::vector<recording::ClipIds> ids;
    bool retried = false;

    ~TakePublication() { stop.request_stop(); }
    void startStaging(const std::filesystem::path &folder) {
        staged = {};
        staging = std::async(std::launch::async, [recorded = recorded, folder, stop = stop.get_token()] {
            return recording::stageTake(recorded, folder, stop);
        });
    }
};

struct ProjectDocument::RecoveryWork {
    std::stop_source stop;
    std::future<recording::RecoveryTake> result;
    ~RecoveryWork() { stop.request_stop(); }
};

struct ProjectDocument::SaveJob {
    using Phase = SaveProgress::Phase;
    std::filesystem::path path;
    SaveKind kind;
    StoreFileCollision collision;
    std::optional<media::FileIdentity> expectedTarget;
    bool keepUndoHistory;
    Phase phase = Phase::waitingForRecording;
    bool wasRecording;
    bool keptTake = false;
    bool switched = false;
    bool readersSwitched = false;
    // How many more times the copy is made when the project was written to while a worker copied it.
    // The window stays in use during a save, so a click, Play or an edit can each do that.
    static constexpr int repeatsAllowed = 2;
    int repeats = 0;
    std::string adoptionWarning, stateWarning;
    std::chrono::steady_clock::time_point recordingDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    std::stop_source stop;
    StoreFileSave file;
    mutable std::mutex progressMutex;
    StoreSaveProgress progress;
    struct RetirementResult {
        std::string warning;
        std::function<bool()> remainingCleanup;
    };
    std::future<StoreFileResult> copy;
    std::future<RetirementResult> retirement;

    SaveJob(std::filesystem::path output, SaveKind operation, bool recording, StoreFileCollision collisionMode,
            const media::FileIdentity *confirmedTarget, bool keepUndo)
        : path(std::move(output)), kind(operation), collision(collisionMode),
          expectedTarget(confirmedTarget ? std::optional{*confirmedTarget} : std::nullopt),
          keepUndoHistory(keepUndo), wasRecording(recording) {}
    ~SaveJob() { stop.request_stop(); }
    bool terminal() const noexcept {
        return phase == Phase::succeeded || phase == Phase::cancelled || phase == Phase::failed;
    }
    SaveProgress status() const {
        std::lock_guard lock(progressMutex);
        auto display = phase;
        if (phase == Phase::copying && progress.phase != StoreSavePhase::copying)
            display = progress.phase == StoreSavePhase::relocating ? Phase::relocating : Phase::finishing;
        return {display, progress.pagesCopied, progress.totalPages, switched};
    }
};
struct ProjectDocument::UntitledCleanupJob {
    // Bounded retries with a pause between passes so deferred Untitled cleanup
    // runs only on a background worker and never spins or hashes on the UI thread.
    static constexpr int maxAttempts = 8;
    static constexpr auto retryInterval = std::chrono::milliseconds(250);
    std::function<bool()> pending;
    std::future<std::function<bool()>> worker;
    std::chrono::steady_clock::time_point nextAttempt{};
    int attempts = 0;
    bool active() const noexcept { return static_cast<bool>(pending) || worker.valid(); }
};
struct ProjectDocument::TrackRenderWork {
    using Result = std::variant<std::string, freeze::FreezeEdit, clip_edit::TrackBounce, clip_edit::MaterialEdit>;
    AppliedSource source;
    std::uint64_t generation = 0;
    std::int64_t dataVersion = 0;
    std::optional<std::int64_t> head;
    std::string label;
    std::shared_ptr<render::HeavyJobLease> lease;
    std::shared_ptr<render::HostDispatch> host = std::make_shared<render::HostDispatch>();
    std::future<Result> completion;
    std::optional<Result> ready;
    bool takesDevices = false;
    bool cancelledForSaveAs = false;
    std::vector<std::string> unplayable; // SC-693: racks left out of the render, named in its result
    std::jthread worker;
};
namespace {
void appendSharedStorageWarning(const Store &store, std::string &warning) {
    if (!store.synchronizedLocation())
        return;
    if (!warning.empty())
        warning += ' ';
    warning += store.readOnly() ? "This read-only project is in a synced or network folder."
                               : "This project is in a synced or network folder. Committed edits are kept in its .adi file. "
                                 "Close it before copying it or opening it elsewhere.";
}

bool ordinaryTrack(const engine::TrackNode &track) {
    return track.kind == "audio" || track.kind == "midi" || track.kind == "instrument";
}

long double trackRenderLength(Store &store, const engine::TrackNode &track, double tailSeconds) {
    if (track.frozen) {
        SQLite::Statement cache(store.db(), "SELECT frames,sample_rate FROM frozen_renders WHERE track_id=?");
        cache.bind(1, track.id);
        if (!cache.executeStep() || cache.getColumn(1).getDouble() <= 0)
            throw std::runtime_error("The track has no usable freeze cache.");
        return static_cast<long double>(cache.getColumn(0).getInt64()) / cache.getColumn(1).getDouble();
    }
    edit::TimeMap time(store.db());
    // A receiver can have no clips of its own. Follow the instrument feeds that
    // Freeze captures, including those of group members. UNION stops cycles.
    std::string subtree = R"sql(
        WITH RECURSIVE subtree(id) AS (
            SELECT ? UNION SELECT tracks.id FROM tracks JOIN subtree ON tracks.parent_id=subtree.id
    )sql";
    if (store.db().tableExists("track_inputs"))
        subtree += R"sql(
            UNION SELECT t.source_track_id FROM track_inputs t JOIN subtree ON t.track_id=subtree.id
                WHERE t.tap='plugin_output'
        )sql";
    if (store.db().tableExists("midi_track_outputs"))
        subtree += R"sql(
            UNION SELECT m.track_id FROM midi_track_outputs m JOIN subtree ON m.destination_track_id=subtree.id
        )sql";
    SQLite::Statement ends(store.db(), subtree + R"sql(
        )
        SELECT time_base,pos_ticks,length_ticks,pos_ns,length_ns FROM clips
            WHERE lane_id IS NULL AND track_id IN subtree
    )sql" + engine::excludeSlotClips(store.db(), "clips.id"));
    ends.bind(1, track.id);
    long double end = 0;
    while (ends.executeStep()) {
        const bool absolute = ends.getColumn(0).getInt() == 1;
        const auto position = ends.getColumn(absolute ? 3 : 1).getInt64();
        const auto length = ends.getColumn(absolute ? 4 : 2).getInt64();
        const auto last = edit::addTime(position, length);
        const long double seconds = absolute ? static_cast<long double>(last) / 1000000000.0L : time.seconds(last);
        end = std::max(end, seconds);
    }
    return end > 0 ? end + tailSeconds : 0;
}

std::unique_ptr<library::Index> openSampleDefaults(const std::filesystem::path &file) {
    if (file.empty() || !std::filesystem::exists(file))
        return {};
    std::string error;
    auto index = library::Index::open(file, error, false);
    if (!index)
        throw std::runtime_error("cannot read sample defaults from the Library: " + error);
    return index;
}

// The waveform worker checks out its read-only store for a build. A Save As
// can release the idle reader immediately, and an in-flight build hands it
// back only if the document still uses its file.
WaveformCache::BuildSource peaksFrom(std::shared_ptr<WaveformSource> source) {
    return [source = std::move(source)](std::optional<std::int64_t> mediaId, const std::string &stateHash,
                                       std::stop_token stop) {
        WaveformSource::Read read(*source);
        auto &reader = read.store;
        if (!reader) {
            StoreError error{};
            reader = Store::open(read.file, error, true);
            if (!reader) {
                media::PeakResult refused;
                refused.problem = media::PeakProblem::database;
                refused.detail = "the project could not be read for its waveforms: " + std::string(toString(error));
                return refused;
            }
        }
        constexpr std::uint32_t fineBinsPerChannel = 65536;
        if (mediaId)
            return media::buildMediaPeaks(*reader, *mediaId, fineBinsPerChannel, stop, nullptr,
                                         media::PeakCacheResolution::PreferRequested);
        try {
            if (stop.stop_requested()) return media::PeakResult{media::PeakProblem::cancelled, {}, {}};
            const auto bytes = reader->getStateBlob(stateHash);
            if (!bytes || bytes->empty() || bytes->size() > 40u * 1024u * 1024u)
                return media::PeakResult{media::PeakProblem::invalidSource, "The embedded sample state is unavailable.", {}};
            return device::buildBuiltinSamplePeaks(json_reader::fromCbor(*bytes), stop);
        } catch (const std::exception &e) {
            return media::PeakResult{media::PeakProblem::invalidSource, e.what(), {}};
        }
    };
}
// SC-684. The engine keeps the frozen tracks it plays until Stop, so an edit that changes them
// is refused before it is written.
constexpr char kStopPlaybackFirst[] = "Stop playback first.";
// `track`, or a track it holds, plays frozen audio.
bool holdsFrozenTrack(SQLite::Database &db, std::int64_t track) {
    SQLite::Statement read(db, "WITH RECURSIVE held(id) AS (SELECT ? UNION "
                               "SELECT t.id FROM tracks t JOIN held h ON t.parent_id=h.id) "
                               "SELECT EXISTS(SELECT 1 FROM frozen_renders WHERE track_id IN (SELECT id FROM held))");
    read.bind(1, track);
    return read.executeStep() && read.getColumn(0).getInt() != 0;
}
// Undoing or redoing the step changes which tracks play frozen: a freeze, an unfreeze, or a track
// deleted or brought back with its frozen audio. An entry that cannot be read counts as one.
bool stepChangesFreeze(SQLite::Database &db, std::int64_t txnId) {
    SQLite::Statement read(db, "SELECT op_type, payload, inverse FROM ops WHERE txn_id=? AND tags<>'ephemeral'");
    read.bind(1, txnId);
    while (read.executeStep()) {
        const auto type = read.getColumn(0).getString();
        if (type == "track.setFreeze" || type == "group.setFreezeScope" || type == history_detail::kRestoreRedoOp)
            return true;
        if (type != "track.create" && type != "track.delete")
            continue;
        for (const int column : {1, 2}) {
            const auto blob = read.getColumn(column);
            if (blob.isNull())
                continue;
            std::string error;
            const auto *bytes = static_cast<const std::byte *>(blob.getBlob());
            const auto payload =
                decodeFromLog(std::span<const std::byte>(bytes, static_cast<std::size_t>(blob.getBytes())), error);
            if (!payload || payload->dump().find("\"frozen_renders\"") != std::string::npos)
                return true;
            const auto id = payload->find("id");
            if (id != payload->end() && id->is_number_integer() && holdsFrozenTrack(db, id->get<std::int64_t>()))
                return true;
        }
    }
    return false;
}
} // namespace
// SC-166. The journal is shared. Only this connection publishes to this observer.
// A discontinuity before a local commit catches even a writer that slipped in
// after the last frame. Actor names alone cannot distinguish two user windows.
struct ProjectDocument::WindowHistory final : AppliedObserver {
    AppliedSubscription subscription;
    std::int64_t version = 0;
    std::optional<std::int64_t> known, boundary;

    void observeHead(std::optional<std::int64_t> head) {
        if (head != known)
            boundary = known = head;
    }
    void committed(std::shared_ptr<const AppliedBatch> batch) override {
        observeHead(batch->beforeHead());
        known = batch->afterHead();
    }
    void sourceInvalidated(const AppliedSource &, AppliedSourceInvalidation) override {}
};

void ProjectDocument::watchProjectWrites() {
    auto &db = store_->db();
    db.setBusyTimeout(25); // Bound contention on the window connection only.
    auto history = std::make_shared<WindowHistory>();
    history->version = db.execAndGet("PRAGMA main.data_version").getInt64();
    history->known = History(*store_).head();
    if (windowHistory_)
        history->boundary = windowHistory_->boundary;
    history->subscription = appliedSource(*store_).observe(history).subscription;
    windowHistory_ = std::move(history);
    ops_.limitWindowUndo([this](std::int64_t head) {
        return windowHistory_->known == head && windowHistory_->boundary != head;
    });
}

bool ProjectDocument::pollProjectWrites() {
    auto &db = store_->db();
    if (!windowHistory_ || !sqlite3_get_autocommit(db.getHandle())) return true;
    try {
        // SQLite increments this connection's value only for other connections.
        const auto version = db.execAndGet("PRAGMA main.data_version").getInt64();
        const bool changed = version != windowHistory_->version;
        if (!changed && !parameterOps_.hasReadyOutsideRetry()) return true;
        const auto clone = [this](std::int64_t id, std::string &reason) { return clonePluginEditorDevice(id, reason); };
        parameterOps_.followOutsideEdits(*store_, captureNowMs(), clone);
        if (changed) {
            view_.refresh(*store_, session_.overriddenLanes());
            windowHistory_->observeHead(History(*store_).head());
            windowHistory_->version = version;
        }
        return true;
    } catch (const std::exception &e) {
        error_ = e.what(); // Keep the old version and retry after contention clears.
        return false;
    }
}

// SC-298. The song always contains the active settings. The other side lives only
// in this document. Follow committed history receipts, including a multi-step move,
// so a failed Undo or a cancelled preview can never change the selected bank.
struct ProjectDocument::DeviceBanks final : AppliedObserver {
    struct Stream {
        std::string hash, hint;
        std::vector<std::byte> opener;
        // The other bank can outlive the last Undo step holding this blob.
        std::shared_ptr<const std::vector<std::byte>> stored;
    };
    struct Values {
        std::map<std::string, double> params;
        std::map<std::string, Stream> streams;
    };
    struct State {
        std::int64_t ref;
        bool b;
        std::shared_ptr<const Values> other;
    };
    struct Switch {
        std::int64_t id;
        State before, after;
    };
    std::map<std::int64_t, State> active;
    std::map<std::int64_t, Switch> switches;
    AppliedSubscription subscription;

    static bool isFilter(const device::DeviceInstance &instance) {
        return instance.identity().format == "internal" &&
               instance.identity().uid == "org.adidaw.builtin.auto-filter";
    }
    // Repeated switches can hold the same sample in several Undo entries.
    std::map<std::string, std::weak_ptr<const std::vector<std::byte>>> blobs;
    std::shared_ptr<const Values> settings(const Store &store, const rows::Model &model,
                                           std::int64_t id, const device::DeviceInstance &instance) {
        auto result = std::make_shared<Values>();
        const bool filter = isFilter(instance);
        for (const auto &param : model.pluginParams) {
            if (param.deviceId != id) continue;
            // SC-480. Keep the Type as the device's eleven-choice position.
            // A row without a real value is on the older ten-choice scale.
            const auto value = filter && param.paramId == "1" ?
                std::round(param.real.value_or(param.normalized * 9)) / 10 : param.normalized;
            result->params.emplace(param.paramId, value);
        }
        for (const auto &row : model.pluginState) {
            if (row.deviceId != id) continue;
            auto &cached = blobs[row.hash];
            auto bytes = cached.lock();
            if (!bytes) {
                if (auto data = store.getStateBlob(row.hash)) {
                    bytes = std::make_shared<const std::vector<std::byte>>(std::move(*data));
                    cached = bytes;
                }
            }
            result->streams.emplace(row.role, Stream{row.hash, row.formatHint, {}, std::move(bytes)});
        }
        // Removing a plugin_state row alone does not unload the playing sample.
        // Keep the original empty slot so switching back can actually load it.
        for (const auto &role : instance.stateRoles()) {
            if (result->streams.contains(role)) continue;
            const auto bytes = instance.saveState(role);
            if (bytes.empty()) continue;
            const auto data = std::as_bytes(std::span(bytes));
            const auto hash = media::blake3Bytes(data);
            if (hash)
                result->streams.emplace(role, Stream{hash.hex, role.starts_with("sample:") ?
                    "adi.builtin.sample.cbor.v1" : "internal", {data.begin(), data.end()}, {}});
        }
        return result;
    }
    void committed(std::shared_ptr<const AppliedBatch> batch) override {
        if (batch->kind() == AppliedBatchKind::Commit) return;
        for (const auto &op : batch->operations()) {
            const auto step = switches.find(op.seq);
            if (step == switches.end()) continue;
            const auto &change = step->second;
            active.insert_or_assign(change.id, op.inverse ? change.before : change.after);
        }
    }
    void sourceInvalidated(const AppliedSource &, AppliedSourceInvalidation) override {}
};

void ProjectDocument::refreshBanks() {
    if (!banks_->subscription.active())
        banks_->subscription = std::move(appliedSource(*store_).observe(banks_).subscription);
    const auto &model = session_.model();
    auto &active = banks_->active;
    std::erase_if(active, [&](const auto &item) {
        const auto *entry = session_.entryFor(item.first);
        return !entry || entry->retired || entry->resolvedPluginRef != item.second.ref;
    });
    for (const auto &row : model.devices) {
        if (active.contains(row.id) || !row.pluginRefId || row.isRack) continue;
        const auto *entry = session_.entryFor(row.id);
        if (!entry || entry->retired || entry->resolvedFormat != "internal" || !findBuiltin(entry->resolvedUid)) continue;
        if (const auto *instance = session_.instanceFor(row.id); instance && instance->loaded())
            active.emplace(row.id, DeviceBanks::State{*row.pluginRefId, false,
                                                      banks_->settings(*store_, model, row.id, *instance)});
    }
}

ProjectDocument::ProjectDocument(std::unique_ptr<Store> s, std::string name)
    : store_(std::move(s)), name_(std::move(name)), dailyHistory_(*store_),
      dailyHistorySource_(appliedSource(*store_)), dailyHistorySequence_(dailyHistorySource_.sequence()),
      ops_(*store_, view_), views_(*store_),
      sessionState_(*store_), waveformSource_(std::make_shared<WaveformSource>(store_->path())),
      waveforms_(peaksFrom(waveformSource_), [source = waveformSource_](std::int64_t mediaId, const std::string &hash,
                                                                      std::stop_token stop) {
          WaveformSource::Read read(*source);
          auto &reader = read.store;
          if (!reader) {
              StoreError error{};
              reader = Store::open(read.file, error, true);
          }
          return reader ? media::buildMediaTransients(*reader, mediaId, hash, stop) : std::vector<std::uint64_t>{};
      }) {
    store_->deferHistoryCompaction(true); // SC-171: compacted in tick(), between edits
    store_->setTransportActiveCheck([this] {
        return mailbox_.playing() || mailbox_.desiredPlaying() || recording_ || landing_;
    });
    if (!store_->readOnly()) rackSettingsHead_ = rackFollowHead_ = rackOpenHead_ = History(*store_).head();
    sessionState_.followSelectedTrack([this](std::int64_t track) { session_.setSelectedTrack(track); });
    // Every refresh the submitter makes carries the session's overridden lanes (N26); the set is
    // the session's own member, alive as long as this document.
    ops_.followOverrides(session_.overriddenLanes());
    banks_ = std::make_shared<DeviceBanks>();
    feed_.comparingB = [this](std::int64_t id) {
        const auto it = banks_->active.find(id);
        return it != banks_->active.end() && it->second.b;
    };
    feed_.trackName = [this](std::int64_t id) {
        const auto shown = view_.current();
        return shown ? shownTrackName(SnapshotReader(shown), id) : std::string{};
    };
    const auto allowNavigation = [this](std::string &reason) {
        const auto guard = gesture::detail::beginNavigation(*store_);
        if (guard.status.ok()) return true;
        reason = guard.status.message;
        return false;
    };
    ops_.prepareProjectUndo([this, allowNavigation](std::string &reason) {
        if (!freezeStepAllowed(false, reason)) return false;
        if (!allowNavigation(reason)) return false;
        if (settlePluginEditors()) return true;
        reason = error_;
        return false;
    });
    ops_.prepareProjectRedo([this, allowNavigation](std::string &reason) {
        if (!freezeStepAllowed(true, reason)) return false;
        if (!allowNavigation(reason)) return false;
        if (settlePluginEditors()) return true;
        reason = error_;
        return false;
    });
    ops_.prepareProjectHistoryJump(
        [this, allowNavigation](std::optional<std::int64_t> targetSeq, std::optional<std::int64_t> snapshotId,
                                std::string &reason) {
            if (!freezeHistoryJumpAllowed(targetSeq, snapshotId, reason)) return false;
            if (!allowNavigation(reason)) return false;
            if (settlePluginEditors()) return true;
            reason = error_;
            return false;
        });
    ops_.landHeldEdits([this](std::string &reason) {
        if (landHeldEdits()) return true;
        reason = error_;
        return false;
    });
    ops_.prepareProjectKeptRedo([this](std::string &reason) {
        if (!playbackHoldsFreeze()) return true;
        reason = kStopPlaybackFirst;
        return false;
    });
    ops_.validateRouting([this](std::string &reason) { return validateNoSidechainCycle(reason); });
    const auto lifetime = session_.lifetimeToken();
    analysis_ = std::make_shared<SharedAnalysis>(
        [this, lifetime](engine::ScopeSource source, double seconds) -> std::shared_ptr<const engine::ScopeTap> {
            if (lifetime.expired()) return std::shared_ptr<const engine::ScopeTap>{};
            auto &held = analysisSources_[source];
            if (!held.lease || held.seconds != seconds) {
                // Prepare the new history while the old lease still holds its publication.
                auto replacement = session_.requestScope({source, seconds});
                held.lease = std::move(replacement);
                held.seconds = seconds;
            }
            return held.lease.tap();
        },
        [this, lifetime](engine::ScopeSource source) {
            if (!lifetime.expired()) analysisSources_.erase(source);
        });
    parameterOps_.setNativeAutomation([this](std::int64_t id,const device::ParamDescriptor &descriptor,
                                             engine::ParamEventKind kind,double before,double after,
                                             const std::shared_ptr<const gesture::OwnerToken> &owner) {
        return observeNativeAutomation(id,descriptor,kind,before,after,owner);
    });
}
void ProjectDocument::AutomationPass::append(std::int64_t sample,double nextValue) {
    AutomationPoint point{};point.time=sample;point.value=nextValue;
    point.curve=static_cast<std::uint8_t>(stepped ? engine::CurveShape::Hold : engine::CurveShape::Linear);
    auto &span=spans.back().points;
    if(!span.empty() && span.back().time==sample)span.back()=point;
    else span.push_back(point);
}
void ProjectDocument::AutomationPass::hold(std::int64_t sample,double held) {
    auto &span=spans.back().points;
    if(span.empty() || sample<=span.back().time)return;
    if(span.size()>=2 && span[span.size()-2].value==held && span.back().value==held)
        span.back().time=sample;
    else
        append(sample,held);
}
void ProjectDocument::AutomationPass::advance(const engine::Session::DriverClock &clock,bool fromTick) {
    if(spans.empty() || !last.playing)return;
    const double held=spans.back().points.back().value;
    const auto streamedDelta=clock.streamedFrames-last.streamedFrames;
    const auto sampleDelta=clock.sample-last.sample;
    if(clock.revision!=last.revision || clock.sampleRate!=last.sampleRate || !clock.playing) {
        append(last.sample,held);
        if(clock.playing) {
            spans.push_back({clock.sampleRate,{}});
            // A rate change relocates the transport and clears its streamed
            // frame count. If it continued at the same song time, cover the
            // first block too, even when the owner observed it after render.
            auto first=clock.sample;
            if(clock.sampleRate!=last.sampleRate && last.sampleRate>0 && clock.sampleRate>0 &&
               clock.sample>=clock.streamedFrames) {
                const auto start=clock.sample-clock.streamedFrames;
                const auto scaled=static_cast<long double>(last.sample)/last.sampleRate*clock.sampleRate;
                if(std::abs(scaled-static_cast<long double>(start))<=0.5L)first=start;
            }
            append(first,held);
        }
        movedSinceTick=false;
    } else if(streamedDelta>sampleDelta || clock.sample<last.sample) {
        // Finish only a loop the previous playhead could have reached.
        // A shorter loop may already have folded the playhead behind the last point.
        const auto wrapBegin=last.loopBegin;
        const auto wrapEnd=last.loopEnd;
        if(wrapEnd>wrapBegin && last.sample<=wrapEnd && streamedDelta>=wrapEnd-last.sample) {
            append(wrapEnd,held);
            const auto remaining=streamedDelta-(wrapEnd-last.sample);
            if(remaining>=wrapEnd-wrapBegin) {
                spans.push_back({clock.sampleRate,{}});
                append(wrapBegin,held);
                append(wrapEnd,held);
            }
            spans.push_back({clock.sampleRate,{}});
            append(std::min(wrapBegin,clock.sample),held);
        } else {
            append(last.sample,held);
            spans.push_back({clock.sampleRate,{}});
            append(clock.sample,held);
        }
        movedSinceTick=false;
    } else if(fromTick && clock.sample>last.sample) {
        if(!stepped && !movedSinceTick)
            hold(clock.sample,held);
        movedSinceTick=false;
    }
    last=clock;
}
void ProjectDocument::AutomationPass::value(const engine::Session::DriverClock &clock,double nextValue) {
    advance(clock,false);
    if(!clock.playing)return;
    if(spans.empty() || !last.playing)spans.push_back({clock.sampleRate,{}});
    auto &span=spans.back().points;
    const bool changed=span.empty() || span.back().value!=nextValue;
    if(!stepped && span.size()>=2 && span[span.size()-2].value==span.back().value &&
       span.back().time==clock.sample && span.back().value!=nextValue) {
        if(span.back().time-1>span[span.size()-2].time)span.back().time=clock.sample-1;
        else span.pop_back();
    }
    if(!span.empty() && span.back().value!=nextValue)touched=true;
    if(span.empty() && target.defaultValue!=nextValue)touched=true;
    if(!stepped && !span.empty() && span.back().value==nextValue)hold(clock.sample,nextValue);
    else append(clock.sample,nextValue);
    if(changed)movedSinceTick=true;
    last=clock;
}
void ProjectDocument::AutomationPass::close(const engine::Session::DriverClock &clock) {
    advance(clock,false);
    if(!spans.empty() && last.playing) {
        if(!stepped)hold(last.sample,spans.back().points.back().value);
        else append(last.sample,spans.back().points.back().value);
    }
}

namespace {
std::optional<automation::LaneSpec> mixerLane(Store &store,const OpRequest &request) {
    automation::LaneSpec lane;
    lane.ownerId=request.payload.at("id");
    lane.valueDomain="real";
    const char *sql=nullptr;
    if(request.opType=="mixer.setVolume") {
        lane.paramRef="volume";lane.paramName="Volume";lane.unit="dB";lane.minValue=-150;lane.maxValue=6;
        sql="SELECT volume_db FROM mixer_strip WHERE track_id=?";
    } else if(request.opType=="mixer.setPan") {
        lane.paramRef="pan";lane.paramName="Pan";lane.minValue=-1;lane.maxValue=1;
        sql="SELECT pan FROM mixer_strip WHERE track_id=?";
    } else if(request.opType=="mixer.setPanLeft" || request.opType=="mixer.setPanRight") {
        const bool left=request.opType=="mixer.setPanLeft";
        lane.paramRef=left?"panLeft":"panRight";lane.paramName=left?"Left Pan":"Right Pan";
        lane.defaultValue=left?-1:1;lane.minValue=-1;lane.maxValue=1;
        sql=left?"SELECT pan_left FROM mixer_pan_settings WHERE track_id=?":
                 "SELECT pan_right FROM mixer_pan_settings WHERE track_id=?";
    } else if(request.opType=="routing.setGain") {
        lane.ownerKind="routing";lane.paramRef="gain_db";lane.paramName="Send";lane.unit="dB";
        lane.minValue=-150;lane.maxValue=0;
        sql="SELECT gain_db FROM routing WHERE id=? AND kind='send'";
    } else return std::nullopt;
    SQLite::Statement value(store.db(),sql);value.bind(1,lane.ownerId);
    if(value.executeStep())lane.defaultValue=value.getColumn(0).getDouble();
    if(lane.minValue)lane.minValue=std::min(*lane.minValue,lane.defaultValue);
    if(lane.maxValue)lane.maxValue=std::max(*lane.maxValue,lane.defaultValue);
    return lane;
}
std::int64_t matchingLane(Store &store,const automation::LaneSpec &lane) {
    SQLite::Statement lookup(store.db(),
        "SELECT id FROM automation_lanes WHERE owner_kind=? AND owner_id=? AND param_ref=? AND value_domain=?"
        " ORDER BY enabled DESC,id LIMIT 1");
    lookup.bind(1,lane.ownerKind);lookup.bind(2,lane.ownerId);lookup.bind(3,lane.paramRef);lookup.bind(4,lane.valueDomain);
    return lookup.executeStep()?lookup.getColumn(0).getInt64():0;
}
std::optional<std::int64_t> activeDeviceAutomationLane(Store &store, engine::Session &session,
                                                       std::int64_t id, const std::string &param) {
    const auto *instance = session.instanceFor(id);
    if (!instance) return std::nullopt;
    const auto ref = engine::automationParamRef(instance->identity().format, param);
    if (!ref) return std::nullopt;
    automation::LaneSpec target;
    target.ownerKind = "device";
    target.ownerId = id;
    target.paramRef = *ref;
    const auto lane = matchingLane(store, target);
    if (lane <= 0 || session.overriddenLanes().contains(lane) ||
        session.writingAutomationLanes().contains(lane))
        return std::nullopt;
    return lane;
}
bool sameLane(const automation::LaneSpec &a,const automation::LaneSpec &b) {
    return a.ownerKind==b.ownerKind && a.ownerId==b.ownerId && a.paramRef==b.paramRef;
}
std::pair<std::string_view,std::string_view> automationEndpoint(gesture::ScalarKind kind) noexcept {
    switch(kind) {
        case gesture::ScalarKind::TrackVolume: return {"track","volume"};
        case gesture::ScalarKind::TrackPan: return {"track","pan"};
        case gesture::ScalarKind::TrackPanLeft: return {"track","panLeft"};
        case gesture::ScalarKind::TrackPanRight: return {"track","panRight"};
        case gesture::ScalarKind::RoutingGain: return {"routing","gain_db"};
        default: return {{},{}};
    }
}
const char *driverOpType(gesture::ScalarKind kind) noexcept {
    switch(kind) {
        case gesture::ScalarKind::TrackVolume: return "mixer.setVolume";
        case gesture::ScalarKind::TrackPan: return "mixer.setPan";
        case gesture::ScalarKind::TrackPanLeft: return "mixer.setPanLeft";
        case gesture::ScalarKind::TrackPanRight: return "mixer.setPanRight";
        case gesture::ScalarKind::RoutingGain: return "routing.setGain";
        default: return nullptr;
    }
}
bool isParkedSilencePeer(const gesture::RelativeScalarSelection &selection,std::int64_t id,double savedNative) noexcept {
    if(id==selection.driver || !selection.domain.silence)return false;
    const auto started=std::find_if(selection.startCoordinates.begin(),selection.startCoordinates.end(),
                                    [id](const auto &pair){return pair.first==id;});
    return started!=selection.startCoordinates.end() ? started->second<=selection.domain.minimum
                                                     : savedNative<=selection.domain.minimum;
}
bool hasAuthoredPoints(const engine::AutomationLaneNode &lane) noexcept {
    return std::any_of(lane.envelopes.begin(),lane.envelopes.end(),
                       [](const auto &env){return env && !env->points.empty();});
}
std::int64_t currentDocumentTick(const engine::Snapshot &snapshot,const engine::Session &session,
                                 const TransportMailbox &mailbox) noexcept {
    if(!snapshot.tempo)return 0;
    engine::Session::DriverClock clock;
    const auto sample=session.readDriverClock(clock)?clock.sample:mailbox.position();
    const auto mailboxRate=mailbox.sampleRate();
    const double rate=mailboxRate>0?mailboxRate:snapshot.sampleRate;
    return rate>0?snapshot.tempo->secondsToTicks(static_cast<double>(std::max<std::int64_t>(0,sample))/rate):0;
}
void populateAutomatedOrigins(gesture::RelativeScalarSelection &selection,const engine::Snapshot *snapshot,
                              const engine::Session &session,const TransportMailbox &mailbox) {
    if(!snapshot || !selection.startCoordinates.empty())return;
    const auto [ownerKind,paramRef]=automationEndpoint(selection.kind);
    if(ownerKind.empty())return;
    const auto tick=currentDocumentTick(*snapshot,session,mailbox);
    const auto captureOrPark=[&](std::int64_t id) {
        if(const auto played=followedLane(*snapshot,ownerKind,id,paramRef,tick);played.value) {
            // A silent peer must keep following its own envelope. Exclude it
            // from the live preview as well as the final write.
            if(id!=selection.driver && selection.domain.silence && *played.value<=selection.domain.minimum)
                return true;
            selection.startCoordinates.emplace_back(id,*played.value);
        }
        return false;
    };
    if(std::find(selection.selected.begin(),selection.selected.end(),selection.driver)!=selection.selected.end()) {
        std::erase_if(selection.selected,captureOrPark);
    } else {
        captureOrPark(selection.driver);
    }
}
} // namespace

std::string ProjectDocument::close(std::unique_ptr<ProjectDocument> document) {
    if (!document) return {};
    document->flushDailyHistory();
    auto store = document->store_;
    document.reset();
    if (store->close()) return {};
    return "ADI could not finish saving \"" + media::pathUtf8(store->path().filename()) +
           "\" as one file. Keep the -wal and -shm files beside it. Reopen and close the song before moving it.";
}

ProjectDocument::~ProjectDocument() {
    if (store_) store_->setTransportActiveCheck({});
    parameterOps_.setNativeAutomation({});
    stopTrackRender();
    endExport();
    for (const auto& item : limiterReductionSources_)
        if (const auto mailbox = item.second.mailbox.lock()) mailbox->revokeObservers();
    analysis_->shutdown();
    // Hand any deferred Untitled cleanup back to Store so Store::~Store() runs it
    // after waveforms_ and session_ have destroyed and closed every old file handle
    // (required on Windows when a retired graph still holds the old take open).
    std::function<bool()> pendingCleanup;
    if (saveJob_ && saveJob_->phase == SaveProgress::Phase::finishing && saveJob_->retirement.valid()) {
        try {
            auto retired = saveJob_->retirement.get();
            if (saveJob_->kind == SaveKind::firstSave && saveJob_->readersSwitched && retired.remainingCleanup)
                pendingCleanup = std::move(retired.remainingCleanup);
        } catch (...) {}
    }
    if (untitledCleanup_) {
        std::function<bool()> deferred;
        if (untitledCleanup_->worker.valid()) {
            try {
                deferred = untitledCleanup_->worker.get();
            } catch (...) {}
        } else {
            deferred = std::move(untitledCleanup_->pending);
        }
        untitledCleanup_.reset();
        if (deferred)
            pendingCleanup = std::move(deferred);
    }
    if (pendingCleanup && store_)
        store_->restoreUntitledCleanup(std::move(pendingCleanup));
}
std::unique_ptr<ProjectDocument> ProjectDocument::open(const std::filesystem::path &path,
                                                       bool create, engine::DeviceLoader loader,
                                                       std::string &error, const RecordingDefaults *defaults,
                                                       const std::filesystem::path &templatePath,
                                                       bool initialAutomationArmed) {
    try {
        auto job = startOpen(path, create, std::move(loader), defaults, templatePath, initialAutomationArmed);
        while (job->phase() != OpenJob::Phase::ready && job->phase() != OpenJob::Phase::failed)
            job->advance();
        error = job->error();
        return job->takeDocument();
    } catch (const std::exception &e) {
        error = e.what();
        return {};
    }
}

ProjectDocument::OpenJob::OpenJob(std::filesystem::path path, bool create, engine::DeviceLoader loader,
                                 const RecordingDefaults *defaults, std::filesystem::path templatePath,
                                 bool initialAutomationArmed)
    : path_(std::move(path)), templatePath_(std::move(templatePath)), create_(create),
      automationArmed_(initialAutomationArmed), loader_(std::move(loader)) {
    if (defaults) defaults_ = *defaults;
}

ProjectDocument::OpenJob::~OpenJob() = default;

std::unique_ptr<ProjectDocument::OpenJob> ProjectDocument::startOpen(const std::filesystem::path &path,
                                                                    bool create, engine::DeviceLoader loader,
                                                                    const RecordingDefaults *defaults,
                                                                    const std::filesystem::path &templatePath,
                                                                    bool initialAutomationArmed) {
    return std::unique_ptr<OpenJob>(
        new OpenJob(path, create, std::move(loader), defaults, templatePath, initialAutomationArmed));
}

ProjectDocument::HistoryReload ProjectDocument::reopenAtStoredHistory(HistoryRestoreTarget target,
                                                                       std::int64_t nowUtc) {
    HistoryReload out;
    if (refuseDuringExport()) {
        out.error = error_;
        return out;
    }
    if (playbackHoldsFreeze()) {
        out.error = kStopPlaybackFirst;
        return out;
    }
    if (!deviceStopped_.load(std::memory_order_acquire)) {
        out.error = "Stop the audio device before restoring a stored version.";
        return out;
    }
    if (recording() || landingTake()) {
        out.error = "Wait for the take to finish before restoring a version.";
        return out;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        out.error = "Wait for the project save before restoring a version.";
        return out;
    }
    if (trackRender_) {
        out.error = "Wait for the track render before restoring a version.";
        return out;
    }
    if (!settleParameters()) {
        out.error = error_;
        return out;
    }
    History history(*store_);
    const auto priorHead = history.head();
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    History::Result result;
    if (const auto *snapshot = std::get_if<HistorySnapshotTarget>(&target)) {
        result = history.revertToSnapshot(snapshot->id, nowUtc, prepared);
    } else if (const auto *head = std::get_if<HistoryHeadTarget>(&target)) {
        result = history.moveTo(head->seq, nowUtc, prepared);
    } else if (const auto *kept = std::get_if<HistoryKeptRedoTarget>(&target)) {
        result = history.restoreKeptRedo(kept->id, prepared);
    } else {
        const auto step = std::get<HistoryStepTarget>(target);
        const bool undo = step.direction == HistoryDirection::Undo;
        const auto next = undo ? history.nextUndo() : history.nextRedo();
        if (!next || next->txnId != step.txnId) {
            out.error = "The history changed before the step could be restored.";
            return out;
        }
        result = undo ? history.undo(prepared) : history.redo(prepared);
    }
    if (!result.ok) {
        out.error = result.error;
        return out;
    }
    if (!result.sessionReloadRequired) {
        if (result.opsApplied != 0) {
            view_.refresh(*store_, session_.overriddenLanes());
            if (!synchronise())
                out.error = error_;
        }
        return out;
    }
    out.replayBaseChanged = true;
    updateDailyHistory();
    const auto opening = store_->openingHistory();
    const auto reopen = [&](std::string& error) {
        auto document = open(store_->path(), false, renderLoader_, error, nullptr, {}, automationArmed());
        if (document) {
            document->store_->inheritUntitledLease(*store_);
            if (opening) document->store_->retainOpeningHistory(opening->seq);
        }
        return document;
    };
    out.document = reopen(out.error);
    if (out.document)
        return out;
    const auto rollback = history.moveTo(priorHead, nowUtc, prepared);
    if (!rollback.ok) {
        out.error += " The previous version could not be restored: " + rollback.error;
        return out;
    }
    updateDailyHistory();
    std::string reloadError;
    out.document = reopen(reloadError);
    if (out.document)
        out.error += " The previous version was reopened.";
    else
        out.error += " Reopen the project to return to the previous version: " + reloadError;
    return out;
}

void ProjectDocument::HistoryReload::closeAfterFailure(std::unique_ptr<ProjectDocument> previous) {
    if (const auto warning = ProjectDocument::close(std::move(previous)); !warning.empty())
        error += " " + warning;
}

std::unique_ptr<ProjectDocument> ProjectDocument::OpenJob::takeDocument() {
    return phase_ == Phase::ready ? std::move(document_) : nullptr;
}

void ProjectDocument::OpenJob::fail(std::string reason) {
    document_.reset();
    if (const auto identity = std::exchange(templateIdentity_, std::nullopt)) {
        templateProblem_ = reason.empty() ? "the project could not be loaded" : std::move(reason);
        if (!discardUntouchedProject(path_, *identity))
            templateProblem_ += ". The provisional project could not be removed";
        // The template path was consumed in prepare(). Start a fresh session on the built-in Set.
        completedDevices_ = totalDevices_ = 0;
        error_.clear();
        phase_ = Phase::preparing;
        return;
    }
    if (!templateProblem_.empty())
        reason += ". Could not use the default template: " + templateProblem_;
    error_ = std::move(reason);
    phase_ = Phase::failed;
}

void ProjectDocument::OpenJob::prepare() {
    StoreError result{};
    std::unique_ptr<Store> store;
    if (!create_) {
        store = Store::open(path_, result);
    } else {
        if (const auto templatePath = std::exchange(templatePath_, {}); !templatePath.empty()) {
            const auto source = Store::open(templatePath, result, true);
            const auto copy = source ? source->createFromTemplate(path_, store)
                                     : StoreFileResult{false, std::string(toString(result)), {}};
            if (copy.ok) {
                templateIdentity_ = store->fileLease_->identity();
                error_ = copy.warning;
            } else {
                templateProblem_ = copy.error;
            }
        }
        if (!store) {
            store = defaults_ ? Store::createNewProject(path_, result, defaults_->quantize,
                                                        defaults_->keepMonitoringLatency, defaults_->defaultTempo,
                                                        defaults_->defaultTimeSigNumerator,
                                                        defaults_->defaultTimeSigDenominator)
                              : Store::createNewProject(path_, result);
        }
    }
    if (!store) {
        fail("Cannot open project: " + std::string(toString(result)));
        return;
    }
    const auto stem = path_.stem().u8string();
    document_.reset(new ProjectDocument(std::move(store),
                                       std::string(reinterpret_cast<const char *>(stem.data()), stem.size())));
    auto &doc = *document_;
    doc.createdNew_ = create_;
    if (!doc.recoverOpenPluginEditorStates()) {
        fail(doc.error_);
        return;
    }
    doc.watchProjectWrites();
    doc.view_.refresh(*doc.store_);
    // Legacy projects can keep their initial New project history floor.
    doc.ops_.protectRoot(kNewProjectLabel);
    if (!doc.view_.storeCurrent(*doc.store_)) {
        fail("The project changed while opening. Open it again to load the current version.");
        return;
    }
    engine::SessionSpec spec;
    spec.sampleRate = doc.view_.current()->sampleRate;
    spec.automationArmed = automationArmed_;
    doc.renderLoader_ = loader_;
    // A template attempt gets its own loader copy so a fallback can use the original.
    if (!doc.session_.beginLoad(*doc.store_, templateIdentity_ ? loader_ : std::move(loader_), spec)) {
        fail(doc.session_.error());
        return;
    }
    totalDevices_ = doc.session_.loadProgress().totalDevices;
    phase_ = totalDevices_ ? Phase::loadingDevices : Phase::buildingGraph;
}

void ProjectDocument::OpenJob::advance() {
    try {
        if (phase_ == Phase::preparing) {
            prepare();
            return;
        }
        if (phase_ == Phase::ready || phase_ == Phase::failed)
            return;
        auto &doc = *document_;
        if (phase_ == Phase::loadingDevices) {
            if (!doc.session_.loadNextDevice(*doc.store_)) {
                fail(doc.session_.error());
                return;
            }
            completedDevices_ = doc.session_.loadProgress().completedDevices;
            if (completedDevices_ == totalDevices_)
                phase_ = Phase::buildingGraph;
            return;
        }
        if (!doc.view_.storeCurrent(*doc.store_)) {
            fail("The project changed while opening. Open it again to load the current version.");
            return;
        }
        if (!doc.session_.finishLoad(*doc.store_)) {
            fail(doc.session_.error());
            return;
        }
        if (!doc.view_.storeCurrent(*doc.store_)) {
            fail("The project changed while opening. Open it again to load the current version.");
            return;
        }
        doc.realisedGeneration_ = doc.view_.generation();
        doc.parameterOps_.attachSession(doc.session_);
        doc.refreshBanks();
        doc.feed_.publish(doc.session_, doc.realisedGeneration_);
        doc.persistReportedLatencies();
        appendSharedStorageWarning(*doc.store_, doc.warning_);
        // SC-168, SPEC 11: a later minor preserves extensions on edit. Only a later major
        // requires read-only access by version alone. Keep the other opening notices too.
        const int major = doc.store_->schemaMajor(), minor = doc.store_->schemaMinor();
        if (major > kSchemaMajor || (major == kSchemaMajor && minor > kSchemaMinor)) {
            if (!doc.warning_.empty())
                doc.warning_ += ' ';
            doc.warning_ += "This project was made by a newer ADI (format " + std::to_string(major) + "." +
                            std::to_string(minor) + ", this build supports " + std::to_string(kSchemaMajor) + "." +
                            std::to_string(kSchemaMinor) + "). ";
            if (major > kSchemaMajor)
                doc.warning_ += "It opened read-only. Use a newer ADI to edit it.";
            else
                doc.warning_ += "This build cannot show everything in the project. Unseen data is kept as it is.";
        }
        if (doc.store_->readOnly() && major == kSchemaMajor) {
            if (!doc.warning_.empty())
                doc.warning_ += ' ';
            doc.warning_ += !doc.store_->upgradeRefusal().empty()
                                ? doc.store_->upgradeRefusal()
                                : "This project's file is write-protected, so it opened read-only. "
                                  "Use Save As to keep your changes.";
        }
        if (!templateProblem_.empty())
            error_ = "Could not use the default template: " + templateProblem_ +
                     ". Opened a new project with the built-in layout.";
        templateIdentity_.reset();
        phase_ = Phase::ready;
    } catch (const std::exception &error) {
        fail(error.what());
    }
}
namespace {
void appendWarning(std::string &message, const std::string &addition) {
    if (addition.empty()) return;
    if (!message.empty()) message += ' ';
    message += addition;
}
} // namespace

History::SnapshotResult ProjectDocument::takeSnapshot(const std::string &name,
                                                      std::int64_t nowUtc, int utcOffsetMinutes) {
    if (store_->readOnly()) {
        History::SnapshotResult refused;
        refused.error = "Project is read-only";
        return refused;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        History::SnapshotResult refused;
        refused.error = "Wait for the project save before taking a snapshot.";
        return refused;
    }
    if (trackRender_) {
        History::SnapshotResult refused;
        refused.error = "Wait for the track render before taking a snapshot.";
        return refused;
    }
    std::vector<engine::ParamOps::PluginEditorState> editors;
    if (refuseDuringExport() || !capturePluginStateImpl({}, true, &editors)) {
        History::SnapshotResult refused;
        refused.error = error_;
        return refused;
    }
    try {
        const auto image = plugin_editor_save::prepare(*store_, editors);
        const bool viewWasCurrent = view_.storeCurrent(*store_);
        History history(*store_);
        // Auto Select alone is not a song edit. Save the switches alongside
        // a changed song, without adding a journal entry of their own.
        const auto head = history.head();
        const auto *switches = head != rackSettingsHead_ ? &views_.rackAutoSelect() : nullptr;
        auto result = history.takeSnapshot(name, nowUtc, utcOffsetMinutes, false, {}, &image, switches);
        if (result.ok) rackSettingsHead_ = head;
        if (result.ok && viewWasCurrent) view_.acknowledgeAdvisoryWrite(*store_);
        return result;
    } catch (const std::exception& exception) {
        History::SnapshotResult refused;
        refused.error = exception.what();
        return refused;
    }
}
std::string ProjectDocument::snapshotName(std::int64_t nowUtc, int utcOffsetMinutes) const {
    return History::defaultSnapshotName(name_, nowUtc, utcOffsetMinutes);
}
bool ProjectDocument::saveOpenPluginEditorStates(std::span<const engine::ParamOps::PluginEditorState> editors) {
    if (editors.empty()) return true;
    try {
        const auto image = plugin_editor_save::prepare(*store_, editors);
        const bool viewWasCurrent = view_.storeCurrent(*store_);
        SQLite::Transaction transaction(store_->db());
        plugin_editor_save::write(store_->db(), image);
        transaction.commit();
        if (viewWasCurrent) view_.acknowledgeAdvisoryWrite(*store_);
        return true;
    } catch (const std::exception& exception) {
        error_ = exception.what();
        return false;
    }
}
bool ProjectDocument::recoverOpenPluginEditorStates() {
    try {
        plugin_editor_save::recover(*store_);
        return true;
    } catch (const std::exception& exception) {
        error_ = std::string("Could not recover saved plug-in state: ") + exception.what();
        return false;
    }
}
void ProjectDocument::clearOpenPluginEditorSave(std::int64_t device) {
    const bool viewWasCurrent = view_.storeCurrent(*store_);
    plugin_editor_save::discard(*store_, device);
    if (viewWasCurrent) view_.acknowledgeAdvisoryWrite(*store_);
}
StoreFileResult ProjectDocument::prepareFileSaveWithOpenEditors(const std::filesystem::path& path, StoreSaveKind kind,
    StoreFileSave& file, StoreFileCollision collision, const media::FileIdentity* expectedTarget, StoreCopyPolicy policy,
    const StoreFileSave* previousAttempt) {
    try {
        std::vector<engine::ParamOps::PluginEditorState> editors;
        if (!capturePluginStateImpl({}, true, &editors)) return {false, error_, {}};
        std::shared_ptr<const plugin_editor_save::Image> image;
        if (!editors.empty()) image = std::make_shared<const plugin_editor_save::Image>(
            plugin_editor_save::prepare(*store_, editors));
        const auto &switches = views_.rackAutoSelect();
        return store_->prepareFileSave(path, kind, file, collision, expectedTarget, policy, std::move(image),
                                       previousAttempt, switches.empty() ? nullptr :
                                           std::make_shared<const RackAutoSelect>(switches));
    } catch (const std::exception& exception) {
        return {false, exception.what(), {}};
    }
}
bool ProjectDocument::saveAs(const std::filesystem::path &path, bool firstSave, StoreFileCollision collision,
                             const media::FileIdentity *expectedTarget) {
    if (refuseDuringExport()) return false;
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before running Save As.";
        return false;
    }
    warning_.clear();
    // The unconfirmed path checks before stopping a recording. The store also checks when publishing.
    std::error_code ignored;
    if (collision == StoreFileCollision::Fail &&
        (std::filesystem::exists(path, ignored) ||
         std::filesystem::is_symlink(std::filesystem::symlink_status(path, ignored)))) {
        error_ = "Save As: " + media::pathUtf8(path.filename()) +
                 " already exists. Confirm replacement or choose another name.";
        return false;
    }
    // A take recording or landing goes into the file it was recorded in, before the file switches
    // (PD06-SAVEAS-GUARD): Record stops, the take lands as its one undo step, then Save As goes on.
    const bool wasRecording = recording_;
    if (!landTakeHere()) {
        error_ = "The take is still being saved; try Save As again in a moment.";
        return false;
    }
    // No History, OpJournal or Statement of ours is alive here: every one is made per call, and
    // the members hold the Store itself, which keeps its identity across the switch.
    if (trackRender_) {
        stopTrackRender();
        trackRenderStatus_ = "Track render cancelled for Save As.";
    }
    StoreFileSave file;
    const auto oldPath = store_->path();
    const auto kind = firstSave ? StoreSaveKind::firstSave : StoreSaveKind::saveAs;
    auto result = prepareFileSaveWithOpenEditors(path, kind, file, collision, expectedTarget);
    if (result.ok) result = file.write();
    if (result.ok) result = store_->adoptFileSave(file);
    if (!result.ok) {
        error_ = "Save As failed: " + result.error;
        return false;
    }
    const bool readersSwitched = followSaveAs(result, wasRecording && landed_ && landed_->ok);
    waveformSource_->waitForReader(oldPath);
    appendWarning(warning_, file.closeReplacedProject());
    appendWarning(warning_, pluginStateWarning_);
    if (readersSwitched && firstSave)
        store_->finishUntitledSave();
    return true;
}
bool ProjectDocument::followSaveAs(const StoreFileResult &result, bool keptTake) {
    warning_ = result.warning;
    // Said only of a take that landed; one that was not kept says so itself (`takeLanded`).
    if (keptTake)
        warning_ = std::string("Recording stopped, its take kept, before Save As.") + (warning_.empty() ? "" : " ") + warning_;
    {
        std::lock_guard lock(waveformSource_->mutex);
        waveformSource_->idleReader.reset();
        waveformSource_->path = store_->path();
    }
    const auto stem = store_->path().stem().u8string();
    name_.assign(reinterpret_cast<const char *>(stem.data()), stem.size());
    // The same rows, read again from the new file: the generation moves, the session follows
    // through synchronise(), and every window follows at its next frame. The store has switched
    // by now, so false would lie ("nothing moved"): a session that fails to re-read is a warning
    // on a save that stands, and the next synchronise() tries again.
    // With the session's overridden lanes, so the marks stand and one refresh does (DF-W30 b).
    std::string refreshError;
    try {
        rackSettingsHead_ = rackFollowHead_ = rackOpenHead_ = History(*store_).head();
        watchProjectWrites();
        view_.refresh(*store_, session_.overriddenLanes());
        if (!synchronise()) refreshError = error_;
    } catch (const std::exception &error) {
        refreshError = error.what();
    }
    if (!refreshError.empty()) {
        if (!warning_.empty())
            warning_ += ' ';
        warning_ += "Saved, but the session did not re-read the file: " + refreshError;
    }
    appendSharedStorageWarning(*store_, warning_);
    error_.clear();
    return refreshError.empty();
}
namespace {
// The store never replaces a file; the Status Bar says so in the window's words, with the name.
bool refuseExisting(const std::filesystem::path &path, const char *what, std::string &error) {
    std::error_code ignored;
    if (std::filesystem::exists(path, ignored) ||
        std::filesystem::is_symlink(std::filesystem::symlink_status(path, ignored))) {
        error = std::string(what) + ": " + media::pathUtf8(path.filename()) +
                " already exists; ADI never replaces a file. Choose another name.";
        return true;
    }
    return false;
}
} // namespace
bool ProjectDocument::saveCopy(const std::filesystem::path &path, bool keepUndoHistory) {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = "Finish the current recording before saving a copy.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before saving a copy.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before saving a copy.";
        return false;
    }
    warning_.clear();
    if (refuseExisting(path, "Save a Copy", error_))
        return false;
    StoreFileSave file;
    auto result = prepareFileSaveWithOpenEditors(path, StoreSaveKind::copy, file, StoreFileCollision::Fail, nullptr,
        keepUndoHistory ? StoreCopyPolicy::shareWithUndo : StoreCopyPolicy::share);
    if (result.ok) result = file.write();
    if (!result.ok) {
        error_ = "Save a Copy failed: " + result.error;
        return false;
    }
    warning_ = result.warning;
    appendWarning(warning_, pluginStateWarning_);
    error_.clear();
    return true;
}

bool ProjectDocument::startSave(const std::filesystem::path &path, SaveKind kind, StoreFileCollision collision,
                                const media::FileIdentity *expectedTarget, bool keepUndoHistory) {
    if (refuseDuringExport()) return false;
    if (saveJob_) return false;
    warning_.clear();
    const bool switching = !savesCopy(kind);
    if (collision == StoreFileCollision::Fail && refuseExisting(path, switching ? "Save As" : "Save a Copy", error_))
        return false;
    error_.clear();
    saveJob_ = std::make_unique<SaveJob>(path, kind, switching && recording_, collision, expectedTarget, keepUndoHistory);
    if (saveJob_->wasRecording) stopRecording();
    advanceSave();
    return true;
}

std::optional<ProjectDocument::SaveProgress> ProjectDocument::saveProgress() const {
    return saveJob_ ? std::optional{saveJob_->status()} : std::nullopt;
}

void ProjectDocument::cancelSave() {
    if (saveJob_ && !saveJob_->terminal()) saveJob_->stop.request_stop();
}

void ProjectDocument::clearSave() {
    if (saveJob_ && saveJob_->terminal()) saveJob_.reset();
}

void ProjectDocument::advanceSave() {
    if (!saveJob_ || saveJob_->terminal()) return;
    using Phase = SaveProgress::Phase;
    using namespace std::chrono_literals;
    auto &job = *saveJob_;
    const bool switching = !savesCopy(job.kind);
    const auto fail = [&](std::string why, std::string warning = {}) {
        error_ = std::string(switching ? "Save As failed: " : "Save a Copy failed: ") + why;
        warning_ = std::move(warning);
        job.phase = Phase::failed;
    };
    const auto finish = [&] {
        appendWarning(warning_, job.stateWarning);
        error_.clear();
        job.phase = Phase::succeeded;
    };
    const auto finishRetirement = [&](SaveJob::RetirementResult retired) {
        if (job.kind == SaveKind::firstSave && job.readersSwitched && retired.remainingCleanup)
            scheduleUntitledCleanup(std::move(retired.remainingCleanup), true);
        warning_ = std::move(job.adoptionWarning);
        if (!retired.warning.empty()) {
            if (!warning_.empty()) warning_ += ' ';
            warning_ += retired.warning;
        }
        finish();
    };
    const auto previousCopyStillSaved = [&] {
        if (job.repeats == 0 || !job.expectedTarget)
            return false;
        std::error_code ignored;
        const auto revision = media::readFileRevision(job.path, ignored);
        return revision && revision->identity == *job.expectedTarget;
    };
    const auto failCopy = [&](std::string why, std::string warning = {}) {
        if (previousCopyStillSaved())
            appendWarning(warning, "A copy was saved. The original project remains active.");
        fail(std::move(why), std::move(warning));
    };
    // Pins the project as it stands and hands the copy to a worker. Run again when the project was
    // written to while the last copy was made.
    const auto startCopy = [&](const StoreFileSave* previousAttempt = nullptr) {
        const auto kind = job.kind == SaveKind::firstSave ? StoreSaveKind::firstSave
                        : switching ? StoreSaveKind::saveAs : StoreSaveKind::copy;
        const auto prepared = prepareFileSaveWithOpenEditors(job.path, kind, job.file, job.collision,
            job.expectedTarget ? &*job.expectedTarget : nullptr,
            job.kind == SaveKind::projectTemplate ? StoreCopyPolicy::projectTemplate :
            job.keepUndoHistory ? StoreCopyPolicy::shareWithUndo : StoreCopyPolicy::share, previousAttempt);
        if (!prepared.ok) {
            failCopy(prepared.error, prepared.warning);
            return;
        }
        job.stateWarning = pluginStateWarning_;
        job.copy = std::async(std::launch::async, [saving = &job] {
            return saving->file.write(saving->stop.get_token(), [saving](StoreSaveProgress progress) {
                std::lock_guard lock(saving->progressMutex);
                saving->progress = progress;
            });
        });
        job.phase = Phase::copying;
    };
    try {
        // Like synchronous Save As, detach the render from this Store before
        // switching files. The next ticks service its host calls and cancellation.
        if (switching && trackRender_ && !job.stop.stop_requested() &&
            (job.phase == Phase::waitingForRecording || job.phase == Phase::copying)) {
            trackRender_->cancelledForSaveAs = true;
            cancelTrackRender();
            return;
        }
        if (job.phase == Phase::waitingForRecording) {
            if (job.stop.stop_requested()) {
                job.phase = Phase::cancelled;
                return;
            }
            if (switching && (recording_ || landing_)) {
                if (!takePublication_ && std::chrono::steady_clock::now() >= job.recordingDeadline)
                    fail("The take is still being saved. Try Save As again in a moment.");
                return;
            }
            job.keptTake = job.wasRecording && landed_ && landed_->ok;
            startCopy();
            return;
        }
        if (job.phase == Phase::finishing) {
            if (job.retirement.wait_for(0ms) == std::future_status::ready)
                finishRetirement(job.retirement.get());
            return;
        }
        if (job.copy.wait_for(0ms) != std::future_status::ready) return;
        const auto result = job.copy.get();
        if (!result.ok) {
            if (job.file.cancelled()) {
                warning_ = previousCopyStillSaved() ? "A copy was saved. The original project remains active." : "";
                error_.clear();
                job.phase = Phase::cancelled;
            } else {
                failCopy(result.error, result.warning);
            }
            return;
        }
        if (!switching) {
            warning_ = result.warning;
            finish();
            return;
        }
        if (job.stop.stop_requested()) {
            warning_ = "A copy was saved. The original project remains active.";
            error_.clear();
            job.phase = Phase::cancelled;
            return;
        }
        if (recording_ || landing_) {
            fail("A take is recording or still being saved. A copy was saved and the original project remains active.",
                 result.warning);
            return;
        }
        auto oldPath = store_->path();
        const auto adopted = store_->adoptFileSave(job.file);
        if (!adopted.ok) {
            // The project was written to while the worker copied it: a click that moved the selection,
            // Play, an edit. The published copy is whole but older than the project, and switching to it
            // would drop what was done since. Make the copy again over exactly that file, a bounded
            // number of times, so the save carries everything; past the bound it fails as before.
            if (job.repeats < SaveJob::repeatsAllowed) {
                if (const auto stale = job.file.takeStaleCopy()) {
                    ++job.repeats;
                    auto previousAttempt = std::move(job.file);
                    job.collision = StoreFileCollision::ReplaceConfirmed;
                    job.expectedTarget = *stale;
                    {
                        std::lock_guard lock(job.progressMutex);
                        job.progress = {};
                    }
                    startCopy(&previousAttempt);
                    return;
                }
            }
            fail(adopted.error, adopted.warning);
            return;
        }
        job.switched = true;
        job.phase = Phase::finishing;
        job.readersSwitched = followSaveAs(adopted, job.keptTake);
        job.adoptionWarning = std::move(warning_);
        auto pendingCleanup = std::make_shared<std::function<bool()>>(
            job.kind == SaveKind::firstSave && job.readersSwitched ? store_->takeUntitledCleanup()
                                                                   : std::function<bool()>{});
        try {
            job.retirement = std::async(std::launch::async,
                [file = &job.file, source = waveformSource_, oldPath,
                 pendingCleanup]() mutable -> SaveJob::RetirementResult {
                    source->waitForReader(oldPath);
                    auto retireWarning = file->closeReplacedProject();
                    std::function<bool()> remaining;
                    if (pendingCleanup && *pendingCleanup) {
                        try {
                            if (!(*pendingCleanup)())
                                remaining = std::move(*pendingCleanup);
                        } catch (...) {
                            remaining = std::move(*pendingCleanup);
                        }
                    }
                    return {std::move(retireWarning), std::move(remaining)};
                });
        } catch (const std::system_error &) {
            waveformSource_->waitForReader(oldPath);
            finishRetirement({job.file.closeReplacedProject(),
                              pendingCleanup ? std::move(*pendingCleanup) : std::function<bool()>{}});
        }
    } catch (const std::exception &error) {
        if (job.phase == Phase::finishing) {
            finishRetirement({std::string("Saved, but could not close the old project: ") + error.what(), {}});
        } else {
            failCopy(error.what());
        }
    }
}

bool ProjectDocument::collectAllAndSave() {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = "Finish the current recording before collecting project files.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before collecting project files.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before collecting project files.";
        return false;
    }
    warning_.clear();
    if (!capturePluginState())
        return false;
    const auto result = store_->collectAllAndSave();
    warning_ = result.warning;
    if (!result.ok) {
        error_ = "Collect All and Save failed: " + result.error;
        if (!warning_.empty())error_ += "; " + warning_;
        return false;
    }
    // The media rows point at the copies now: the view and the session read them again.
    // With the session's overridden lanes, so the marks stand and one refresh does (DF-W30 b).
    view_.refresh(*store_, session_.overriddenLanes());
    if (!synchronise()) {
        if (!warning_.empty())
            warning_ += ' ';
        warning_ += "Collected, but the session did not re-read the project: " + error_;
    }
    appendWarning(warning_, pluginStateWarning_);
    error_.clear();
    return true;
}
bool ProjectDocument::prepareCollectAndExport(const std::filesystem::path &zip, ExportJob &out, bool keepUndoHistory) {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = "Finish the current recording before exporting the project archive.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before exporting the project archive.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before exporting the project archive.";
        return false;
    }
    if (refuseExisting(zip, "Collect and Export", error_))
        return false;
    if (!capturePluginState())
        return false;
    out.project = media::projectFolder(*store_) / store_->path().filename();
    out.zip = zip;
    out.stateWarning = pluginStateWarning_;
    out.keepUndoHistory = keepUndoHistory;
    error_.clear();
    return true;
}
StoreFileResult ProjectDocument::runCollectAndExport(const ExportJob &job, const media::ArchiveControl &control) {
    try {
        auto result = media::collectExport(job.project, job.zip, control, job.keepUndoHistory);
        appendWarning(result.warning, job.stateWarning);
        return {result.ok, result.error, result.warning};
    } catch (const std::exception &e) {
        return {false, e.what(), {}};
    }
}
void ProjectDocument::refreshSessionSources() {
    refreshBanks();
    refreshLimiterReductionSources();
    realisedGeneration_ = view_.generation();
    // A retained retiree can share its row ID with a newer instance.
    // Detach by ID only while the retiree still owns the session's binding.
    for (std::size_t i = 0; i < session_.entryCount(); ++i) {
        const auto &entry = session_.entryAt(i);
        if (entry.retired && session_.entryFor(entry.deviceId) == &entry)
            parameterOps_.detach(entry.deviceId);
    }
    parameterOps_.attachSession(session_);
    analysis_->refreshSources();
}
bool ProjectDocument::synchronise() {
    if (realisedGeneration_ != view_.generation()) {
        const auto &edit = view_.localEdit();
        const auto local = edit && edit->fromGeneration == realisedGeneration_ ? session_.refreshLocalEdit(*store_, view_) : std::nullopt;
        const auto keyed = local ? local : session_.refreshDeviceKeys(*store_, view_.committedImage());
        const bool refreshed = keyed ? *keyed : session_.refresh(*store_);
        if (!refreshed) {
            refreshLimiterReductionSources();
            error_ = session_.error();
            return false;
        }
        refreshSessionSources();
        error_.clear();
    }
    // The session re-read the rows after the submitter's refresh, so an override it found there,
    // or one a gesture set since the last frame, reaches the snapshot now.
    followOverrides();
    syncMonitorInputs(); // a track added or removed is fed or let go (N65)
    followRackAutoSelect();
    updateDailyHistory();
    return true;
}
bool ProjectDocument::adoptWindowHistory(const ProjectDocument &outgoing) {
    if (!windowHistory_ || !outgoing.windowHistory_ || !reopeningSameFile(outgoing))
        return true;
    // The window continues on a new connection. Only its own observed commits
    // belong to it. A third writer still establishes a boundary, as in pollProjectWrites.
    try {
        const auto version = store_->db().execAndGet("PRAGMA main.data_version").getInt64();
        view_.refresh(*store_, session_.overriddenLanes());
        windowHistory_->known = outgoing.windowHistory_->known;
        windowHistory_->boundary = outgoing.windowHistory_->boundary;
        windowHistory_->observeHead(History(*store_).head());
        windowHistory_->version = version;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
    return synchronise();
}
bool ProjectDocument::isAlreadyOpen(const std::filesystem::path &current, bool readOnly, bool pluginsHeldOff,
                                    const std::filesystem::path &target, bool create) {
    if (create || readOnly || pluginsHeldOff || current.empty() || target.empty())
        return false;
    std::error_code sameError;
    return std::filesystem::equivalent(target, current, sameError) && !sameError;
}
// SC-305. Auto Select alone is not a song edit. Once the song changes, the
// switches go into it too, so a changed song keeps them without Take Snapshot.
// Rows that ops bring in, from a copied or restored rack, are read here.
// Closing writes them whenever the song changed since it was opened or saved as,
// so a switch changed after the last song edit is kept too.
void ProjectDocument::followRackAutoSelect(bool closing) {
    if (store_->readOnly() || exporting() || (!closing && rackSettingsGeneration_ == view_.generation()))
        return;
    auto *database = store_->db().getHandle();
    if (!sqlite3_get_autocommit(database))
        return;
    if (!closing)
        rackSettingsGeneration_ = view_.generation();
    try {
        auto &switches = views_.rackAutoSelect();
        switches.merge(store_->db());
        const auto head = History(*store_).head();
        if (head == (closing ? rackOpenHead_ : rackFollowHead_))
            return;
        const bool viewWasCurrent = view_.storeCurrent(*store_);
        const auto before = sqlite3_total_changes64(database);
        SQLite::Transaction transaction(store_->db());
        switches.write(store_->db());
        transaction.commit();
        rackFollowHead_ = head;
        const auto written = sqlite3_total_changes64(database) - before;
        if (viewWasCurrent && written > 0)
            view_.acknowledgeAdvisoryWrite(*store_, written);
    } catch (const std::exception &) {
        // Take Snapshot writes them again and reports a failure.
    }
}
void ProjectDocument::updateDailyHistory(bool closing) {
    if (exporting() || !dailyHistoryClock_ || store_->readOnly())
        return;
    const auto source = appliedSource(*store_);
    const auto sequence = source.sequence();
    if (!closing && source.sameConnection(dailyHistorySource_) && sequence == dailyHistorySequence_)
        return;
    auto* database = store_->db().getHandle();
    if (!sqlite3_get_autocommit(database))
        return;
    const auto [nowUtc, utcOffsetMinutes] = dailyHistoryClock_();
    const bool viewWasCurrent = view_.storeCurrent(*store_);
    const auto before = sqlite3_total_changes64(database);
    dailyHistory_.poll(nowUtc, utcOffsetMinutes);
    dailyHistorySource_ = source;
    dailyHistorySequence_ = sequence;
    const auto written = sqlite3_total_changes64(database) - before;
    if (viewWasCurrent && written > 0)
        view_.acknowledgeAdvisoryWrite(*store_, written);
}
void ProjectDocument::setExternalAudioInputs(std::vector<ExternalAudioInput> inputs) {
    externalAudioInputs_ = std::move(inputs);
    syncMonitorInputs();
}
std::span<const ExternalAudioInput> ProjectDocument::externalAudioInputs() const noexcept {
    if (externalAudioInputs_)
        return *externalAudioInputs_;
    return {};
}
std::size_t ProjectDocument::wakeMissingPlugins() {
    if (!store_ || exporting())
        return 0;
    const std::size_t woke = session_.retryPlaceholders(*store_);
    if (woke == 0)
        return 0;
    refreshLimiterReductionSources();
    parameterOps_.attachSession(session_); // the woken plug-in's own edits become undo steps
    analysis_->refreshSources();
    return woke;
}
void ProjectDocument::setInputChannels(std::int32_t inputs) {
    inputChannels_ = std::max(0, inputs);
    syncMonitorInputs();
}
std::span<const std::uint32_t> ProjectDocument::channelsForInput(const std::optional<std::string> &ref,
                                                                std::int32_t legacyCount) const noexcept {
    if (externalAudioInputs_) {
        if (const auto *input = resolveExternalAudioInput(*externalAudioInputs_, ref))
            return input->channels;
        return {};
    }
    if (ref || legacyCount <= 0)
        return {};
    static constexpr std::array<std::uint32_t, 2> contiguous{0, 1};
    return std::span{contiguous}.first(legacyCount >= 2 ? 2u : 1u);
}
void ProjectDocument::syncMonitorInputs() {
    std::vector<std::pair<std::int64_t, std::vector<std::uint32_t>>> wanted;
    for (const auto &t : session_.model().tracks) {
        if (t.kind != "audio" || t.audioInput)
            continue;
        const auto channels = channelsForInput(t.inputRef, inputChannels_);
        if (!channels.empty())
            wanted.emplace_back(t.id, std::vector<std::uint32_t>(channels.begin(), channels.end()));
    }
    if (wanted == monitorInputs_)
        return;
    std::vector<engine::RecordingTarget> targets;
    for (const auto &[track, channels] : wanted)
        targets.push_back({track, channels});
    // A refusal keeps the inputs the session had; the next change tries again.
    if (session_.setAudioMonitorInputs(targets))
        monitorInputs_ = std::move(wanted);
}
void ProjectDocument::followOverrides() {
    const auto snapshot = view_.current();
    if (!snapshot)
        return;
    // A held preview publishes its own temporarily suspended lanes. Only the
    // committed view follows the Session's durable override set.
    if (!mixerDrags_.empty() && snapshot != view_.committed())
        return;
    const auto &lanes = session_.overriddenLanes();
    bool agree = snapshot->automationOverridden == !lanes.empty();
    for (const auto &lane : snapshot->automationLanes)
        agree = agree && lane->overridden == lanes.contains(lane->id);
    if (agree)
        return;
    // The same rows under a new generation: when the session had realised the view, it has
    // nothing to re-read, and every window takes the new snapshot at its next frame. A view the
    // session has not caught up with (a commit that skipped `synchronise()`) stays unrealised, so
    // the next `synchronise()` re-reads it.
    const bool realised = realisedGeneration_ == view_.generation();
    view_.refresh(*store_, lanes);
    if (realised)
        realisedGeneration_ = view_.generation();
}
bool ProjectDocument::reenableAutomation() {
    if (refuseDuringExport()) return false;
    const bool ok = session_.reenableAutomation();
    const std::string refusal = ok ? std::string{} : session_.error();
    // The session reads nothing overridden now, whether or not its rebuild went through: the
    // snapshot unlights the switch and the strip's marks go back from overridden to automated in
    // the same call, so the window never shows a set the session no longer holds.
    followOverrides();
    feed_.publish(session_, realisedGeneration_);
    error_ = refusal;
    return ok;
}
bool ProjectDocument::setDelayCompensation(bool on) {
    if (refuseDuringExport()) return false;
    if (session_.setDelayCompensation(on)) {
        error_.clear();
        return true;
    }
    error_ = session_.error().empty() ? std::string("The session could not change Delay Compensation.") : session_.error();
    return false;
}
bool ProjectDocument::overrideAutomationLane(std::int64_t laneId) {
    if (refuseDuringExport()) return false;
    const bool ok = session_.overrideAutomationLane(laneId);
    followOverrides();
    feed_.publish(session_, realisedGeneration_);
    error_ = ok ? std::string{} : (session_.error().empty() ? "That automation lane is unavailable." : session_.error());
    return ok;
}
bool ProjectDocument::reenableAutomation(std::int64_t laneId) {
    if (refuseDuringExport()) return false;
    const bool ok = session_.reenableAutomation(laneId);
    const std::string refusal =
        ok ? std::string{} : (session_.error().empty() ? std::string("That automation is not overridden.") : session_.error());
    followOverrides();
    feed_.publish(session_, realisedGeneration_);
    error_ = refusal;
    return ok;
}
void ProjectDocument::setAutomationArmed(bool armed) {
    if (refuseDuringExport()) return;
    if (!armed) closeAutomationWrites();
    session_.setAutomationWriteState(armed, recording_);
}
std::int64_t ProjectDocument::captureNowMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
bool ProjectDocument::commitCaptured(std::vector<OpRequest> &requests) {
    if (requests.empty())
        return true;
    if (!parameterOps_.writeBlobs(*store_, error_))
        return false;
    const auto result = ops_.submit(requests);
    if (!result.ok) {
        error_ = result.error;
        return false;
    }
    return synchronise();
}
bool ProjectDocument::drainParameterEdits(int gestureLimit, std::int64_t quietDelayMs) {
    std::vector<OpRequest> requests;
    for (int round = 0; round < gestureLimit; ++round) {
        requests.clear();
        if (parameterOps_.drain(captureNowMs() + quietDelayMs, requests) == 0)
            return true;
        if (!commitCaptured(requests))
            return false;
    }
    return true;
}
bool ProjectDocument::settleParameters() {
    if (refuseDuringExport()) return false;
    // ParamOps closes an unbracketed value after 150 ms with no input.
    constexpr std::int64_t kQuietMs = 150;
    return drainParameterEdits(256, kQuietMs);
}
bool ProjectDocument::landHeldEdits() {
    if (endWindowTurns) endWindowTurns();
    // As before every state capture: a touch that is being recorded closes as an envelope edit, not as a turn.
    if (recording_ && session_.automationArmed() && !drainParameterEdits(256)) return false;
    if (!closeAutomationWrites()) return false;
    for (const auto &held : parameterOps_.pendingGestures()) {
        // A pair ends with its surface. A device that is gone has nothing left to land.
        if (held.parameterId.empty() || !held.pairedParameterId.empty() || !session_.instanceFor(held.deviceId))
            continue;
        if (!parameterGesture(held.deviceId, held.parameterId, engine::ParamEventKind::End, 0.)) return false;
    }
    return settleParameters();
}
void ProjectDocument::pollParameterEdits() {
    if (exporting()) return;
    // Configure can follow several completed native gestures from one window update.
    drainParameterEdits(256);
    feed_.publish(session_, realisedGeneration_);
}
bool ProjectDocument::capturePluginState(std::optional<std::int64_t> deviceId) {
    if (refuseDuringExport()) return false;
    // One device is captured when it is about to go. A rack has no state of its own: what Undo brings back with it is
    // that of the plug-ins in it.
    if (deviceId && !requirePluginStateOn("SELECT id FROM device_chains WHERE parent_device_id=?", {&*deviceId, 1}))
        return false;
    return capturePluginStateImpl(deviceId, !deviceId);
}
bool ProjectDocument::keepUnnamedInPlace() {
    if (refuseDuringExport()) return false;
    if (store_->readOnly()) {
        error_ = "Project is read-only.";
        return false;
    }
    if (store_->projectFileMoved()) {
        error_ = kProjectMoved;
        return false;
    }
    if (!capturePluginState())
        return false;
    try {
        const bool viewWasCurrent = view_.storeCurrent(*store_);
        auto *database = store_->db().getHandle();
        const auto before = sqlite3_total_changes64(database);
        SQLite::Transaction transaction(store_->db());
        store_->db().exec(
            "INSERT INTO adi_meta(key,value) VALUES('untitled.saved_in_place','1') "
            "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
        transaction.commit();
        const auto written = sqlite3_total_changes64(database) - before;
        if (viewWasCurrent && written > 0)
            view_.acknowledgeAdvisoryWrite(*store_, written);
    } catch (const std::exception &failure) {
        error_ = std::string("Could not save the project in place: ") + failure.what();
        return false;
    }
    recoveringUntitled_.reset();
    createdNew_ = false;
    store_->clearCreatedFileOwnership();
    return true;
}
bool ProjectDocument::beginPluginEditorState(std::int64_t deviceId) {
    if (refuseDuringExport()) return false;
    return capturePluginStateImpl(deviceId, false, nullptr, engine::ParamOps::EditorCapture::Open);
}
bool ProjectDocument::endPluginEditorState(std::int64_t deviceId) {
    if (refuseDuringExport()) return false;
    return capturePluginStateImpl(deviceId, false, nullptr, engine::ParamOps::EditorCapture::Close);
}
void ProjectDocument::abandonPluginEditorState(std::int64_t deviceId) noexcept {
    parameterOps_.abandonPluginEditor(deviceId);
}
bool ProjectDocument::hasPluginEditorState(std::optional<std::int64_t> deviceId) const noexcept {
    return parameterOps_.hasPluginEditorState(deviceId);
}
bool ProjectDocument::settlePluginEditors() {
    const auto open = parameterOps_.openPluginEditors();
    if (open.empty()) return true;
    if (open.size() == 1) return capturePluginStateImpl(open.front(), false);
    return capturePluginStateImpl({}, false, nullptr, engine::ParamOps::EditorCapture::Settle, open);
}
bool ProjectDocument::requirePluginState() {
    if (refuseDuringExport()) return false;
    return settlePluginEditors() && capturePluginStateImpl({}, false);
}
bool ProjectDocument::requireTrackPluginState(std::span<const std::int64_t> tracks, bool includeDescendants) {
    // Asked before what is held lands, so that a refused command changes nothing (SC-684).
    if (refuseDuringExport()) return false;
    try {
        if (playbackHoldsFreeze() &&
            std::ranges::any_of(tracks, [&](std::int64_t track) { return holdsFrozenTrack(store_->db(), track); })) {
            error_ = kStopPlaybackFirst;
            return false;
        }
    } catch (const std::exception &error) {
        error_ = error.what();
        return false;
    }
    if (!includeDescendants)
        return requirePluginStateOn("SELECT id FROM device_chains WHERE track_id=?", tracks);
    // Both group descendants and rack chains disappear with their owner.
    return requirePluginStateOn("SELECT id FROM device_chains WHERE track_id IN ("
        "WITH RECURSIVE removed(id) AS (SELECT id FROM tracks WHERE id=? "
        "UNION SELECT t.id FROM tracks t JOIN removed r ON t.parent_id=r.id) SELECT id FROM removed)", tracks);
}
bool ProjectDocument::requirePluginStateOn(const char *chains, std::span<const std::int64_t> owners) {
    // What is still held on a device lands before its state is read.
    if (refuseDuringExport() || !landHeldEdits() || !synchronise()) return false;
    try {
        SQLite::Statement read(store_->db(), "WITH RECURSIVE chains(id) AS (" + std::string(chains) +
            " UNION SELECT c.id FROM device_chains c JOIN devices d ON d.id=c.parent_device_id "
            "JOIN chains p ON p.id=d.chain_id) SELECT d.id FROM devices d JOIN chains c ON d.chain_id=c.id");
        std::set<std::int64_t> selected;
        for (const auto owner : owners) {
            read.reset();
            read.bind(1, owner);
            while (read.executeStep()) {
                const auto id = read.getColumn(0).getInt64();
                const auto *entry = session_.entryFor(id);
                if (entry && !entry->placeholder && !entry->parked && !entry->retired &&
                    entry->resolvedFormat != "internal") // as for one device, in capturePluginStateImpl
                    selected.insert(id);
            }
        }
        if (selected.empty()) return true;
        const std::vector<std::int64_t> ids(selected.begin(), selected.end());
        return capturePluginStateImpl({}, false, nullptr, engine::ParamOps::EditorCapture::Settle, ids);
    } catch (const std::exception &error) {
        error_ = error.what();
        return false;
    }
}
bool ProjectDocument::refuseDuringExport() {
    if (!exporting()) return false;
    error_ = kExportEditRefusal;
    return true;
}
bool ProjectDocument::playbackHoldsFreeze() const noexcept {
    return !deviceStopped_.load(std::memory_order_acquire) && (mailbox_.playing() || mailbox_.desiredPlaying());
}
bool ProjectDocument::freezeStepAllowed(bool redo, std::string &reason) const {
    if (!playbackHoldsFreeze()) return true;
    try {
        const auto step = redo ? ops_.nextRedo() : ops_.nextUndo();
        if (!step || !stepChangesFreeze(store_->db(), step->txnId)) return true;
        reason = kStopPlaybackFirst;
    } catch (const std::exception &error) {
        reason = error.what();
    }
    return false;
}
bool ProjectDocument::freezeHistoryJumpAllowed(std::optional<std::int64_t> targetSeq,
                                               std::optional<std::int64_t> snapshotId, std::string &reason) const {
    if (!playbackHoldsFreeze()) return true;
    try {
        auto &db = store_->db();
        if (snapshotId) {
            SQLite::Statement look(db, "SELECT op_seq FROM history_snapshots WHERE id = ?");
            look.bind(1, *snapshotId);
            if (!look.executeStep()) return true; // let History::revertToSnapshot report "no such snapshot"
            if (plugin_editor_save::hasSnapshot(db, *snapshotId)) {
                reason = kStopPlaybackFirst;
                return false;
            }
            targetSeq = look.getColumn(0).isNull() ? std::nullopt : std::optional<std::int64_t>{look.getColumn(0).getInt64()};
        }
        if (!targetSeq) {
            SQLite::Statement origin(db, "SELECT seq FROM ops WHERE op_type='history.root' ORDER BY seq ASC LIMIT 1");
            if (origin.executeStep())
                targetSeq = origin.getColumn(0).getInt64();
        }
        const auto here = History(*store_).head();
        if (here == targetSeq) return true;
        struct Ancestor {
            std::int64_t seq;
            std::int64_t txnId;
            bool storedReload;
        };
        const auto collectChain = [&](std::optional<std::int64_t> start) {
            std::vector<Ancestor> chain;
            std::set<std::int64_t> seen;
            SQLite::Statement q(db, "SELECT parent_seq, txn_id, op_type FROM ops WHERE seq=?");
            auto cur = start;
            while (cur && seen.insert(*cur).second) {
                q.reset();
                q.bind(1, *cur);
                if (!q.executeStep()) break;
                const auto parent = q.getColumn(0).isNull() ? std::nullopt : std::optional<std::int64_t>{q.getColumn(0).getInt64()};
                const auto txnId = q.getColumn(1).getInt64();
                const auto opType = q.getColumn(2).getString();
                const bool stored = opType == "history.root" || opType == history_detail::kRestoreRedoOp;
                chain.push_back({*cur, txnId, stored});
                cur = parent;
            }
            return chain;
        };
        const auto hereChain = collectChain(here);
        const auto targetChain = collectChain(targetSeq);
        std::set<std::int64_t> hereSeqs, targetSeqs;
        for (const auto &a : hereChain) hereSeqs.insert(a.seq);
        for (const auto &a : targetChain) targetSeqs.insert(a.seq);
        std::set<std::int64_t> crossedTxns;
        for (const auto &a : hereChain) {
            if (!targetSeqs.contains(a.seq)) {
                if (a.storedReload) { reason = kStopPlaybackFirst; return false; }
                crossedTxns.insert(a.txnId);
            }
        }
        for (const auto &a : targetChain) {
            if (!hereSeqs.contains(a.seq)) {
                if (a.storedReload) { reason = kStopPlaybackFirst; return false; }
                crossedTxns.insert(a.txnId);
            }
        }
        for (const auto txnId : crossedTxns) {
            if (stepChangesFreeze(db, txnId)) {
                reason = kStopPlaybackFirst;
                return false;
            }
        }
        return true;
    } catch (const std::exception &error) {
        reason = error.what();
        return false;
    }
}
bool ProjectDocument::beginExport() {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = "Finish the current recording before exporting.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before exporting.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before exporting.";
        return false;
    }
    if (!endMixerDrags() || !closeAutomationWrites())
        return false;
    auto lease = render::tryStartHeavyJob("Audio export", render::HeavyJobPlayback::foregroundExport,
                                          &playbackActivity_);
    if (!lease) {
        if (const auto running = render::currentHeavyJob())
            error_ = "Wait for " + running->label + " before exporting.";
        else
            error_ = "Stop playback or recording in the other project before exporting.";
        return false;
    }
    if (!store_->beginFileExport()) {
        error_ = "Wait for the project save or backup before exporting.";
        return false;
    }
    // A native Play may already own the driver even if its mailbox state
    // has not reached the owner yet.
    if ((playbackActivity_.active() || mailbox_.desiredPlaying()) &&
        !mailbox_.post(TransportMailbox::Command::Stop)) {
        store_->endFileExport();
        error_ = "The transport command queue is full. Try exporting again.";
        return false;
    }
    mailbox_.holdForExport(true);
    exportLease_ = std::move(lease);
    error_.clear();
    return true;
}
bool ProjectDocument::exportTransportStopped() const noexcept {
    return deviceStopped_.load(std::memory_order_acquire) || (mailbox_.settled() && !mailbox_.playing());
}
bool ProjectDocument::exportReady() const noexcept {
    return exporting() && exportLease_ && exportLease_->readyForRender() && exportTransportStopped();
}
bool ProjectDocument::captureExportState() {
    if (!exportReady() || store_->exportCaptureActive_) {
        error_ = "Wait for playback to stop before capturing the export.";
        return false;
    }
    struct Permission {
        bool &active;
        ~Permission() { active = false; }
    } permission{store_->exportCaptureActive_};
    permission.active = true;
    try {
        if (capturePluginStateImpl({}, true))
            return true;
    } catch (const std::exception &failure) {
        error_ = failure.what();
    }
    // A detached or unavailable live device can prevent a fresh capture.
    // The native project still supplies the last stored state for offline load.
    auto warning = std::string("Used stored plug-in state for the export.");
    appendWarning(warning, error_);
    appendWarning(pluginStateWarning_, warning);
    error_.clear();
    return true;
}
void ProjectDocument::endExport() noexcept {
    mailbox_.holdForExport(false);
    store_->endFileExport();
    exportLease_.reset();
}
std::unique_ptr<device::DeviceInstance> ProjectDocument::clonePluginEditorDevice(std::int64_t deviceId,
                                                                                 std::string &error) {
    const auto &model = session_.model();
    const auto row = std::find_if(model.devices.begin(), model.devices.end(),
                                 [deviceId](const auto &candidate) { return candidate.id == deviceId; });
    if (!renderLoader_ || row == model.devices.end() || !row->pluginRefId) return {};
    const auto ref = std::find_if(model.pluginRefs.begin(), model.pluginRefs.end(),
                                 [reference = *row->pluginRefId](const auto &candidate) { return candidate.id == reference; });
    if (ref == model.pluginRefs.end()) return {};
    // The hosted loader can take time and may yield to the owner. Keep its
    // inputs owned for the whole call even if the Session publishes new rows.
    const auto deviceRow = *row;
    const auto pluginRef = *ref;
    const auto spec = session_.spec();
    const engine::DeviceRequest request{&deviceRow, &pluginRef, spec.sampleRate, spec.maxFrames,
                                        spec.channels, false, true, store_.get()};
    return renderLoader_(request, error);
}
bool ProjectDocument::capturePluginStateImpl(std::optional<std::int64_t> deviceId, bool bestEffort,
                                            std::vector<engine::ParamOps::PluginEditorState> *fileEditors,
                                            engine::ParamOps::EditorCapture editorCapture,
                                            std::span<const std::int64_t> removal) {
    pluginStateWarning_.clear();
    if (store_->readOnly())
        return true;
    if (!pollProjectWrites() || !synchronise())
        return false;
    if (deviceId) {
        const auto *entry = session_.entryFor(*deviceId);
        if (!entry || entry->placeholder || entry->parked || entry->retired)
            return true;
        // A built-in device writes every edit through the journal. Saving its
        // derived stream here would put a second Undo step before Remove
        // (ADR-0313). A document-wide save still captures the full state.
        if (entry->resolvedFormat == "internal")
            return true;
    }
    if (!deviceId && removal.empty()) {
        if (endWindowTurns && !exporting()) endWindowTurns();
        if (!endMixerDrags()) return false;
    }
    // Observe hosted touches already queued for the owner. A recorded touch
    // must close as an envelope edit before ParamOps finishes ordinary knobs.
    if (recording_ && session_.automationArmed() && !drainParameterEdits(256))
        return false;
    if (removal.empty()) {
        if (!closeAutomationWrites(deviceId)) return false;
    } else {
        for (const auto id : removal)
            if (!closeAutomationWrites(id)) return false;
    }
    const auto now = captureNowMs();
    // State capture keeps a global pending FIFO. A targeted request can
    // refuse an unrelated open touch, but must not finish it as a static edit.
    using Gestures = engine::ParamOps::SnapshotGestures;
    const auto finish = (deviceId || !removal.empty()) && (!parameterWrites_.empty() || !nativeWrites_.empty())
                            ? Gestures::Completed : Gestures::FinishOpen;
    using Policy = engine::ParamOps::SnapshotPolicy;
    const auto policy = bestEffort ? Policy::UseStoredOnCaptureFailure : Policy::RequireAll;
    const auto clone = [this](std::int64_t id, std::string &reason) { return clonePluginEditorDevice(id, reason); };
    auto captured = !removal.empty() ? parameterOps_.snapshotForRemoval(removal, now, finish, clone)
                  : deviceId ? parameterOps_.snapshotDeviceState(*deviceId, now, finish, editorCapture, clone)
                             : parameterOps_.snapshotAll(now, finish, policy, clone);
    // Several independently committed devices may precede a refusal. Publish those writes too.
    if (captured.journalOps != 0) {
        view_.refresh(*store_, session_.overriddenLanes());
        if (!synchronise() && captured.ok())
            return false;
    }
    if (!surfaceGestures_.empty()) {
        const auto pending = parameterOps_.pendingGestures();
        std::erase_if(surfaceGestures_, [&](const auto &item) {
            return !item.second.settled && std::none_of(pending.begin(), pending.end(), [&](const auto &edit) {
                return edit.owner && item.second.owner && edit.owner->sameOwner(*item.second.owner);
            });
        });
    }
    if (bestEffort && (captured.ok() || !captured.staleDevices.empty()) &&
        !markStalePluginStates(captured.staleDevices, captured.ok()))
        return false;
    if (!captured.ok()) {
        const auto *entry = captured.failedDevice ? session_.entryFor(*captured.failedDevice) : nullptr;
        error_ = "Could not save plug-in state";
        if (entry)
            error_ += " for " + entry->name;
        error_ += captured.status.message.empty() ? "." : ": " + captured.status.message;
        return false;
    }
    if (!removal.empty() && captured.stateOps != 0) {
        try {
            for (const auto id : removal) clearOpenPluginEditorSave(id);
        } catch (const std::exception &exception) {
            error_ = exception.what();
            return false;
        }
    }
    if (deviceId && (editorCapture == engine::ParamOps::EditorCapture::Close || captured.stateOps != 0)) {
        try {
            clearOpenPluginEditorSave(*deviceId);
        } catch (const std::exception &exception) {
            error_ = exception.what();
            return false;
        }
    }
    if (!deviceId) {
        if (fileEditors) *fileEditors = std::move(captured.openEditors);
        else if (!saveOpenPluginEditorStates(captured.openEditors)) return false;
    }
    if (!deviceId || editorCapture == engine::ParamOps::EditorCapture::Settle)
        refreshReportedLatenciesForSave();
    error_.clear();
    return true;
}
bool ProjectDocument::markStalePluginStates(std::span<const std::int64_t> stale, bool complete) {
    try {
        auto &db = store_->db();
        std::string previousText;
        {
            SQLite::Statement read(db, "SELECT value FROM main.session_state WHERE key='devices.stale_state'");
            if (read.executeStep()) previousText = read.getColumn(0).getString();
        }
        const auto previous = json_reader::parseOrDiscard(previousText);
        auto report = Payload::object();
        std::string names;
        for (std::size_t i = 0; i < session_.entryCount(); ++i) {
            const auto &entry = session_.entryAt(i);
            if (entry.retired) continue;
            const auto key = std::to_string(entry.deviceId);
            const bool failed = std::find(stale.begin(), stale.end(), entry.deviceId) != stale.end();
            const Payload identity{{"name", entry.name}, {"format", entry.resolvedFormat}, {"uid", entry.resolvedUid}};
            const auto saved = previous.find(key);
            const bool hadStaleState = saved != previous.end() && saved->contains("format") && saved->contains("uid") &&
                                       saved->at("format") == entry.resolvedFormat && saved->at("uid") == entry.resolvedUid;
            // Parked and missing devices supplied no fresh state. Keep a prior
            // flag for the same device until a subsequent live capture succeeds.
            if (!failed && !(hadStaleState && (!complete || entry.parked || entry.placeholder))) continue;
            report[key] = identity;
            if (!names.empty()) names += ", ";
            names += entry.name.empty() ? "Device " + key : entry.name;
        }
        if (!names.empty())
            pluginStateWarning_ = "Could not capture plug-in state for " + names + ". Using the last saved state (stale).";
        const bool viewWasCurrent = view_.storeCurrent(*store_);
        if (report.empty()) {
            if (previousText.empty()) return true;
            db.exec("DELETE FROM main.session_state WHERE key='devices.stale_state'");
        } else {
            const auto reportText = report.dump();
            if (reportText == previousText) return true;
            SQLite::Statement write(db, "INSERT INTO main.session_state(key,value) VALUES('devices.stale_state',?) "
                                        "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
            write.bind(1, reportText);
            write.exec();
        }
        if (viewWasCurrent) view_.acknowledgeAdvisoryWrite(*store_);
        return true;
    } catch (const std::exception &error) {
        error_ = std::string("Could not mark stored plug-in state stale. ") + error.what();
        return false;
    }
}
void ProjectDocument::scheduleUntitledCleanup(std::function<bool()> cleanup, bool delayFirst) {
    if (!cleanup) return;
    if (!untitledCleanup_)
        untitledCleanup_ = std::make_unique<UntitledCleanupJob>();
    if (untitledCleanup_->worker.valid())
        return;
    untitledCleanup_->pending = std::move(cleanup);
    untitledCleanup_->attempts = 0;
    untitledCleanup_->nextAttempt = delayFirst
        ? std::chrono::steady_clock::now() + UntitledCleanupJob::retryInterval
        : std::chrono::steady_clock::time_point{};
}
void ProjectDocument::pollUntitledCleanup(bool synced) {
    if (synced && (!saveJob_ || saveJob_->terminal()) && (!untitledCleanup_ || !untitledCleanup_->active())) {
        if (auto taken = store_->takeUntitledCleanup())
            scheduleUntitledCleanup(std::move(taken), false);
    }
    if (!untitledCleanup_) return;
    auto &cleanupJob = *untitledCleanup_;
    if (cleanupJob.worker.valid()) {
        if (cleanupJob.worker.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return;
        std::function<bool()> remaining;
        try {
            remaining = cleanupJob.worker.get();
        } catch (...) {}
        if (!remaining) {
            untitledCleanup_.reset();
            return;
        }
        cleanupJob.pending = std::move(remaining);
        if (cleanupJob.attempts < UntitledCleanupJob::maxAttempts)
            cleanupJob.nextAttempt = std::chrono::steady_clock::now() + UntitledCleanupJob::retryInterval;
        return;
    }
    if (!cleanupJob.pending) {
        untitledCleanup_.reset();
        return;
    }
    if (cleanupJob.attempts >= UntitledCleanupJob::maxAttempts)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (now < cleanupJob.nextAttempt) return;
    auto task = std::make_shared<std::function<bool()>>(std::move(cleanupJob.pending));
    ++cleanupJob.attempts;
    try {
        cleanupJob.worker = std::async(std::launch::async, [task]() -> std::function<bool()> {
            try {
                if (*task && (*task)())
                    return {};
            } catch (...) {}
            return std::move(*task);
        });
    } catch (const std::system_error &) {
        cleanupJob.pending = std::move(*task);
        if (cleanupJob.attempts < UntitledCleanupJob::maxAttempts)
            cleanupJob.nextAttempt = now + UntitledCleanupJob::retryInterval;
    }
}
void ProjectDocument::tick(std::int64_t milliseconds) {
    if (exporting()) return;
    pollProjectWrites();
    const bool synced = synchronise();
    session_.tick(milliseconds);
    followOverrides();
    advanceAutomationWrites();
    pollUntitledCleanup(synced);
    if (!limiterReductionSources_.empty() &&
        limiterReductionPublication_ != session_.graph().stats().published)
        refreshLimiterReductionSources();
    // A take, once the driver has moved past it and its worker has finished: a stopped one, or one that
    // ended on its own while recording (a locate, an overflow, a device change), which lands at once and
    // turns Record off. A healthy capture returns nothing. With the device stopped, nothing moves the
    // callback on, so the take is settled as the driver's is.
    pollRecording(deviceStopped_.load(std::memory_order_acquire));
    if (performedTempoActive_ && !mailbox_.playing() && !mailbox_.desiredPlaying()) {
        phaseNudgeDirection_ = 0;
        performedTempoActive_ = false;
        (void)session_.setExternalTempo(*store_, std::nullopt);
    }
    drainParameterEdits(1);
    finishNativeAutomation();
    feed_.publish(session_, realisedGeneration_);
    persistReportedLatencies();
    advanceSave();
    pollTrackRender();
    compactHistoryWhenQuiet(milliseconds);
}
// SC-171: the history's compaction, which an edit over the undo cap leaves undone (the store defers it,
// set where the document is made), runs here once the project has had no write for a moment, never
// inside an edit. It drops only what the edit itself would have dropped, under the same rules.
void ProjectDocument::compactHistoryWhenQuiet(std::int64_t milliseconds) {
    auto *database = store_->db().getHandle();
    const auto changes = sqlite3_total_changes64(database);
    if (changes != compactionChanges_) {
        compactionChanges_ = changes;
        compactionQuietSince_ = milliseconds;
        return;
    }
    if (!store_->historyCompactionDue() || exporting() || store_->readOnly() ||
        milliseconds - compactionQuietSince_ < kHistoryCompactionQuietMs || !sqlite3_get_autocommit(database))
        return;
    const bool viewWasCurrent = view_.storeCurrent(*store_);
    (void)History(*store_).compactUndo(); // best-effort (ADR-0213 d3): a failure leaves the history as it is
    store_->setHistoryCompactionDue(false);
    const auto after = sqlite3_total_changes64(database);
    if (viewWasCurrent && after > changes)
        view_.acknowledgeAdvisoryWrite(*store_, after - changes);
    compactionChanges_ = after;
}
void ProjectDocument::refreshReportedLatenciesForSave() {
    if (realisedGeneration_ != view_.generation()) return;
    feed_.publish(session_, realisedGeneration_);
    persistReportedLatencies();
}
void ProjectDocument::persistReportedLatencies() {
    if (store_->readOnly() || realisedGeneration_ != view_.generation()) return;
    const auto current = feed_.current();
    const auto sequence = session_.realisedAppliedSequence();
    const auto rate = session_.spec().sampleRate;
    if (reportedLatencyFeed_ && sequence == reportedLatencySequence_ && rate == reportedLatencyRate_ &&
        (current == reportedLatencyFeed_ ||
         std::equal(current->begin(), current->end(), reportedLatencyFeed_->begin(), reportedLatencyFeed_->end(),
                    [](const DevicePanelData &a, const DevicePanelData &b) {
                        return a.id == b.id && a.instance == b.instance && a.available == b.available &&
                               a.latency == b.latency;
                    }))) {
        reportedLatencyFeed_ = current;
        return;
    }
    const auto source = appliedSource(*store_);
    if (source.sequence() != sequence || !session_.presentationReady(source, sequence) ||
        !sqlite3_get_autocommit(store_->db().getHandle())) return;
    // An open edit can preview new latency before those settings enter history.
    const auto guard = gesture::detail::beginNavigation(*store_);
    if (!guard.status.ok()) return;
    try {
        const auto head = History(*store_).head();
        Payload report{{"version", 1}, {"sample_rate", rate},
                       {"history_head", head ? Payload(*head) : Payload(nullptr)}, {"devices", Payload::array()}};
        auto &devices = report["devices"];
        for (const auto &device : *current) {
            if (!device.available) continue;
            const auto *entry = session_.entryFor(device.id);
            if (!entry || !entry->resolvedPluginRef) continue;
            devices.push_back({{"device_id", device.id}, {"plugin_ref_id", *entry->resolvedPluginRef},
                               {"format", entry->resolvedFormat}, {"uid", entry->resolvedUid},
                               {"latency_samples", device.latency}});
        }
        SQLite::Statement write(store_->db(), "INSERT INTO main.session_state(key,value) "
            "VALUES('devices.reported_latency',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value "
            "WHERE session_state.value<>excluded.value");
        write.bind(1, report.dump());
        const bool viewWasCurrent = view_.storeCurrent(*store_);
        write.exec();
        if (viewWasCurrent) view_.acknowledgeAdvisoryWrite(*store_);
        reportedLatencyFeed_ = current;
        reportedLatencySequence_ = sequence;
        reportedLatencyRate_ = rate;
    } catch (const SQLite::Exception &e) {
        warning_ = std::string("Device latency report could not be saved: ") + e.what();
    }
}
void ProjectDocument::setParameterDemand(const void *consumer, const std::vector<std::int64_t> &devices) {
    if (feed_.setDemand(consumer, devices)) feed_.publish(session_, realisedGeneration_);
}
std::shared_ptr<const ParameterPublication> ProjectDocument::automationParameters(std::int64_t track) {
    return feed_.describeForAutomation(session_, track);
}
device::DeviceInstance* ProjectDocument::limiterReductionTarget(
    std::int64_t id, const engine::DeviceRuntimeToken& expected) {
    const auto* entry = session_.entryFor(id);
    if (!entry || entry->retired || entry->parked || entry->placeholder ||
        entry->resolvedUid != "org.adidaw.mix.limiter") return nullptr;
    auto* instance = session_.resolveDevice(expected);
    if (!instance || instance != session_.instanceFor(id) || !instance->loaded() ||
        session_.devices().nodeAt(entry->hostIndex).bypassed()) return nullptr;
    return instance;
}
void ProjectDocument::refreshLimiterReductionSources() {
    limiterReductionPublication_ = session_.graph().stats().published;
    std::erase_if(limiterReductionSources_, [this](const auto& item) {
        const auto& [id, source] = item;
        const auto mailbox = source.mailbox.lock();
        if (!mailbox || !mailbox->observed()) return true;
        if (limiterReductionTarget(id, source.expected)) return false;
        mailbox->revokeObservers();
        return true;
    });
}
mix::limiter::ReductionMailbox::Lease ProjectDocument::observeLimiterReduction(
    std::int64_t id, const engine::DeviceRuntimeToken& expected) {
    refreshLimiterReductionSources();
    auto* target = limiterReductionTarget(id, expected);
    if (!target) return {};
    auto mailbox = device::limiterReductionSource(*target);
    auto lease = mix::limiter::ReductionMailbox::observe(mailbox);
    if (lease) limiterReductionSources_.insert_or_assign(id, ReductionSource{expected, mailbox});
    return lease;
}
bool ProjectDocument::autoGainStage(bool lufs) {
    if (refuseDuringExport()) return false;
    if (store_->readOnly()) {
        error_ = "The project is read-only.";
        return false;
    }
    if (recording_ || landing_) {
        error_ = "Finish the current recording before running Auto Gain Stage.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before running Auto Gain Stage.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before running Auto Gain Stage.";
        return false;
    }
    if (!requirePluginState())
        return false;
    engine::GainStageOptions options;
    options.measure =
        lufs ? engine::GainStageMeasure::IntegratedLufs : engine::GainStageMeasure::GatedRms;
    const auto result = session_.autoGainStage(*store_, options);
    error_ = result.commit.error;
    if (!result.commit.ok)
        return false;
    if (!result.commit.seqs.empty()) {
        // With the session's overridden lanes, so the marks stand and one refresh does (DF-W30 b).
        view_.refresh(*store_, session_.overriddenLanes());
        return synchronise();
    }
    error_.clear();
    return true;
}
void ProjectDocument::configureFreezeTail(double seconds) noexcept {
    if (std::isfinite(seconds) && seconds >= 0)
        freezeTailSeconds_ = seconds;
}

void ProjectDocument::configureTrackRenderDispatch(std::function<void(std::function<void()>)> post) {
    postTrackRenderHost_ = std::move(post);
}

bool ProjectDocument::freezeTrack(std::int64_t track) {
    return startTrackRender(TrackRenderKind::Freeze, track);
}

bool ProjectDocument::unfreezeTrack(std::int64_t track) {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = "Stop recording before unfreezing a track.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before unfreezing a track.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before unfreezing a track.";
        return false;
    }
    if (playbackHoldsFreeze()) {
        error_ = kStopPlaybackFirst;
        return false;
    }
    const auto result = ops_.commitPrepared([&](Store &s, Actor) {
        return freeze::unfreeze(s, std::span<const std::int64_t>(&track, 1));
    });
    error_ = result.error;
    return result && synchronise();
}

bool ProjectDocument::flattenTrack(std::int64_t track) {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = "Stop recording before flattening a track.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before flattening a track.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before flattening a track.";
        return false;
    }
    if (playbackHoldsFreeze()) {
        error_ = kStopPlaybackFirst;
        return false;
    }
    try {
        RowIds rows(store_->db());
        const auto clip = rows.next("clips");
        const auto result = ops_.commitPrepared([&](Store &s, Actor actor) {
            return freeze::flatten(s, track, clip, actor);
        });
        error_ = result.error;
        return result && synchronise();
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

bool ProjectDocument::bounceTrackToNewTrack(std::int64_t track) {
    return startTrackRender(TrackRenderKind::BounceToNew, track);
}

bool ProjectDocument::bounceTrackInPlace(std::int64_t track) {
    return startTrackRender(TrackRenderKind::BounceInPlace, track);
}

bool ProjectDocument::consolidateAudio(const clip_edit::RangeSelection &range) {
    return !range.tracks.empty() && startTrackRender(TrackRenderKind::Consolidate, range.tracks.front(), range);
}

bool ProjectDocument::bounceSelection(const clip_edit::RangeSelection &range, std::vector<std::int64_t> picked) {
    return !range.tracks.empty() &&
           startTrackRender(TrackRenderKind::BounceToNew, range.tracks.front(), range, std::move(picked));
}

bool ProjectDocument::startTrackRender(TrackRenderKind kind, std::int64_t track, clip_edit::RangeSelection range,
                                       std::vector<std::int64_t> picked) {
    if (refuseDuringExport()) return false;
    try {
        if (trackRender_)
            throw std::runtime_error("A track is already rendering.");
        if (saveJob_ && !saveJob_->terminal())
            throw std::runtime_error("Wait for the project save before rendering a track.");
        if (store_->readOnly())
            throw std::runtime_error("The project is read-only.");
        if (recording_ || landing_)
            throw std::runtime_error("Stop recording before rendering a track.");
        if (!mixerDrags_.empty() || !parameterWrites_.empty() || !nativeWrites_.empty())
            throw std::runtime_error("Finish the current edit before rendering a track.");
        if (!deviceStopped_.load(std::memory_order_acquire) && (mailbox_.playing() || mailbox_.desiredPlaying()))
            throw std::runtime_error("Stop playback before rendering a track.");
        const char *label = kind == TrackRenderKind::Consolidate ? "Consolidate"
                            : kind == TrackRenderKind::Freeze ? "Freeze Track"
                            : kind == TrackRenderKind::BounceToNew ? "Bounce to New Track" : "Bounce Track in Place";
        auto lease = render::tryStartHeavyJob(label, render::HeavyJobPlayback::stoppedOnly);
        if (!lease)
            throw std::runtime_error(render::currentHeavyJob()
                ? "Wait for the running render to finish before starting another."
                : "Stop playback and recording before rendering a track.");
        if (kind == TrackRenderKind::BounceInPlace) {
            const auto current = view_.committed();
            const auto *trackNode = current ? current->findTrack(track) : nullptr;
            if (trackNode && trackNode->frozen)
                return flattenTrack(track);
        }
        if (kind != TrackRenderKind::Consolidate && !requirePluginState())
            return false;
        const auto snapshot = view_.committed();
        const auto *node = snapshot ? snapshot->findTrack(track) : nullptr;
        if (!node || node->frozenByGroup ||
            !(ordinaryTrack(*node) || (kind == TrackRenderKind::BounceToNew && node->kind == "group")) ||
            (node->frozen && kind != TrackRenderKind::BounceToNew))
            throw std::runtime_error("This track cannot be rendered.");

        auto work = std::make_unique<TrackRenderWork>();
        work->source = appliedSource(*store_);
        work->generation = work->source.editSequence();
        work->label = label;
        work->takesDevices = kind == TrackRenderKind::Freeze || kind == TrackRenderKind::BounceInPlace;
        work->lease = std::move(lease);
        if (kind != TrackRenderKind::Consolidate) {
            // SC-693: a rack that cannot play yet on what this renders is left out, as playback leaves it
            // out; the result names it, as the Export page does (SC-689).
            std::vector<render::Source> sources;
            for (const auto id : range.tracks.empty() ? std::vector<std::int64_t>{track} : range.tracks)
                sources.push_back({id, engine::OfflineTap::PreFader});
            work->unplayable = render::unplayableForExport(session_, sources);
        }
        render::Job job;
        job.project = store_->path();
        job.session.sampleRate = engineRate_;
        job.session.maxFrames = std::clamp(engineFrames_, 1, 4096);
        // Permanent renders must compensate even when live playback does not.
        session_.copyRenderSettingsTo(job.session);
        job.session.delayCompensation = true;
        job.encoding.format = audio::WavFormat::Float32;

        // SC-697: a refusal names each track as its header shows it, not its stored template.
        render::ShownNames shownNames;
        if (const SnapshotReader shown(view_.current()); shown.get())
            shownNames = shownTrackNames(shown);
        render::FreezeCaptureSpec freezeSpec;
        clip_edit::TrackBounceOptions newTrack;
        clip_edit::InPlaceBounceOptions inPlace;
        std::int64_t mediaId = 0;
        std::shared_ptr<const render::PinnedProject> pinned;
        {
            SQLite::Transaction read(store_->db(), SQLite::TransactionBehavior::DEFERRED);
            work->dataVersion = store_->db().execAndGet("PRAGMA main.data_version").getInt64();
            work->head = OpJournal(*store_).headSeq();
            if (range.tracks.empty()) {
                const auto frames = std::ceil(trackRenderLength(*store_, *node, freezeTailSeconds_) *
                                              job.session.sampleRate);
                if (!std::isfinite(frames) || frames > (std::int64_t{1} << 50))
                    throw std::runtime_error("The track is too long to render.");
                if (frames <= 0)
                    throw std::runtime_error("The track has no arrangement material to render.");
                job.endSample = static_cast<std::int64_t>(frames);
            }
            RowIds rows(store_->db());
            mediaId = rows.next("media_files");
            if (kind == TrackRenderKind::Freeze) {
                freezeSpec.tracks = {track};
                freezeSpec.endSample = job.endSample;
                freezeSpec.session = job.session;
                freezeSpec.documentGeneration = work->generation;
            } else if (kind == TrackRenderKind::BounceToNew) {
                newTrack.job = job;
                newTrack.sourceTrack = track;
                newTrack.newTrack = rows.next("tracks");
                newTrack.clipId = rows.next("clips");
                newTrack.mediaId = mediaId;
                newTrack.routingId = rows.next("routing");
                newTrack.documentGeneration = work->generation;
                newTrack.copyMixerSettings = true;
            } else if (kind == TrackRenderKind::BounceInPlace) {
                inPlace.job = job;
                inPlace.sourceTrack = track;
                inPlace.clipId = rows.next("clips");
                inPlace.mediaId = mediaId;
                inPlace.documentGeneration = work->generation;
                inPlace.replaceDevices = true;
            }
            if (range.tracks.empty())
                pinned = render::PinnedProject::capture(*store_);
            read.commit();
        }
        const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::system_clock::now().time_since_epoch()).count();
        std::packaged_task<TrackRenderWork::Result(std::stop_token)> prepare(
            [kind, range = std::move(range), picked = std::move(picked), rate = engineRate_,
             path = std::move(job.project), head = work->head, host = work->host, lease = work->lease,
             pinned = std::move(pinned), post = postTrackRenderHost_,
             loader = renderLoader_, freezeSpec = std::move(freezeSpec), newTrack = std::move(newTrack),
             inPlace = std::move(inPlace), shownNames = std::move(shownNames), mediaId,
             now](std::stop_token stop) mutable -> TrackRenderWork::Result {
                std::stop_callback stopWork(stop, [&] { lease->requestStop(); });
                if (!render::lowerCurrentWorkerPriority())
                    return "Could not lower the background render's priority.";
                StoreError problem{};
                // A writable Store checkpoints on close, changing the owner's
                // data_version even though render preparation only reads rows.
                auto reader = Store::open(path, problem, true);
                if (!reader || problem != StoreError::Ok)
                    return "The project could not be opened for rendering: " + std::string(toString(problem));
                if (OpJournal(*reader).headSeq() != head)
                    return "The project changed before rendering could start.";
                render::Control control;
                control.stop = lease->stopToken();
                control.heavyJob = lease;
                control.offlineAdmission = render::OfflineAdmission::Background;
                control.pinnedProject = std::move(pinned);
                control.shownNames = std::move(shownNames);
                control.onHost = [host, post](std::function<void()> action) {
                    host->invoke(std::move(action), [&] {
                        if (post)
                            post([host] { (void)host->service(); });
                    });
                };
                if (kind == TrackRenderKind::Consolidate)
                    return clip_edit::prepareAudioConsolidation(*reader, range, static_cast<std::uint32_t>(rate),
                                                                std::move(control));
                if (kind == TrackRenderKind::Freeze) {
                    const auto generation = freezeSpec.documentGeneration;
                    auto capture = render::captureFreezeAudio(*reader, std::move(freezeSpec), std::move(loader),
                                                              std::move(control));
                    if (!capture.ready())
                        return capture.error();
                    return freeze::prepareFreeze(*reader, std::move(capture), generation, mediaId, now);
                }
                if (kind == TrackRenderKind::BounceToNew && !range.tracks.empty())
                    return clip_edit::prepareBounceSelection(*reader, newTrack, range, picked, std::move(loader),
                                                             std::move(control));
                if (kind == TrackRenderKind::BounceToNew)
                    return clip_edit::prepareBounceToNewTrack(*reader, newTrack, std::move(loader), std::move(control));
                return clip_edit::prepareBounceInPlace(*reader, inPlace, std::move(loader), std::move(control));
            });
        work->completion = prepare.get_future();
        work->worker = std::jthread([prepare = std::move(prepare)](std::stop_token stop) mutable { prepare(stop); });
        trackRender_ = std::move(work);
        trackRenderStatus_.reset();
        error_.clear();
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

void ProjectDocument::pollTrackRender() {
    if (!trackRender_)
        return;
    auto &work = *trackRender_;
    const auto finish = [&](std::string message) {
        trackRenderStatus_ = std::move(message);
        trackRender_.reset();
    };
    try {
        if (!work.ready) {
            work.host->service();
            if (work.completion.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            work.ready.emplace(work.completion.get());
        }
        if (work.lease->stopToken().stop_requested()) {
            finish(work.cancelledForSaveAs ? "Track render cancelled for Save As." : work.label + " cancelled.");
            return;
        }
        // When the devices go, what is still held on one lands first, and is seen as a change below.
        if (work.takesDevices && !landHeldEdits()) {
            finish(work.label + " failed. " + error_);
            return;
        }
        const auto source = appliedSource(*store_);
        if (!source.sameConnection(work.source) || source.editSequence() != work.generation ||
            OpJournal(*store_).headSeq() != work.head || recording_ || landing_ ||
            store_->db().execAndGet("PRAGMA main.data_version").getInt64() != work.dataVersion) {
            finish(work.label + " stopped because the project changed.");
            return;
        }
        auto &prepared = *work.ready;
        if (const auto *message = std::get_if<std::string>(&prepared)) {
            finish(work.label + " failed. " + *message);
            return;
        }
        auto *freezeEdit = std::get_if<freeze::FreezeEdit>(&prepared);
        work.lease->setStage(render::HeavyJobPhase::finalizing);
        std::string failure;
        if (freezeEdit) {
            if (freezeEdit->ready())
                failure = ops_.commitPrepared([&](Store &s, Actor) {
                    return freeze::commitFreeze(s, *freezeEdit, work.generation);
                }).error;
            else
                failure = freezeEdit->error();
        } else if (auto *material = std::get_if<clip_edit::MaterialEdit>(&prepared)) {
            failure = ops_.commitPrepared(material->edit.requests, [&](Store &s, Actor actor) {
                return clip_edit::commitMaterial(s, *material, actor);
            }).error;
        } else {
            auto &bounce = std::get<clip_edit::TrackBounce>(prepared);
            if (bounce.ready())
                failure = ops_.commitPrepared([&](Store &s, Actor actor) {
                    return clip_edit::commitTrackBounce(s, bounce, work.generation, actor);
                }).error;
            else
                failure = bounce.error();
        }
        if (failure.empty() && !synchronise())
            failure = error_;
        if (!failure.empty()) {
            finish(work.label + " failed. " + failure);
            return;
        }
        auto done = work.label + " complete.";
        for (const auto &name : work.unplayable)
            done += " \"" + name + "\" cannot play yet and is left out, as it is in playback.";
        finish(std::move(done));
    } catch (const std::exception &e) {
        finish(work.label + " failed. " + e.what());
    }
}

void ProjectDocument::cancelTrackRender() noexcept {
    if (trackRender_) {
        trackRender_->lease->requestStop();
        trackRender_->worker.request_stop();
    }
}
void ProjectDocument::stopTrackRender() {
    if (trackRender_) {
        cancelTrackRender();
        if (trackRender_->completion.valid())
            trackRender_->host->wait(trackRender_->completion);
        trackRender_.reset();
    }
}

std::optional<std::string> ProjectDocument::takeTrackRenderStatus() {
    return std::exchange(trackRenderStatus_, std::nullopt);
}

bool ProjectDocument::compareDevice(const DevicePanelData &target, DeviceCompare action) {
    if (refuseDuringExport() || !landHeldEdits()) return false;
    if (!target.available || target.format != "internal" || !findBuiltin(target.uid) ||
        !deviceTargetCurrent(target.id, target.runtime, target.instance)) {
        error_ = "The device is no longer available for comparison.";
        return false;
    }
    refreshBanks();
    const auto id = target.id;
    const auto found = banks_->active.find(id);
    const auto *instance = session_.instanceFor(id);
    if (!instance || found == banks_->active.end() || found->second.b != target.bankB ||
        !banks_->subscription.active()) {
        error_ = "The device changed while the Compare menu was open.";
        return false;
    }
    const auto before = found->second;
    CommitOptions options;
    options.expectHead.emplace(OpJournal(*store_).headSeq());
    const auto current = banks_->settings(*store_, session_.model(), id, *instance);
    if (action == DeviceCompare::Copy) {
        found->second.other = current;
        error_.clear();
        return true;
    }

    std::vector<OpRequest> edits;
    OpTransactionInputs inputs;
    std::set<std::string> included;
    const auto attach = [&](const DeviceBanks::Stream &stream) {
        if (!included.insert(stream.hash).second) return;
        if (!stream.opener.empty()) {
            inputs.stateBlobs.push_back({stream.hash, stream.opener});
        } else if (stream.stored) {
            SQLite::Statement exists(store_->db(), "SELECT 1 FROM state_blobs WHERE hash_blake3=?");
            exists.bind(1, stream.hash);
            if (!exists.executeStep()) inputs.stateBlobs.push_back({stream.hash, *stream.stored});
        }
    };
    const char *label = before.b ? "Compare: Switch to A" : "Compare: Switch to B";
    bool loadsControls = false;
    for (const auto &[role, next] : before.other->streams) {
        const auto previous = current->streams.find(role);
        if (previous == current->streams.end()) {
            error_ = "The device no longer provides a state stream for comparison.";
            return false;
        }
        const auto &old = previous->second;
        if (old.hash == next.hash || (!old.opener.empty() && !next.opener.empty())) continue;
        OpRequest request;
        request.opType = "device.loadState";
        request.payload = {{"dev", id}, {"role", role}, {"hash", next.hash}, {"hint", next.hint}};
        request.label = label;
        attach(next);
        if (!old.opener.empty()) {
            attach(old);
            request.payload["undoLiveHash"] = old.hash;
        }
        edits.push_back(std::move(request));
        if (role == "state") loadsControls = true;
    }
    // A whole-state load can change even an unchanged parameter. Reapply its
    // explicit value after the stream, in the same transaction.
    for (std::int32_t i = 0; i < instance->paramCount(); ++i) {
        const auto *param = instance->paramAt(i);
        if (!param || param->missing) continue;
        const auto value = [&](const DeviceBanks::Values &values) {
            const auto entry = values.params.find(param->id);
            return entry == values.params.end() ? param->defaultValue.normalized : entry->second;
        };
        const auto next = value(*before.other);
        if (value(*current) == next && !(loadsControls && before.other->params.contains(param->id))) continue;
        OpRequest request;
        request.opType = "device.setParam";
        request.payload = {{"dev", id}, {"param", param->id}, {"norm", next}};
        if (param->id == "1" && DeviceBanks::isFilter(*instance))
            request.payload["real"] = std::round(next * 10);
        request.label = label;
        edits.push_back(std::move(request));
    }
    const auto source = appliedSource(*store_);
    const auto result = inputs.stateBlobs.empty() ? ops_.submit(std::move(edits)) :
        ops_.commitPrepared(edits, [&](Store &store, Actor) {
            return OpJournal(store).commitCaptured(edits, source, options, inputs);
        });
    error_ = result.error;
    if (!result.ok) return false;
    const DeviceBanks::State after{before.ref, !before.b, current};
    if (!result.seqs.empty())
        banks_->switches.emplace(result.seqs.front(), DeviceBanks::Switch{id, before, after});
    banks_->active.insert_or_assign(id, after);
    if (!synchronise()) return false;
    const auto applied = parameterOps_.retryApplied(captureNowMs());
    if (applied.state == engine::AppliedDeliveryState::Refused || applied.state == engine::AppliedDeliveryState::Invalidated) {
        error_ = "The comparison was recorded, but could not be delivered to the device. " + applied.error;
        return false;
    }
    // Manual 23.2.2: even unchanged controls lose automation on a switch.
    for (const auto &lane : session_.model().automationLanes)
        if (lane.ownerKind == "device" && lane.ownerId == id && lane.paramRef != kDeviceActivatorParamRef &&
            !session_.overrideDeviceAutomation(id, lane.paramRef)) {
            error_ = session_.error();
            return false;
        }
    followOverrides();
    feed_.publish(session_, realisedGeneration_);
    return true;
}

bool ProjectDocument::deviceAction(const std::string &op, Payload payload) {
    if (op == "device.remove" && !capturePluginState(payload.value("id", std::int64_t{})))
        return false;
    if (op == "chain.delete") {
        const auto chain = payload.value("id", std::int64_t{});
        if (!requirePluginStateOn("SELECT id FROM device_chains WHERE id=?", {&chain, 1})) return false;
    }
    OpRequest r;
    r.opType = op;
    r.payload = std::move(payload);
    if (op == "device.rename") r.label = "Change \"Device Name\"";
    const bool activator = op == "device.setEnabled";
    const auto id = activator || op == "device.remove" ? r.payload.value("id", std::int64_t{}) : 0;
    if (id != 0) {
        const auto row=std::find_if(session_.model().devices.begin(),session_.model().devices.end(),
            [id](const auto& device){return device.id==id;});
        const auto name=row==session_.model().devices.end()?std::string("device"):row->name;
        r.label=(op=="device.remove"?"Remove ":r.payload.value("enabled",false)?"Enable ":"Disable ")+name;
    }
    // A confirmed Configure removal is one transaction and one Undo. Reuse
    // lane deletion so arrangement and clip streams (including curves) travel together.
    std::vector<OpRequest> edits;
    if (op == "device.setPanel" && r.payload.contains("removeLinks")) {
        auto links = std::move(r.payload["removeLinks"]);
        r.payload.erase("removeLinks");
        for (const auto &lane : links["lanes"])
            edits.push_back(automation::deleteLane(lane.get<std::int64_t>()));
        for (const auto &binding : links["bindings"]) {
            OpRequest unbind;
            unbind.opType = "controller.unbind";
            unbind.payload = {{"id", binding}};
            edits.push_back(std::move(unbind));
        }
        if (links.contains("macros"))
            r.payload["macroMappings"] = std::move(links["macros"]);
    }
    edits.push_back(std::move(r));
    const auto result = ops_.submit(std::move(edits));
    error_ = result.error;
    if (!result.ok || !synchronise())
        return false;
    // The requested played value can equal the saved switch. In that case the
    // durable operation succeeds but refresh sees no manual baseline change.
    const bool followed = !activator || session_.overrideDeviceActivator(id);
    if (activator)
        followOverrides();
    feed_.publish(session_, realisedGeneration_);
    if (!followed)
        error_ = session_.error();
    return followed;
}
namespace {
bool readClipboardDevice(Store &store, const RackAutoSelect &switches, std::int64_t id, DeviceCopy &out,
                         std::string &error, bool inTrack = false) {
    auto copy = readDeviceCopy(store, id);
    if (!copy.ok) {
        error = copy.error.empty() ? "The device could not be copied." : copy.error;
        return false;
    }
    // A rack with nested chains reads, but the engine cannot paste it (no nested chain image yet):
    // refused here, so a Cut never removes what could not come back.
    if (copy.hasNestedChains && !inTrack) {
        error = "A rack with chains inside it cannot be copied yet (rack paste needs a nested chain image).";
        return false;
    }
    if (copy.insert.at("rack").get<bool>())
        copy.rackAutoSelect = switches.enabled(id, copy.insert.at("rackKind") == "drum");
    out = std::move(copy);
    error.clear();
    return true;
}

void setClipboardDeviceState(DeviceCopy &copy, const device::DeviceInstance &instance,
                             engine::ParamOps::DevicePresetState image) {
    std::map<std::string, Payload> parameters;
    for (auto &row : copy.insert.at("params")) {
        auto id = row.at("param").get<std::string>();
        parameters.emplace(std::move(id), std::move(row));
    }
    for (const auto &[id, normalized] : image.parameters) {
        const auto *descriptor = instance.findParam(id);
        if (!descriptor)
            throw std::runtime_error("A parameter changed while the device was being copied.");
        auto &row = parameters[id];
        if (row.is_null()) {
            row = {{"param", id}, {"name", descriptor->name}, {"unit", descriptor->unit},
                   {"flags", descriptor->flags}};
        } else if (row.at("norm") == normalized) {
            continue;
        }
        row["norm"] = normalized;
        row["real"] = descriptor->hasRealRange
            ? Payload(descriptor->minReal + normalized * (descriptor->maxReal - descriptor->minReal))
            : Payload(nullptr);
        row["display"] = "";
    }
    auto &parameterRows = copy.insert.at("params");
    parameterRows = Payload::array();
    for (auto &entry : parameters)
        parameterRows.push_back(std::move(entry.second));

    std::map<std::string, Payload> roles;
    for (auto &row : copy.insert.at("state")) {
        auto role = row.at("role").get<std::string>();
        roles.emplace(std::move(role), std::move(row));
    }
    std::set<std::string> hashes;
    for (auto &[role, bytes] : image.state) {
        if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::runtime_error("The plug-in state is too large to copy.");
        const auto hash = media::blake3Bytes(bytes);
        if (!hash)
            throw std::runtime_error("The plug-in state could not be hashed for Copy.");
        std::string hint = instance.identity().format;
        if (const auto existing = roles.find(role); existing != roles.end() &&
            existing->second.contains("hint") && existing->second.at("hint").is_string()) {
            const auto &savedHint = existing->second.at("hint").get_ref<const std::string &>();
            if (!savedHint.empty())
                hint = savedHint;
        }
        roles[role] = {{"role", role}, {"hash", hash.hex}, {"hint", std::move(hint)}};
        if (hashes.insert(hash.hex).second)
            copy.stateBlobs.push_back({hash.hex, std::move(bytes)});
    }
    auto &stateRows = copy.insert.at("state");
    stateRows = Payload::array();
    for (auto &entry : roles)
        stateRows.push_back(std::move(entry.second));
}
} // namespace

bool ProjectDocument::copyDevice(std::int64_t id, DeviceCopy &out) {
    return copyDeviceImage(id, out, false);
}

bool ProjectDocument::copyDeviceImage(std::int64_t id, DeviceCopy &out, bool inTrack) {
    if (refuseDuringExport()) return false;
    try {
        const auto source = appliedSource(*store_);
        const auto sequence = source.sequence();
        DeviceCopy copy;
        if (!readClipboardDevice(*store_, views_.rackAutoSelect(), id, copy, error_, inTrack))
            return false;
        const auto *entry = session_.entryFor(id);
        if (!store_->readOnly() && entry && !entry->placeholder && !entry->parked && !entry->retired &&
            !mix::functionForReference(entry->resolvedFormat, entry->resolvedUid)) {
            const auto runtime = session_.deviceRuntimeToken(id);
            const auto *instance = session_.resolveDevice(runtime);
            const auto remoteHost = copy.remoteHost ? std::optional(copy.remoteHost->id) : std::nullopt;
            if (!instance || !copy.reference || entry->resolvedPluginRef != copy.reference->id ||
                entry->resolvedFormat != copy.reference->format || entry->resolvedUid != copy.reference->uid ||
                entry->resolvedRemoteHost != remoteHost)
                throw std::runtime_error("The device changed before Copy.");
            auto image = parameterOps_.readDeviceCopyState(id, error_);
            if (!image) return false;
            if (session_.resolveDevice(runtime) != instance)
                throw std::runtime_error("The device changed while it was being copied.");
            setClipboardDeviceState(copy, *instance, std::move(*image));
        }
        if (!source.alive() || source.sequence() != sequence || !source.sameConnection(appliedSource(*store_)))
            throw std::runtime_error("The source project changed while the device was being copied.");
        out = std::move(copy);
        return true;
    } catch (const std::exception &error) {
        error_ = error.what();
        return false;
    }
}

// DF-E108: Copy and Duplicate borrow the device clipboard reader. A complete
// track image already includes rack children. Keep the blobs private until
// the destination track and its rows commit together.
bool ProjectDocument::copyTrackDevices(Payload &contents, OpTransactionInputs &inputs) {
    if (refuseDuringExport()) return false;
    try {
        const auto source = appliedSource(*store_);
        const auto sequence = source.sequence();
        std::set<std::int64_t> captured;
        std::set<std::string> included;
        auto replacements = Payload::array();
        auto &rows = contents.at("rows");
        for (const auto &entry : rows) {
            if (entry.at("table") != "devices" || !entry.at("after").is_null()) continue;
            const auto id = entry.at("before").at("id").get<std::int64_t>();
            const auto *live = session_.entryFor(id);
            if (!live || live->placeholder || live->parked || live->retired ||
                mix::functionForReference(live->resolvedFormat, live->resolvedUid)) continue;
            DeviceCopy copy;
            if (!copyDeviceImage(id, copy, true)) return false;
            captured.insert(id);
            const auto replace = [&](const char *table, Payload key, Payload row) {
                row.update(key);
                replacements.push_back({{"table", table}, {"key", std::move(key)},
                                        {"before", std::move(row)}, {"after", nullptr}});
            };
            for (const auto &p : copy.insert.at("params"))
                replace("plugin_params", {{"device_id", id}, {"param_id", p.at("param")}},
                        {{"name", p.at("name")}, {"normalized_value", p.at("norm")}, {"real_value", p.at("real")},
                         {"display", p.at("display")}, {"unit", p.at("unit")}, {"flags", p.at("flags")}});
            for (const auto &p : copy.insert.at("state"))
                replace("plugin_state", {{"device_id", id}, {"stream_role", p.at("role")}},
                        {{"state_hash", p.at("hash")}, {"format_hint", p.at("hint")}});
            for (auto &blob : copy.stateBlobs)
                if (included.insert(blob.hash).second)
                    inputs.stateBlobs.push_back(std::move(blob));
        }
        if (!source.alive() || source.sequence() != sequence || !source.sameConnection(appliedSource(*store_)))
            throw std::runtime_error("The source project changed while the track was being copied.");
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Payload &entry) {
            return (entry.at("table") == "plugin_state" || entry.at("table") == "plugin_params") &&
                   captured.contains(entry.at("before").at("device_id").get<std::int64_t>());
        }), rows.end());
        for (auto &row : replacements) rows.push_back(std::move(row));
        return true;
    } catch (const std::exception &error) {
        error_ = error.what();
        return false;
    }
}

namespace {
void requireEditableDeviceTrack(SQLite::Database &db, std::int64_t track) {
    SQLite::Statement editable(db,
        "WITH RECURSIVE enclosing(id,parent_id,frozen,locked) AS ("
        " SELECT id,parent_id,frozen,locked FROM tracks WHERE id=?"
        " UNION SELECT t.id,t.parent_id,t.frozen,t.locked FROM tracks t JOIN enclosing e ON t.id=e.parent_id)"
        " SELECT 1 FROM enclosing WHERE frozen<>0 OR locked<>0 LIMIT 1");
    editable.bind(1, track);
    if (editable.executeStep())
        throw std::runtime_error("Devices cannot be edited on a frozen or locked track.");
}
} // namespace

std::vector<DeviceMoveSource> ProjectDocument::deviceRange(std::span<const DevicePanelData> selected, bool mutation) {
    if (selected.empty())
        throw std::runtime_error("Select one or more devices first.");
    if (mutation && store_->readOnly())
        throw std::runtime_error("The project is read-only.");
    const auto chain = selected.front().chain;
    const auto track = selected.front().track;
    std::set<std::int64_t> ids;
    for (const auto &device : selected) {
        if (device.chain != chain || device.track != track || !ids.insert(device.id).second)
            throw std::runtime_error("Select distinct devices from one chain.");
        // A rack child can have a displayed identity but no playback runtime
        // yet, or a runtime of its own now that racks play their chains.
        // Require that exact nested publication before copying its rows.
        const bool live = !device.runtime.claimIdentity().expired();
        if (!mutation) {
            const auto sameRuntime = [&](const DevicePanelData &item) {
                if (!live) return item.runtime.claimIdentity().expired();
                return !item.runtime.claimIdentity().expired() &&
                       device.runtime.sameInstance(session_.deviceRuntimeToken(device.id)) &&
                       session_.resolveDevice(device.runtime) != nullptr;
            };
            const auto matches = [&](const auto &self, const ParameterPublication &list) -> bool {
                for (const auto &parent : list)
                    for (const auto &nested : parent.rackChains) {
                        for (const auto &item : nested.devices)
                            if (item.id == device.id && item.chain == chain && item.track == track &&
                                item.instance == device.instance && sameRuntime(item))
                                return true;
                        if (self(self, nested.devices)) return true;
                    }
                return false;
            };
            if (synchronise() && matches(matches, *feed_.current())) continue;
        }
        if (!deviceTargetCurrent(device.id, device.runtime, device.instance))
            throw std::runtime_error("One of the selected devices changed or belongs to another project.");
        if (selected.size() > 1 && device.runtime.claimIdentity().expired()) {
            const auto publication = feed_.current();
            const auto *shown = publishedDevice(*publication, device.id, device.instance);
            if (!shown || !shown->rack || shown->track != track || shown->chain != chain)
                throw std::runtime_error("One of the selected devices changed or belongs to another project.");
        }
    }
    auto &db = store_->db();
    if (track <= 0 || adi::detail::deviceChainOwner(db, chain) != track)
        throw std::runtime_error("The selected device chain changed tracks.");
    if (mutation) requireEditableDeviceTrack(db, track);
    std::vector<DeviceMoveSource> ordered;
    ordered.reserve(selected.size());
    for (const auto &device : adi::detail::deviceChainOrder(db, chain))
        if (ids.contains(device.id))
            ordered.push_back({device.id, track, chain});
    if (ordered.size() != selected.size())
        throw std::runtime_error("One of the selected devices changed chains.");
    return ordered;
}

bool ProjectDocument::copyDevices(std::span<const DevicePanelData> selected, std::vector<DeviceCopy> &out, bool cut) {
    return editDeviceRange(selected, &out, cut);
}

bool ProjectDocument::removeDevices(std::span<const DevicePanelData> selected) {
    return editDeviceRange(selected, nullptr, true);
}

bool ProjectDocument::editDeviceRange(std::span<const DevicePanelData> selected, std::vector<DeviceCopy> *clipboard,
                                      bool remove) {
    try {
        if (!remove) {
            if (refuseDuringExport()) return false;
            const auto source = appliedSource(*store_);
            const auto sequence = source.sequence();
            const auto devices = deviceRange(selected, false);
            std::vector<DeviceCopy> copies;
            copies.reserve(devices.size());
            for (const auto &device : devices) {
                DeviceCopy copy;
                if (!copyDevice(device.device, copy)) return false;
                copies.push_back(std::move(copy));
            }
            if (!source.alive() || source.sequence() != sequence || !source.sameConnection(appliedSource(*store_)))
                throw std::runtime_error("The source project changed while the devices were being copied.");
            (void)deviceRange(selected, false);
            if (clipboard) *clipboard = std::move(copies);
            return true;
        }
        // Validate first, then let state capture finish its own journal writes. The range read and
        // removal guards must see that committed state and still name the selected instances.
        const auto validated = deviceRange(selected, remove);
        if (clipboard) {
            for (const auto &device : validated) {
                DeviceCopy probe;
                if (!readClipboardDevice(*store_, views_.rackAutoSelect(), device.device, probe, error_))
                    return false;
            }
        }
        for (const auto &device : validated)
            if (!capturePluginState(device.device))
                return false;
        std::vector<DeviceCopy> copied;
        std::vector<OpRequest> requests;
        OpTransactionInputs inputs;
        CommitOptions options;
        const auto source = appliedSource(*store_);
        {
            auto &db = store_->db();
            std::optional<SQLite::Transaction> read;
            if (sqlite3_get_autocommit(db.getHandle()) != 0)
                read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
            const auto devices = deviceRange(selected, remove);
            options.expectHead.emplace(OpJournal(*store_).headSeq());
            for (const auto &device : devices) {
                if (clipboard) {
                    DeviceCopy copy;
                    if (!readClipboardDevice(*store_, views_.rackAutoSelect(), device.device, copy, error_))
                        return false;
                    copied.push_back(std::move(copy));
                }
                if (remove) {
                    inputs.rowGuards.push_back({"devices", {{"id", device.device}},
                        adi::detail::captureRow(db, "devices", "id", device.device)});
                    OpRequest request;
                    request.opType = "device.remove";
                    request.payload = {{"id", device.device}};
                    request.label = clipboard ? "Cut Devices" : "Remove Devices";
                    request.targetKind = "device";
                    request.targetId = device.device;
                    requests.push_back(std::move(request));
                }
            }
            if (remove) {
                const auto chain = devices.front().chain;
                inputs.rowGuards.push_back({"device_chains", {{"id", chain}},
                    adi::detail::captureRow(db, "device_chains", "id", chain)});
                requests.front().selBefore = sessionState_.advisory();
            }
        }
        if (remove) {
            const auto result = ops_.commitPrepared(requests, [&](Store &store, Actor) {
                return OpJournal(store).commitCaptured(requests, source, options, inputs);
            }, &options);
            error_ = result.error;
            if (!result.ok)
                return false;
            const bool refreshed = synchronise();
            if (refreshed)
                feed_.publish(session_, realisedGeneration_);
            if (clipboard)
                *clipboard = std::move(copied);
            return true;
        }
        if (clipboard)
            *clipboard = std::move(copied);
        error_.clear();
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

std::int64_t ProjectDocument::retainedDeviceId() const noexcept {
    // Removed instances stay alive for Undo, even after their store rows leave.
    std::int64_t id = 0;
    for (std::size_t i = 0; i < session_.entryCount(); ++i)
        id = std::max(id, session_.entryAt(i).deviceId);
    return id;
}
namespace {
// Capture the new sibling order and the device batch's expected head from
// the same read transaction. Preparation does not publish a temporary track.
template <class Prepare>
PreparedBuiltinInsert prepareDeviceDrop(Store &store, bool midi, const RecordingDefaults *defaults,
                                         bool newInstrumentTrack, Prepare prepare) {
    try {
        auto &db = store.db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        const auto snapshot = engine::SnapshotBuilder::fromStore(store, {}, false);
        const auto track = RowIds(db).next("tracks");
        std::optional<RecordingDefaults> forSong;
        if (defaults != nullptr)
            forSong = recordingDefaultsFor(store, *defaults);
        auto edit = insertTrack(snapshot->tracks, 0, midi, forSong ? &*forSong : nullptr, track);
        auto prepared = prepare(track, edit.ops);
        if (newInstrumentTrack)
            for (auto &request : prepared.requests)
                request.label = "Insert Device and Track";
        return prepared;
    } catch (const std::exception &error) {
        PreparedBuiltinInsert refused;
        refused.error = error.what();
        return refused;
    }
}
} // namespace
bool ProjectDocument::insertBuiltin(const std::string &uid, std::int64_t track, std::optional<std::int64_t> before,
                                    const RecordingDefaults *defaults, bool exclusiveArm, bool newInstrumentTrack) {
    const preset::Identity identity{"internal", uid, {}};
    if (track != 0)
        return finishInsert(prepareBuiltinInsert(*store_, uid, track, before, retainedDeviceId(), {}, exclusiveArm),
                            identity);
    const auto *info = uid == kDrumRackUid ? &kDrumRackInfo : findBrowserDevice(uid);
    const bool midi = info && (info->instrument || info->category == "MIDI Effects");
    return finishInsert(prepareDeviceDrop(*store_, midi, defaults, newInstrumentTrack,
        [&](std::int64_t id, std::span<const OpRequest> newTrack) {
            return prepareBuiltinInsert(*store_, uid, id, before, retainedDeviceId(), newTrack, exclusiveArm);
        }), identity);
}
bool ProjectDocument::insertPlugin(const rows::PluginRef &ref, std::int64_t track,
                                   std::optional<std::int64_t> before, const PluginInsertOptions& options) {
    return finishInsert(preparePluginInsert(*store_, ref, track, before, options, retainedDeviceId()),
                        {ref.format, ref.uid, ref.shellId});
}
bool ProjectDocument::loadPlugin(const rows::PluginRef &ref, std::int64_t track, std::optional<std::int64_t> before,
                                 const RecordingDefaults *defaults, bool exclusiveArm, bool newInstrumentTrack) {
    PluginInsertOptions options;
    options.exclusiveArm = exclusiveArm;
    if (pluginRouteDefault)
        options.expressionRoute = pluginRouteDefault(ref.format, ref.uid);
    if (track == 0)
        return finishInsert(prepareDeviceDrop(*store_, ref.subtype == "instrument" || ref.subtype == "midi_effect", defaults, newInstrumentTrack,
            [&](std::int64_t id, std::span<const OpRequest> newTrack) {
                return preparePluginInsert(*store_, ref, id, before, options, retainedDeviceId(), newTrack);
            }), {ref.format, ref.uid, ref.shellId});
    if (ref.subtype == "instrument") {
        try {
            SQLite::Statement kind(store_->db(), "SELECT kind FROM tracks WHERE id=?");
            kind.bind(1, track);
            if (kind.executeStep() && kind.getColumn(0).getString() != "midi" &&
                kind.getColumn(0).getString() != "instrument") {
                error_ = ref.name + " is an instrument: load it onto a MIDI track";
                return false;
            }
        } catch (const std::exception &e) {
            error_ = e.what();
            return false;
        }
        options.replaceInstrument = true;
    }
    return insertPlugin(ref, track, before, options);
}

std::optional<preset::Preset> ProjectDocument::captureDevicePreset(const DevicePanelData &target, bool asDefault) {
    if (refuseDuringExport() || !landHeldEdits()) return std::nullopt;
    error_.clear();
    if (!deviceTargetCurrent(target.id, target.runtime, target.instance)) {
        if (error_.empty()) error_ = "The device is no longer current.";
        return std::nullopt;
    }
    try {
        preset::Preset values;
        {
            SQLite::Statement device(store_->db(),
                                     "SELECT p.format,p.uid,p.shell_id,p.name FROM devices d JOIN plugin_refs p "
                                     "ON p.id=d.plugin_ref_id WHERE d.id=? AND d.is_rack=0");
            device.bind(1, target.id);
            if (!device.executeStep())
                throw std::runtime_error("This device has no portable preset identity.");
            values.device.format = device.getColumn(0).getString();
            values.device.uid = device.getColumn(1).getString();
            if (!device.getColumn(2).isNull())
                values.device.shellId = device.getColumn(2).getInt64();
            values.deviceName = device.getColumn(3).getString();
        }
        const auto &zones = session_.model().deviceMpeZones;
        if (const auto zone = zones.find(target.id); zone != zones.end())
            values.mpeZone = zone->second;
        if (!asDefault && store_->db().tableExists("object_info")) {
            SQLite::Statement note(store_->db(), "SELECT text FROM object_info WHERE device_id=?");
            note.bind(1, target.id);
            if (note.executeStep())
                values.infoText = note.getColumn(0).getString();
        }
        if (!asDefault || values.device.format == "internal") {
            auto current = parameterOps_.readDevicePresetState(target.id, error_);
            if (!current)
                return std::nullopt;
            values.parameters = std::move(current->parameters);
            values.state = std::move(current->state);
        }
        const auto &panels = session_.model().devicePanels;
        const auto panel = std::find_if(panels.begin(), panels.end(), [&](const auto &row) { return row.deviceId == target.id; });
        if (panel != panels.end())
            values.panel = panel->params;
        const auto& axes = session_.model().panelAxes;
        if (const auto found = axes.find(target.id); found != axes.end()) values.axes = found->second;
        return values;
    } catch (const std::exception &e) {
        error_ = e.what();
        return std::nullopt;
    }
}

bool ProjectDocument::saveDevicePreset(const DevicePanelData &target, const std::filesystem::path &library,
                                       const std::string &name, std::filesystem::path &saved) {
    auto values = captureDevicePreset(target);
    if (!values)
        return false;
    try {
        values->name = name;
        saved = preset::write(library, *values);
        error_.clear();
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

preset::Preset ProjectDocument::captureRackPreset(std::int64_t rack, std::optional<std::int64_t> chain) {
    return preset::captureChain(*store_, session_.model(), rack, chain,
        [this](std::int64_t id, preset::Preset &child) {
            if (!parameterOps_.isAttached(id)) return false;
            auto live = parameterOps_.readDevicePresetState(id, error_);
            if (!live) throw std::runtime_error(error_);
            child.parameters = std::move(live->parameters);
            child.state = std::move(live->state);
            return true;
        });
}

bool ProjectDocument::saveChainPreset(const DevicePanelData &rack, std::int64_t chain,
                                      const std::filesystem::path &library, const std::string &name,
                                      std::filesystem::path &saved) {
    if (refuseDuringExport() || !landHeldEdits()) return false;
    try {
        if (!deviceTargetCurrent(rack.id, rack.runtime, rack.instance))
            throw std::runtime_error("The rack changed. Open its menu again.");
        auto values = captureRackPreset(rack.id, chain);
        values.name = name;
        saved = preset::write(library, values);
        error_.clear();
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

bool ProjectDocument::saveDefaultDevicePreset(const DevicePanelData &target, const std::filesystem::path &library) {
    auto values = captureDevicePreset(target, true);
    if (!values)
        return false;
    try {
        values->name = "Default";
        (void)preset::writeDefault(library, *values);
        error_.clear();
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

std::int64_t ProjectDocument::loadDevicePreset(preset::Preset presetValue, std::int64_t track,
                                              std::optional<std::int64_t> before,
                                              const std::optional<rows::PluginRef> &installed) {
    try {
        PreparedBuiltinInsert prepared;
        if (presetValue.device.format == "internal") {
            if (const auto *info = findBrowserDevice(presetValue.device.uid); info && !info->rackKind.empty()) {
                if (refuseDuringExport() || !settleParameters()) return 0;
                auto rack = preset::prepareChain(*store_, presetValue, track, before, retainedDeviceId(),
                                                 resolvePresetPlugin, device::mixFunctionAvailability);
                return finishDevicePreset(std::move(rack.insert), {}, PresetLoad::Chain, std::move(rack.settings));
            }
            if (presetValue.device.shellId)
                throw std::runtime_error("This built-in preset has a plug-in shell ID.");
            prepared = prepareBuiltinInsert(*store_, presetValue.device.uid, track, before, retainedDeviceId());
        } else {
            if (!installed || preset::Identity{installed->format, installed->uid, installed->shellId} != presetValue.device)
                throw std::runtime_error("The exact plug-in for this preset is unavailable.");
            PluginInsertOptions options;
            options.replaceInstrument = installed->subtype == "instrument";
            prepared = preparePluginInsert(*store_, *installed, track, before, options, retainedDeviceId());
        }
        return finishDevicePreset(std::move(prepared), std::move(presetValue));
    } catch (const std::exception &e) {
        error_ = e.what();
        return 0;
    }
}

std::optional<ProjectDocument::HotSwapTargetInfo> ProjectDocument::hotSwapTarget(const DevicePanelData &target) {
    try {
        if (store_->readOnly())
            throw std::runtime_error("The project is read-only.");
        if (!deviceTargetCurrent(target.id, target.runtime, target.instance))
            throw std::runtime_error("The Hot-Swap device is no longer current.");
        SQLite::Statement device(store_->db(),
                                 "SELECT p.format,p.uid,p.shell_id,p.subtype FROM devices d "
                                 "JOIN plugin_refs p ON p.id=d.plugin_ref_id JOIN device_chains c ON c.id=d.chain_id "
                                 "WHERE d.id=? AND c.id=? AND c.track_id=? AND d.is_rack=0");
        device.bind(1, target.id);
        device.bind(2, target.chain);
        device.bind(3, target.track);
        if (!device.executeStep())
            throw std::runtime_error("The Hot-Swap device is no longer on that track and chain.");
        SQLite::Statement editable(store_->db(),
            "WITH RECURSIVE enclosing(id,parent_id,frozen,locked) AS ("
            " SELECT id,parent_id,frozen,locked FROM tracks WHERE id=?"
            " UNION SELECT t.id,t.parent_id,t.frozen,t.locked FROM tracks t JOIN enclosing e ON t.id=e.parent_id)"
            " SELECT 1 FROM enclosing WHERE frozen<>0 OR locked<>0 LIMIT 1");
        editable.bind(1, target.track);
        if (editable.executeStep())
            throw std::runtime_error("A device cannot be swapped on a frozen or locked track.");
        HotSwapTargetInfo result;
        result.device.format = device.getColumn(0).getString();
        result.device.uid = device.getColumn(1).getString();
        if (!device.getColumn(2).isNull())
            result.device.shellId = device.getColumn(2).getInt64();
        result.subtype = device.getColumn(3).getString();
        error_.clear();
        return result;
    } catch (const std::exception &e) {
        error_ = e.what();
        return std::nullopt;
    }
}

std::optional<ProjectDocument::HotSwapTargetInfo> ProjectDocument::hotSwapTargetAfterCapture(
    const DevicePanelData &target) {
    const auto current = hotSwapTarget(target);
    // Built-in edits already own their state in the journal. Preset recall
    // keeps their inverse in the same transaction, including unauthored rows.
    if (!current || current->device.format == "internal")
        return current;
    if (!capturePluginState(target.id))
        return std::nullopt;
    // The plug-in's capture runs on the owner and may yield to UI changes.
    // Prepare the swap against the committed state and the same live target.
    return hotSwapTarget(target);
}

std::int64_t ProjectDocument::hotSwapBuiltin(const DevicePanelData &target, const std::string &uid) {
    if (!hotSwapTarget(target))
        return 0;
    if (const auto probe = prepareBuiltinReplacement(*store_, uid, target.id, retainedDeviceId()); !probe.ok) {
        error_ = probe.error;
        return 0;
    }
    if (!hotSwapTargetAfterCapture(target))
        return 0;
    auto prepared = prepareBuiltinReplacement(*store_, uid, target.id, retainedDeviceId());
    const auto id = prepared.deviceId;
    return finishInsert(std::move(prepared), {"internal", uid, {}}) ? id : 0;
}

std::int64_t ProjectDocument::hotSwapPlugin(const DevicePanelData &target, const rows::PluginRef &ref) {
    if (!hotSwapTarget(target))
        return 0;
    if (const auto probe = preparePluginReplacement(*store_, ref, target.id, retainedDeviceId()); !probe.ok) {
        error_ = probe.error;
        return 0;
    }
    if (!hotSwapTargetAfterCapture(target))
        return 0;
    auto prepared = preparePluginReplacement(*store_, ref, target.id, retainedDeviceId());
    const auto id = prepared.deviceId;
    return finishInsert(std::move(prepared), {ref.format, ref.uid, ref.shellId}) ? id : 0;
}

bool ProjectDocument::hotSwapSample(const DevicePanelData &target, std::int32_t slot,
                                    const std::filesystem::path &file, std::int64_t nowUtc) {
    return hotSwapIndexedSample(target, slot, file, nowUtc, {}) == SampleAssignmentResult::Applied;
}

ProjectDocument::SampleAssignmentResult ProjectDocument::hotSwapIndexedSample(
    const DevicePanelData &target, std::int32_t slot, const std::filesystem::path &file,
    std::int64_t nowUtc, std::string_view expectedHash) {
    if (audio::onAudioThread || !hotSwapTarget(target))
        return SampleAssignmentResult::Failed;
    return assignSampleWithIdentity(target.id, slot, file, nowUtc, expectedHash);
}

static void validatePresetSample(const std::string &uid, const std::string &role,
                                 const std::vector<std::byte> &bytes, double sampleRate) {
    if (bytes.empty())
        throw std::runtime_error("The preset has an empty sample state stream.");
    const auto sample = json_reader::fromCbor(bytes);
    const auto info = device::inspectBuiltinSample(sample);
    if (info.uid != uid || role != "sample:" + std::to_string(info.slot))
        throw std::runtime_error("The preset contains a sample for a different device or slot.");
    // Check the embedded PCM before marking the sample portable.
    (void)device::restoreBuiltinSample(sample, sampleRate);
}

std::int64_t ProjectDocument::hotSwapPreset(const DevicePanelData &target, preset::Preset presetValue,
                                          const std::optional<rows::PluginRef> &installed) {
    const auto initial = hotSwapTarget(target);
    if (!initial)
        return 0;
    const bool matchingTarget = initial->device == presetValue.device;
    const bool matchingBuiltin = presetValue.device.format == "internal" && !presetValue.device.shellId;
    const bool matchingInstalled =
        installed && preset::Identity{installed->format, installed->uid, installed->shellId} == presetValue.device;
    if (!matchingTarget && !matchingBuiltin && !matchingInstalled) {
        error_ = "The exact plug-in for this preset is unavailable.";
        return 0;
    }
    if (matchingTarget) {
        if (const auto *instance = session_.instanceFor(target.id)) {
            for (const auto &[paramId, normalized] : presetValue.parameters) {
                if (instance->listeningOnlyParam(paramId))
                    continue;
                bool known = false;
                for (std::int32_t i = 0; i < instance->paramCount(); ++i)
                    if (const auto *d = instance->paramAt(i);
                        d && d->id == paramId && !d->missing && (d->automatable || d->configurable)) {
                        known = true;
                        break;
                    }
                if (!known || !std::isfinite(normalized) || normalized < 0 || normalized > 1) {
                    error_ = "The preset contains an unsupported parameter or value.";
                    return 0;
                }
            }
            const auto roles = instance->stateRoles();
            for (const auto &[role, bytes] : presetValue.state) {
                if (bytes.empty() || std::ranges::find(roles, role) == roles.end()) {
                    error_ = "The preset contains an unsupported or empty state stream.";
                    return 0;
                }
            }
        }
    } else if (matchingBuiltin) {
        if (const auto probe = prepareBuiltinReplacement(*store_, presetValue.device.uid, target.id, retainedDeviceId());
            !probe.ok) {
            error_ = probe.error;
            return 0;
        }
        if (initial->device.format != "internal") {
            // Capturing the outgoing editor can commit its state and discard Redo.
            try {
                for (const auto &[role, bytes] : presetValue.state)
                    if (role.starts_with("sample:"))
                        validatePresetSample(presetValue.device.uid, role, bytes, engineRate_);
            } catch (const std::exception &e) {
                error_ = e.what();
                return 0;
            }
        }
    } else if (matchingInstalled) {
        if (const auto probe = preparePluginReplacement(*store_, *installed, target.id, retainedDeviceId());
            !probe.ok) {
            error_ = probe.error;
            return 0;
        }
    }
    const auto identity = hotSwapTargetAfterCapture(target);
    if (!identity)
        return 0;
    PreparedBuiltinInsert prepared;
    const bool inPlace = identity->device == presetValue.device;
    if (inPlace) {
        prepared.ok = true;
        prepared.deviceId = target.id;
        prepared.chainId = target.chain;
        prepared.options.expectHead.emplace(OpJournal(*store_).headSeq());
    } else if (matchingBuiltin) {
        prepared = prepareBuiltinReplacement(*store_, presetValue.device.uid, target.id, retainedDeviceId());
    } else if (matchingInstalled) {
        prepared = preparePluginReplacement(*store_, *installed, target.id, retainedDeviceId());
    } else {
        error_ = "The exact plug-in for this preset is unavailable.";
        return 0;
    }
    return finishDevicePreset(std::move(prepared), std::move(presetValue), inPlace ? PresetLoad::InPlace : PresetLoad::Insert);
}

// The parameter list is applied after the state. Convert its copies of old
// positions with the same device code as playback, keeping explicit overrides.
static void migratePresetPositions(SQLite::Database &db, const PreparedBuiltinInsert &prepared,
                                   preset::Preset &values) {
    const auto &uid = values.device.uid;
    const auto state = values.state.find("state");
    if (values.device.format != "internal" || values.parameters.empty() || state == values.state.end())
        return;
    const bool mapping = uid == "org.adidaw.builtin.echo" || uid == "org.adidaw.builtin.shifter" ||
                         uid == "org.adidaw.builtin.redux";
    if (!mapping && uid != "org.adidaw.builtin.reverb" && uid != "org.adidaw.builtin.auto-filter") return;
    const auto *info = findBuiltin(uid);
    if (!info || !info->available) return;
    const auto saved = json_reader::fromCbor(state->second);
    if (saved.value(mapping ? "mappingVersion" : "parameterVersion", 1) >= 2) return;
    const auto &positions = saved.at("params");

    rows::PluginRef target;
    target.format = "internal";
    target.uid = uid;
    target.name = info->name;
    target.version = info->parameterVersion;
    if (!mapping) {
        // In-place loads retain the song's version. A new registration in
        // this transaction (possibly a rack child) is not yet in the table.
        SQLite::Statement ref(db, "SELECT version FROM plugin_refs WHERE format='internal' "
                                  "AND uid=? AND shell_id IS NULL");
        ref.bind(1, uid);
        if (ref.executeStep()) target.version = ref.getColumn(0).getString();
        for (const auto &op : prepared.requests) {
            if (op.opType != "pluginRef.register") continue;
            const auto &row = op.payload.at("row");
            if (row.at("format").get<std::string>() == target.format && row.at("uid").get<std::string>() == uid)
                target.version = row.value("version", std::string{});
        }
    }
    engine::DeviceRequest request;
    request.ref = &target;
    std::string error;
    auto instance = device::makeBuiltinDevice(request, error);
    std::vector<std::uint8_t> bytes(state->second.size());
    std::transform(state->second.begin(), state->second.end(), bytes.begin(),
                   [](std::byte v) { return std::to_integer<std::uint8_t>(v); });
    if (!instance || !instance->loadState("state", bytes))
        throw std::runtime_error("The built-in preset state could not be migrated.");
    // A float in the device state can be half an ulp away from its stored double.
    for (auto &[id, position] : values.parameters) {
        // Type has its own ten-choice conversion below, including parameter-only presets.
        if (uid == "org.adidaw.builtin.auto-filter" && id != "2") continue;
        const auto old = positions.find(id);
        if (position >= 0 && position <= 1 && old != positions.end() && old->is_number() && instance->findParam(id) &&
            std::abs(position - old->get<double>()) <= 6.e-8)
            position = instance->getParam(id).normalized;
    }
}

void ProjectDocument::appendDevicePreset(PreparedBuiltinInsert &prepared, preset::Preset &presetValue,
                                         bool inPlace, OpTransactionInputs &inputs) {
    const auto device = prepared.deviceId;
    auto add = [&](const char *type, Payload value) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(value);
        request.targetKind = "device";
        request.targetId = device;
        prepared.requests.push_back(std::move(request));
    };
    const auto addState = [&](const std::string &role, std::vector<std::byte> bytes) {
        std::string hint = "adi.device-preset";
        if (presetValue.device.format == "internal" && role.starts_with("sample:")) {
            validatePresetSample(presetValue.device.uid, role, bytes, engineRate_);
            hint = device::kPresetSampleStateHint;
        }
        const auto hash = media::blake3Bytes(bytes);
        if (!hash)
            throw std::runtime_error("The preset state could not be read.");
        add("device.loadState", {{"dev", device}, {"role", role}, {"hash", hash.hex}, {"hint", hint}});
        if (std::ranges::none_of(inputs.stateBlobs, [&](const auto &blob) { return blob.hash == hash.hex; }))
            inputs.stateBlobs.push_back({hash.hex, std::move(bytes)});
    };
    const bool filter = presetValue.device.format == "internal" &&
                        presetValue.device.uid == "org.adidaw.builtin.auto-filter";
    const auto addParam = [&](const std::string &id, Payload value) {
        Payload payload{{"dev", device}, {"param", id}, {"norm", std::move(value)}};
        if (filter && id == "1" && !payload.at("norm").is_null())
            payload["real"] = std::round(payload.at("norm").get<double>() * 10);
        add("device.setParam", std::move(payload));
    };
    if (inPlace) {
        // Old mix presets can carry audition controls absent from today's baseline.
        if (const auto *instance = session_.instanceFor(device))
            std::erase_if(presetValue.parameters, [&](const auto &entry) {
                return instance->listeningOnlyParam(entry.first);
            });
        auto baseline = parameterOps_.readDevicePresetState(device, error_);
        if (!baseline)
            throw std::runtime_error(error_);
        auto &db = store_->db();
        const auto deviceRow = adi::detail::captureRow(db, "devices", "id", device);
        if (!deviceRow || deviceRow->at("chain_id").get<std::int64_t>() != prepared.chainId)
            throw std::runtime_error("The Hot-Swap device is no longer in that chain.");
        const auto ref = deviceRow->at("plugin_ref_id").get<std::int64_t>();
        const auto refRow = adi::detail::captureRow(db, "plugin_refs", "id", ref);
        const auto shell = presetValue.device.shellId ? Payload(*presetValue.device.shellId) : Payload(nullptr);
        if (!refRow || refRow->at("format").get_ref<const std::string &>() != presetValue.device.format ||
            refRow->at("uid").get_ref<const std::string &>() != presetValue.device.uid || refRow->at("shell_id") != shell)
            throw std::runtime_error("The Hot-Swap device no longer matches the preset.");
        inputs.rowGuards.push_back({"devices", {{"id", device}}, deviceRow});
        inputs.rowGuards.push_back({"plugin_refs", {{"id", ref}}, refRow});
        const auto readRows = [&](const char *sql, const char *table, const char *key) {
            OpRowSetGuard guard{table, {{"device_id", device}}, {}};
            std::set<std::string> recorded;
            SQLite::Statement rows(db, sql);
            rows.bind(1, device);
            while (rows.executeStep()) {
                auto row = adi::detail::captureQueryRow(rows);
                recorded.insert(row.at(key).get<std::string>());
                guard.expectedRows.push_back(std::move(row));
            }
            inputs.rowSetGuards.push_back(std::move(guard));
            return recorded;
        };
        const auto recordedParams = readRows("SELECT * FROM plugin_params WHERE device_id=? ORDER BY param_id",
                                             "plugin_params", "param_id");
        const auto recordedStates = readRows("SELECT * FROM plugin_state WHERE device_id=? ORDER BY stream_role",
                                             "plugin_state", "stream_role");
        for (const auto &[id, normalized] : presetValue.parameters)
            if (!baseline->parameters.contains(id) || !std::isfinite(normalized) || normalized < 0 || normalized > 1)
                throw std::runtime_error("The preset contains an unsupported parameter or value.");
        if (!presetValue.state.empty()) {
            for (const auto &id : recordedParams)
                if (!presetValue.parameters.contains(id))
                    addParam(id, nullptr);
        }
        for (const auto &[id, oldValue] : baseline->parameters) {
            if (recordedParams.contains(id) || (presetValue.state.empty() && !presetValue.parameters.contains(id)))
                continue;
            addParam(id, oldValue);
            // On Undo, restore the old value after restoring opaque state, then remove the
            // temporary parameter row. A null replay only acknowledges that a row is absent.
            if (!presetValue.state.empty())
                addParam(id, nullptr);
        }
        for (const auto &[role, bytes] : presetValue.state) {
            const auto old = baseline->state.find(role);
            if (old == baseline->state.end() || bytes.empty())
                throw std::runtime_error("The preset contains an unsupported or empty state stream.");
            if (!recordedStates.contains(role))
                addState(role, std::move(old->second));
        }
    }
    migratePresetPositions(store_->db(), prepared, presetValue);
    // device.setParam follows loadState. Convert the preset's explicit Channel as well,
    // before moving the state bytes. A first registration is still pending in this batch.
    if (presetValue.device.format == "internal" && presetValue.device.uid == "org.adidaw.builtin.utility") {
        if (auto channel = presetValue.parameters.find("3"); channel != presetValue.parameters.end()) {
            bool fromLegacy = true;
            if (const auto state = presetValue.state.find("state"); state != presetValue.state.end()) {
                fromLegacy = json_reader::fromCbor(state->second).value("parameterVersion", 1) == 1;
            }
            SQLite::Statement ref(store_->db(), "SELECT id FROM plugin_refs WHERE format='internal' "
                                                "AND uid='org.adidaw.builtin.utility' AND shell_id IS NULL "
                                                "AND version IN ('','1')");
            // The ref can be upgraded in this very edit, before the preset's
            // explicit Channel is written. SQLite still shows the old order.
            const bool toLegacy = ref.executeStep() && !std::ranges::any_of(prepared.requests, [&](const auto &request) {
                return request.opType == "pluginRef.register" && request.targetId == ref.getColumn(0).getInt64();
            });
            if (fromLegacy != toLegacy)
                channel->second = device::builtin_values::convertUtilityChannel(channel->second, toLegacy);
        }
    }
    // SC-480. An old preset can carry normalized values without a state
    // stream. The new declaration is present in a full eleven-choice preset.
    if (filter && presetValue.parameters.contains("1") && !preset::hasFilterLowCut(presetValue)) {
        auto& choice = presetValue.parameters.at("1");
        choice = std::round(choice * 9) / 10;
    }
    for (auto &[role, bytes] : presetValue.state)
        addState(role, std::move(bytes));
    for (const auto &[param, normalized] : presetValue.parameters)
        addParam(param, normalized);
    if (presetValue.infoText && store_->db().tableExists("object_info"))
        add("info.setText", {{"kind", "device"}, {"id", device}, {"text", *presetValue.infoText}});
    if (presetValue.mpeZone && store_->db().tableExists("device_mpe_zones"))
        add("device.setMpeZone", {{"dev", device}, {"mpeZone", presetValue.mpeZone->upper ? "upper" : "lower"},
                                  {"mpeMembers", presetValue.mpeZone->memberCount}});
    else if (inPlace && store_->db().tableExists("device_mpe_zones")) {
        // SC-406: a preset with no stored zone means the default lower/15.
        SQLite::Statement zone(store_->db(), "SELECT 1 FROM device_mpe_zones WHERE device_id=?");
        zone.bind(1, device);
        if (zone.executeStep())
            add("device.setMpeZone", {{"dev", device}});
    }
    const bool supportsAxes = store_->db().tableExists("device_panel_axes");
    const bool hasAxes = supportsAxes && presetValue.axes != panel::Axes{};
    if (presetValue.panel || hasAxes) {
        // setPanel requires the full control list. A preset with only axes
        // must respect the panel already configured on the target.
        Payload panelEdit{{"dev", device}, {"params", nullptr}};
        if (presetValue.panel) panelEdit["params"] = *presetValue.panel;
        else if (inPlace) {
            const auto &panels = session_.model().devicePanels;
            const auto current = std::find_if(panels.begin(), panels.end(), [&](const auto &row) {
                return row.deviceId == device;
            });
            if (current != panels.end()) {
                panelEdit["params"] = current->params;
                for (auto &axis : presetValue.axes)
                    if (std::ranges::find(current->params, axis) == current->params.end()) axis.clear();
            }
        }
        // Omitting axes lets the op prune existing choices against the new panel.
        if (hasAxes) panelEdit["axes"] = panel::encodeAxes(presetValue.axes);
        add("device.setPanel", std::move(panelEdit));
    }
    add("device.setPreset", {{"dev", device}, {"preset", presetValue.name}});
}

std::int64_t ProjectDocument::finishDevicePreset(PreparedBuiltinInsert prepared, preset::Preset presetValue,
                                                 PresetLoad load,
                                                 std::vector<std::pair<std::int64_t, preset::Preset>> children) {
    try {
        if (!prepared.ok)
            throw std::runtime_error(prepared.error);
        const bool inPlace = load == PresetLoad::InPlace;
        if (!inPlace && prepared.sourceFile != deviceCopyIdentity())
            throw std::runtime_error("The project changed while preparing the device preset.");
        const std::string label = load == PresetLoad::Default ? prepared.requests.front().label
                                  : load == PresetLoad::Chain ? "Load Chain Preset"
                                  : inPlace ? "Hot-Swap Device Preset" : "Load Device Preset";
        if (prepared.newTrack)
            prepared.requests.front().selBefore = sessionState_.advisory();

        const auto device = prepared.deviceId;
        const auto source = appliedSource(*store_);
        OpTransactionInputs inputs;
        if (load == PresetLoad::Chain) {
            for (auto &[id, values] : children) {
                prepared.deviceId = id;
                appendDevicePreset(prepared, values, false, inputs);
            }
            prepared.deviceId = device;
        } else {
            appendDevicePreset(prepared, presetValue, inPlace, inputs);
        }
        for (auto &request : prepared.requests)
            request.label = label;

        const auto result = ops_.commitPrepared(prepared.requests, [&](Store &store, Actor) {
            return OpJournal(store).commitCaptured(prepared.requests, source, prepared.options, inputs);
        }, &prepared.options);
        error_ = result.error;
        if (!result || !synchronise())
            return 0;
        if (inPlace) {
            const auto applied = parameterOps_.retryApplied(captureNowMs());
            if (applied.state == engine::AppliedDeliveryState::Refused || applied.state == engine::AppliedDeliveryState::Invalidated) {
                error_ = "The preset was recorded, but could not be delivered to the device. " + applied.error;
                return 0;
            }
        }
        publishDeviceEdit(prepared.newTrack);
        return device;
    } catch (const std::exception &e) {
        error_ = e.what();
        return 0;
    }
}

bool ProjectDocument::saveTrackDefault(std::int64_t track) {
    if (!landHeldEdits() || !synchronise()) return false;
    error_.clear();
    try {
        auto &db = store_->db();
        SQLite::Statement kind(db, "SELECT kind FROM tracks WHERE id=?");
        kind.bind(1, track);
        if (!kind.executeStep()) throw std::runtime_error("The track is gone.");
        const auto type = kind.getColumn(0).getString();
        const bool midi = type == "midi" || type == "instrument";
        if (!midi && type != "audio") throw std::runtime_error("Choose an audio or MIDI track.");
        // Capture the live devices in chain order. No clips, automation, sends
        // or project-local routing identities enter a default (SC-281).
        const auto source = appliedSource(*store_);
        const auto sequence = source.sequence();
        const auto publication = feed_.current();
        preset::TrackDefault chain;
        SQLite::Statement devices(db, "SELECT d.id,d.name,d.enabled,d.is_rack FROM device_chains c JOIN devices d ON d.chain_id=c.id "
                                      "WHERE c.track_id=? AND c.parent_device_id IS NULL ORDER BY c.ord,c.id,d.ord,d.id");
        devices.bind(1, track);
        while (devices.executeStep()) {
            const auto id = devices.getColumn(0).getInt64();
            const auto panel = std::find_if(publication->begin(), publication->end(),
                                            [id](const auto &row) { return row.id == id; });
            if (panel == publication->end())
                throw std::runtime_error("A device on this track is unavailable.");
            if (devices.getColumn(3).getInt() != 0) {
                chain.push_back({captureRackPreset(id, std::nullopt), devices.getColumn(2).getInt() != 0});
                continue;
            }
            auto captured = captureDevicePreset(*panel);
            if (!captured) return false;
            captured->name = devices.getColumn(1).getString();
            if (captured->name.empty()) captured->name = captured->deviceName;
            chain.push_back({std::move(*captured), devices.getColumn(2).getInt() != 0});
        }
        if (!source.alive() || source.sequence() != sequence || !source.sameConnection(appliedSource(*store_)))
            throw std::runtime_error("The track changed while saving its default.");
        preset::writeTrackDefault(devicePresetLibrary ? devicePresetLibrary() : std::filesystem::path{}, midi, chain);
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

SubmitResult ProjectDocument::submitNewTrack(std::vector<OpRequest> requests) {
    try {
        if (requests.empty() || requests.front().opType != "track.create")
            throw std::runtime_error("Choose a track to insert.");
        const bool midi = requests.front().payload.at("kind") == "midi";
        std::optional<preset::TrackDefault> chain;
        for (const auto &root : defaultRoots())
            if ((chain = preset::readTrackDefault(root, midi))) break;
        if (!chain || chain->empty()) return ops_.submit(std::move(requests));

        const auto source = appliedSource(*store_);
        const auto label = requests.front().label;
        auto load = preset::prepareTrackDefault(*store_, std::move(requests), *chain, retainedDeviceId(),
                                                resolvePresetPlugin, device::mixFunctionAvailability);
        auto &prepared = load.insert;
        OpTransactionInputs inputs;
        for (auto &[id, values] : load.settings) {
            prepared.deviceId = id;
            appendDevicePreset(prepared, values, false, inputs);
        }
        for (auto &request : prepared.requests) request.label = label;
        return ops_.commitPrepared(prepared.requests, [&](Store &store, Actor) {
            return OpJournal(store).commitCaptured(prepared.requests, source, prepared.options, inputs);
        });
    } catch (const std::exception &e) {
        SubmitResult refused;
        refused.error = std::string("The track default could not be loaded. ") + e.what();
        return refused;
    }
}

std::vector<std::filesystem::path> ProjectDocument::defaultRoots() const {
    // A Defaults folder in the song's own folder comes first, then the User Library's (SC-668, as Live).
    std::filesystem::path songFolder;
    try {
        songFolder = media::projectFolder(*store_);
    } catch (const std::exception &) {
        // A song kept only in memory has no folder of its own.
    }
    return {songFolder, devicePresetLibrary ? devicePresetLibrary() : std::filesystem::path{}};
}

bool ProjectDocument::finishInsert(PreparedBuiltinInsert prepared, const preset::Identity &identity) {
    if (!prepared.ok) {
        error_ = prepared.error.empty() ? "The device could not be loaded." : prepared.error;
        return false;
    }
    try {
        for (const auto &root : defaultRoots())
            if (prepared.referenceId && !root.empty())
                if (auto saved = preset::readDefault(root, identity)) {
                    // Earlier plug-in defaults also contain a patch. Only restore the configured controls.
                    if (identity.format != "internal") {
                        saved->parameters.clear();
                        saved->state.clear();
                    }
                    return finishDevicePreset(std::move(prepared), std::move(*saved), PresetLoad::Default) != 0;
                }
    } catch (const std::exception &e) {
        error_ = std::string("The default device preset could not be read. ") + e.what();
        return false;
    }
    const auto newTrack = prepared.newTrack;
    if (newTrack)
        prepared.requests.front().selBefore = sessionState_.advisory();
    const auto result = ops_.commitPrepared(std::move(prepared), [](Store &s, PreparedBuiltinInsert &p, Actor actor) {
        return commitBuiltinInsert(s, p, actor);
    });
    error_ = result.error;
    if (!result.ok || !synchronise())
        return false;
    publishDeviceEdit(newTrack);
    return true;
}
void ProjectDocument::publishDeviceEdit(std::optional<std::int64_t> newTrack) {
    feed_.publish(session_, realisedGeneration_);
    if (newTrack) {
        auto selected = sessionState_.selection();
        selected.track = *newTrack;
        selected.toTrack = selected.clip = 0;
        selected.picked.clear();
        selected.pickedClips.clear();
        selected.start = selected.end = selected.insert;
        (void)sessionState_.select(selected, error_);
    }
}
std::vector<DeviceKeyChoice> ProjectDocument::deviceKeyChoices(const DevicePanelData& target) {
    std::vector<DeviceKeyChoice> choices;
    if(!deviceTargetCurrent(target.id,target.runtime,target.instance))return choices;
    auto* instance=session_.instanceFor(target.id);
    const bool keyAvailable=instance && instance->sidechainInputChannels()>0;
    const auto& model=session_.model();
    const rows::Routing* current=nullptr;std::size_t count=0;
    for(const auto& route:model.routing)if(route.kind=="sidechain" && route.dstKind=="device" && route.dstId==target.id){current=&route;++count;}
    if(!keyAvailable && count==0)return choices;
    choices.push_back({{},"post_mixer","None",count==0,view_.generation()});
    if(!keyAvailable)return choices; // recovery only; never fabricate an input
    // Each source named as its track's header shows it (walk-B B13).
    const SnapshotReader shownFrom(view_.current());
    const auto shown=shownFrom.get()?shownTrackNames(shownFrom):std::map<std::int64_t,std::string>{};
    for(const auto& track:model.tracks){
        if(track.kind=="vca")continue;
        const auto named=shown.find(track.id);
        const auto& name=named!=shown.end()?named->second:track.name;
        for(const auto& tap:{"pre_fx","post_fx","post_mixer"})
            choices.push_back({track.id,tap,name,count==1 && current->enabled && current->srcKind=="track" && current->srcId==track.id && current->keyTap==tap});
    }
    for(auto& choice:choices)choice.generation=view_.generation();
    return choices;
}
bool ProjectDocument::setDeviceKeyChoice(const DevicePanelData& target,const DeviceKeyChoice& choice) {
    if(!synchronise())return false;
    if(!choice.generation || choice.generation!=view_.generation()) {
        error_="The project changed while choosing a sidechain. Open the menu again.";return false;
    }
    return setDeviceKey(target,choice.source,choice.tap);
}
bool ProjectDocument::setDeviceKey(const DevicePanelData& target,std::optional<std::int64_t> source,const std::string& tap) {
    if(!deviceTargetCurrent(target.id,target.runtime,target.instance)) {error_="That device changed while choosing its sidechain.";return false;}
    if(!synchronise())return false;
    auto* instance=session_.instanceFor(target.id);
    if(source && (!instance || instance->sidechainInputChannels()<=0)) {error_="That device has no declared auxiliary input.";return false;}
    for(const auto& held:parameterOps_.pendingGestures())if(held.deviceId==target.id){error_="Finish the device edit before changing its sidechain.";return false;}
    auto prepared=prepareDeviceKey(*store_,target.id,source,tap);
    if(!prepared.ok){error_=prepared.error;return false;}
    // Removing edges cannot introduce feedback or an unavailable tap. Keep
    // recovery possible when another stored key is already unavailable.
    if(source && !prepared.requests.empty() && !session_.validateRouting(prepared.candidate,error_)) {
        error_=error_.find("cycle")!=std::string::npos
            ? "That sidechain would feed back into its own source. Choose an earlier tap or another channel."
            : "That sidechain source or input is unavailable. Choose another source or remove the unavailable key.";
        return false;
    }
    const auto result=ops_.commitPrepared(std::move(prepared),[](Store& store,PreparedDeviceKey& p,Actor actor){return commitDeviceKey(store,p,actor);});
    error_=result.error;if(!result.ok || !synchronise())return false;
    feed_.publish(session_,realisedGeneration_);return true;
}
bool ProjectDocument::validateNoSidechainCycle(std::string &error) {
    // No model read or topology probe for songs without device keys.
    SQLite::Statement keys(store_->db(), "SELECT 1 FROM routing WHERE enabled=1 AND kind='sidechain' "
                                        "AND dst_kind='device' LIMIT 1");
    return !keys.executeStep() || session_.validateRouting(rows::readModel(*store_), error, true);
}
bool ProjectDocument::setDeviceKeyGain(const DevicePanelData& target,double gainDb) {
    if(!deviceTargetCurrent(target.id,target.runtime,target.instance)) {
        error_="That device changed while adjusting its sidechain gain.";return false;
    }
    if(!std::isfinite(gainDb)) {error_="Sidechain gain must be finite.";return false;}
    if(!synchronise())return false;
    for(const auto& held:parameterOps_.pendingGestures())
        if(held.deviceId==target.id){error_="Finish the device edit before changing its sidechain.";return false;}
    const auto& routes=session_.model().routing;
    const rows::Routing* active=nullptr;
    for(const auto& route:routes)
        if(route.enabled && route.kind=="sidechain" && route.dstKind=="device" && route.dstId==target.id) {
            active=&route;break;
        }
    if(!active) {error_="Choose a sidechain input before adjusting its gain.";return false;}
    const double clamped=std::clamp(gainDb,-24.0,24.0);
    if(std::abs(active->gainDb-clamped)<1e-6) {error_.clear();return true;}
    OpRequest req;
    req.opType="routing.setGain";
    req.payload={{"id",active->id},{"db",clamped}};
    req.label="Sidechain Gain";
    const auto result=ops_.submit(req);
    error_=result.error;
    if(!result.ok || !synchronise())return false;
    feed_.publish(session_,realisedGeneration_);
    return true;
}
bool ProjectDocument::setDeviceSidechainListen(const DevicePanelData& target,bool listen) {
    if(!deviceTargetCurrent(target.id,target.runtime,target.instance)) {
        error_="That device changed while toggling sidechain listen.";return false;
    }
    if(!synchronise())return false;
    if(!session_.setDeviceSidechainListen(target.id,listen)) {
        error_="Choose a sidechain input before monitoring its key.";return false;
    }
    error_.clear();
    feed_.publish(session_,realisedGeneration_);
    return true;
}

bool ProjectDocument::addMixFunction(mix::Function kind, std::int64_t track) {
    const auto available = device::mixFunctionAvailability(kind);
    if (!available.ready) { error_ = available.reason; return false; }
    auto prepared = mix::prepareFunctionInsert(*store_, kind, track, available.ready, retainedDeviceId());
    if (!prepared.ok) { error_ = prepared.error; return false; }
    const auto result = ops_.commitPrepared(std::move(prepared), [](Store &s, mix::PreparedFunctionEdit &p, Actor a) {
        return mix::commitFunctionEdit(s, p, a);
    });
    error_ = result.error;
    if (!result.ok || !synchronise()) return false;
    feed_.publish(session_, realisedGeneration_); return true;
}
bool ProjectDocument::moveMixFunction(const DevicePanelData &expected, std::int64_t track,
                                       std::optional<std::int64_t> before) {
    if (!deviceTargetCurrent(expected.id, expected.runtime, expected.instance)) {
        error_ = "That function changed before it could be moved."; return false;
    }
    auto prepared = mix::prepareFunctionMove(*store_, expected.id, track, before);
    if (!prepared.ok) { error_ = prepared.error; return false; }
    const auto result = ops_.commitPrepared(std::move(prepared), [](Store &s, mix::PreparedFunctionEdit &p, Actor a) {
        return mix::commitFunctionEdit(s, p, a);
    });
    error_ = result.error;
    if (!result.ok || !synchronise()) return false;
    feed_.publish(session_, realisedGeneration_); return true;
}
namespace {
// SC-304. Keep the source key in the new clip. The extracted chain still translates
// Receive to Play, including any later edits to the notes. A layered sibling must
// retain its hits even when both branches listen to the same key.
template<class Append>
void transferDrumNotes(Store &store, std::int64_t track, std::int64_t rack, std::int64_t chain,
                       std::int64_t destination, const Payload &mapping, Append &&append) {
    // All Notes represents no specific pad. Move the branch alone and
    // leave both Arrangement and Session clips on the original track.
    const auto &receive = mapping.at("receive_note");
    if (receive.is_null()) return;
    auto &db = store.db();
    std::array<bool, 128> shared{};
    SQLite::Statement siblings(db, "SELECT m.receive_note FROM device_chains c LEFT JOIN rack_drum_chains m "
                                   "ON c.id=m.chain_id WHERE c.parent_device_id=? AND c.id<>? AND coalesce(m.is_return,0)=0");
    siblings.bind(1, rack);
    siblings.bind(2, chain);
    while (siblings.executeStep()) {
        if (siblings.getColumn(0).isNull()) shared.fill(true);
        else shared.at(static_cast<std::size_t>(siblings.getColumn(0).getInt())) = true;
    }
    OpContext context{store, db};
    clip_edit::CopyIds ids(db);
    SQLite::Statement clips(db, "SELECT id FROM clips WHERE track_id=? AND kind='midi' AND lane_id IS NULL ORDER BY id");
    clips.bind(1, track);
    while (clips.executeStep()) {
        const auto clip = clips.getColumn(0).getInt64();
        const auto snapshot = notes::captureNotes(store, clip);
        if (!snapshot.ok) throw std::runtime_error(snapshot.error);
        if (!snapshot.hasStream()) continue;
        std::set<std::uint64_t> moved;
        const auto &baseline = notes::detail::SnapshotAccess::get(snapshot)->baseline;
        notes::detail::Stream selected{baseline.header, {}, baseline.trailer};
        notes::Diff diff;
        std::string error;
        for (const auto &record : snapshot.records()) {
            const auto value = notes::values(record, error);
            if (!value) throw std::runtime_error(error);
            if (receive != value->key) continue;
            moved.insert(value->id);
            selected.records.push_back(record);
            if (!shared.at(static_cast<std::size_t>(value->key))) diff.removed.push_back(record);
        }
        if (moved.empty()) continue;
        auto image = clip_edit::captureImage(context, clip);
        auto &children = image.at("children");
        // Envelopes targeting the old track or its devices do not belong to the new clip.
        for (const auto *table : {"automation_data", "automation_segment_ranges"})
            if (children.contains(table)) children[table].clear();
        bool found = false;
        for (auto &row : children.at("event_streams")) {
            if (row.at("id") != *snapshot.streamId()) continue;
            const auto encoded = notes::detail::encodeNotes(selected, error);
            if (!encoded) throw std::runtime_error(error);
            const auto *first = reinterpret_cast<const std::uint8_t *>(encoded->data());
            row["data"] = Payload::binary(std::vector<std::uint8_t>(first, first + encoded->size()));
            found = true;
        }
        if (!found) throw std::runtime_error("The drum notes changed during extraction.");
        for (const auto *table : {"note_expression", "note_variations"}) {
            if (!children.contains(table)) continue;
            auto &rows = children.at(table);
            rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto &row) {
                return !moved.contains(notes::detail::expressionNoteId(adi::detail::signedInteger(row.at("note_id"))));
            }), rows.end());
        }
        const auto next = ids.next("clips");
        auto copy = clip_edit::cloneImage(image, next, ids);
        copy["row"]["track_id"] = destination;
        copy["row"]["alias_of"] = nullptr;
        edit::RowEdits plan(db);
        clip_edit::createImage(plan, copy);
        append("clip.duplicate", {{"id", next}, {"changes", plan.changes()}});
        if (db.tableExists("clip_slots")) {
            SQLite::Statement slot(db, "SELECT scene_id,has_stop FROM clip_slots WHERE track_id=? AND clip_id=?");
            slot.bind(1, track);
            slot.bind(2, clip);
            if (slot.executeStep()) {
                const auto scene = slot.getColumn(0).getInt64();
                append("session.setSlotClip", {{"track", destination}, {"scene", scene}, {"clip", next}});
                if (slot.getColumn(1).getInt() == 0)
                    append("session.setStopButton", {{"track", destination}, {"scene", scene}, {"on", false}});
                if (const auto launch = adi::detail::captureRow(db, "clip_launch", "clip_id", clip))
                    session_copy::appendLaunchSettings(*launch, next, append);
            }
        }
        if (!diff.removed.empty()) {
            auto edit = notes::prepareDiff(snapshot, diff);
            if (!edit.ok) throw std::runtime_error(edit.error);
            for (auto &request : edit.requests) append(request.opType.c_str(), std::move(request.payload));
        }
    }
}
} // namespace

std::int64_t ProjectDocument::extractRackChain(std::int64_t track, std::int64_t rack, std::int64_t chain,
                                                bool fromMixer, const RecordingDefaults *defaults) {
    if (refuseDuringExport()) return 0;
    try {
        if (store_->readOnly()) throw std::runtime_error("The project is read-only.");
        const auto source = appliedSource(*store_);
        std::vector<OpRequest> requests;
        OpTransactionInputs inputs;
        CommitOptions options;
        std::int64_t destination = 0;
        {
            auto &db = store_->db();
            SQLite::Transaction read(db, SQLite::TransactionBehavior::DEFERRED);
            options.expectHead.emplace(OpJournal(*store_).headSeq());
            const auto snapshot = engine::SnapshotBuilder::fromStore(*store_, {}, false);
            const auto *owner = snapshot->findTrack(track);
            if (!owner || adi::detail::deviceChainOwner(db, chain) != track)
                throw std::runtime_error("The dragged chain changed tracks.");
            requireEditableDeviceTrack(db, track);
            const auto branch = std::find_if(owner->rackChains.begin(), owner->rackChains.end(), [&](const auto &node) {
                return node.rack == rack && node.id == chain;
            });
            if (branch == owner->rackChains.end() || (fromMixer && !branch->inMixer))
                throw std::runtime_error("The dragged rack chain is no longer available.");
            const auto rackRow = adi::detail::captureRow(db, "devices", "id", rack);
            if (!rackRow) throw std::runtime_error("The dragged rack disappeared.");
            const auto &kind = rackRow->at("rack_kind");
            std::optional<Payload> mapping;
            if (kind == "drum") {
                if (db.tableExists("rack_drum_chains"))
                    mapping = adi::detail::captureRow(db, "rack_drum_chains", "chain_id", chain);
                if (!mapping) throw std::runtime_error("This drum chain has no Receive mapping.");
                inputs.rowGuards.push_back({"rack_drum_chains", {{"chain_id", chain}}, mapping});
            }
            const bool isReturn = mapping && mapping->at("is_return") == 1;
            const auto devices = adi::detail::deviceChainOrder(db, chain);
            const bool midi = kind == "instrument" || kind == "midi_effect" || kind == "drum" ||
                              (kind.is_null() && (branch->inMixer || std::any_of(devices.begin(), devices.end(),
                                  [](const auto &d) { return d.role != adi::detail::DeviceRole::AudioEffect; })));
            RowIds ids(db);
            destination = ids.next("tracks");
            auto target = ids.next("device_chains");
            std::optional<RecordingDefaults> forSong;
            if (defaults) forSong = recordingDefaultsFor(*store_, *defaults);
            auto insertion = isReturn ? insertReturnTrack(snapshot->tracks, 0, destination)
                                      : insertTrack(snapshot->tracks, 0, midi, forSong ? &*forSong : nullptr, destination);
            if (insertion.ops.empty()) throw std::runtime_error(insertion.refusal);
            requests = std::move(insertion.ops);
            const auto label = fromMixer && mapping && !isReturn ? "Insert Device and Track" : "Extract Chain";
            for (auto &op : requests) op.label = label;
            requests.front().selBefore = sessionState_.advisory();
            if (!branch->name.empty()) requests.front().payload["name"] = branch->name;
            const auto append = [&](const char *type, Payload payload) {
                requests.push_back(track_edits_detail::op(type, std::move(payload), label));
            };
            append("chain.create", {{"id", target}, {"track", destination}, {"name", "Devices"}});
            if (mapping && !isReturn) {
                const auto kit = ids.next("devices");
                append("device.insert", {{"id", kit}, {"chain", target}, {"name", rackRow->at("name")},
                                         {"rack", true}, {"rackKind", "drum"}});
                target = ids.next("device_chains");
                append("chain.create", {{"id", target}, {"device", kit}, {"name", branch->name},
                                        {"drum", {{"receive", mapping->at("receive_note")}, {"play", mapping->at("play_note")},
                                                  {"choke", mapping->at("choke_group")}}}});
                if (fromMixer) transferDrumNotes(*store_, track, rack, chain, destination, *mapping, append);
            }
            // Keep the device IDs, their live instances, state and any nested racks. The inverse
            // recreates the empty source branch before moving the original devices back.
            for (const auto &device : devices)
                append("device.move", {{"id", device.id}, {"chain", target}, {"ord", device.ord}});
            if (branch->muted) append("track.setMute", {{"id", destination}, {"muted", true}});
            if (branch->soloed) append("track.setSolo", {{"id", destination}, {"soloed", true}});
            if (branch->volumeDb != 0.) append("mixer.setVolume", {{"id", destination}, {"db", branch->volumeDb}});
            if (branch->pan != 0.) append("mixer.setPan", {{"id", destination}, {"pan", branch->pan}});
            append("chain.delete", {{"id", chain}});
            inputs.rowGuards.push_back({"devices", {{"id", rack}}, rackRow});
            inputs.rowGuards.push_back({"device_chains", {{"id", chain}},
                                        adi::detail::captureRow(db, "device_chains", "id", chain)});
            if (branch->mixAvailable)
                inputs.rowGuards.push_back({"rack_chain_mix", {{"chain_id", chain}},
                                            adi::detail::captureRow(db, "rack_chain_mix", "chain_id", chain)});
            const Payload selector{{"chain_id", chain}};
            inputs.rowSetGuards.push_back({"devices", selector,
                                           adi::detail::captureGuardRows(*store_, "devices", selector)});
        }
        const auto result = ops_.commitPrepared(requests, [&](Store &store, Actor) {
            return OpJournal(store).commitCaptured(requests, source, options, inputs);
        }, &options);
        error_ = result.error;
        if (!result.ok || !synchronise()) return 0;
        feed_.publish(session_, realisedGeneration_);
        return destination;
    } catch (const std::exception &e) {
        error_ = e.what();
        return 0;
    }
}
bool ProjectDocument::moveDevice(const DevicePanelData &expected, std::int64_t track,
                                 std::optional<std::int64_t> before) {
    return moveDevices(std::span<const DevicePanelData>(&expected, 1), track, before);
}
bool ProjectDocument::moveDevices(std::span<const DevicePanelData> selected, std::int64_t track,
                                  std::optional<std::int64_t> before) {
    PreparedDeviceMove prepared;
    try {
        auto &db = store_->db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        const auto sources = deviceRange(selected, true);
        if (selected.size() > 1 && std::any_of(selected.begin(), selected.end(), [](const auto &device) {
                return mix::functionForReference(device.format, device.uid) != nullptr;
            }))
            throw std::runtime_error("Move Mix View functions from their own controls.");
        prepared = prepareDeviceMove(*store_, sources, track, before);
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
    if (!prepared.ok) {
        error_ = prepared.error;
        return false;
    }
    if (prepared.requests.empty()) {
        error_.clear();
        return true;
    }
    const auto result = ops_.commitPrepared(std::move(prepared), [](Store &store, PreparedDeviceMove &move, Actor actor) {
        return commitDeviceMove(store, move, actor);
    });
    error_ = result.error;
    if (!result.ok || !synchronise())
        return false;
    feed_.publish(session_, realisedGeneration_);
    return true;
}
namespace {
// Commits a prepared sample batch and hands each new state to the live device, as the engine's
// contract asks (ENGINE-SAMPLE-SLOTS.md): forward payloads after the commit.
std::vector<Payload> loadStates(const PreparedSampleAssignment &prepared) {
    std::vector<Payload> out;
    for (const auto &r : prepared.requests)
        if (r.opType == "device.loadState")
            out.push_back(r.payload);
    return out;
}
// Keep the destination chain as the single pad facing the Drum Rack. Move the
// devices themselves so a layer keeps its instrument, effects and live state.
void layerDrumPads(Store &store, std::int64_t track, std::int64_t rack, int from, int to,
                   std::int64_t retained, std::vector<OpRequest> &requests, OpTransactionInputs &inputs) {
    const auto snapshot = engine::SnapshotBuilder::fromStore(store, {}, false);
    const auto *owner = snapshot->findTrack(track);
    if (!owner) throw std::runtime_error("The drum track disappeared.");
    std::vector<const engine::RackChainNode *> layers;
    const engine::RackChainNode *source = nullptr, *destination = nullptr;
    for (const auto &node : owner->rackChains) {
        if (node.rack!=rack || !node.drum || node.drum->isReturn) continue;
        if (node.drum->receive==from) {
            if (!source && node.hasDevices) source = &node;
        } else if (node.drum->receive==to) {
            if (!destination) destination = &node;
        } else continue;
        layers.push_back(&node);
    }
    if (!source) throw std::runtime_error("The dragged pad is empty.");
    auto &db = store.db();
    RowIds ids(db);
    ids.reserve("devices",retained);
    const auto nested = ids.next("devices");
    const auto append = [&](const char *type, Payload payload) {
        requests.push_back(track_edits_detail::op(type, std::move(payload), "Layer Drum Pads"));
    };
    if (!destination) {
        destination = source;
        Payload mapping{{"id",source->id},{"receive",to}};
        if (source->drum->play) mapping["play"] = *source->drum->play;
        if (source->drum->choke) mapping["choke"] = *source->drum->choke;
        append("chain.setDrum",std::move(mapping));
    }
    append("device.insert",{{"id",nested},{"chain",destination->id},{"ord",0},
                            {"name","Instrument Rack"},{"rack",true},{"rackKind","instrument"}});
    std::int64_t order = 0;
    for (const auto *node : layers) {
        const auto id = node->id;
        inputs.rowGuards.push_back({"device_chains", {{"id",id}}, adi::detail::captureRow(db,"device_chains","id",id)});
        inputs.rowGuards.push_back({"rack_drum_chains", {{"chain_id",id}},
                                    adi::detail::captureRow(db,"rack_drum_chains","chain_id",id)});
        if (node->mixAvailable)
            inputs.rowGuards.push_back({"rack_chain_mix", {{"chain_id",id}},
                                        adi::detail::captureRow(db,"rack_chain_mix","chain_id",id)});
        const Payload selector{{"chain_id",id}};
        inputs.rowSetGuards.push_back({"devices",selector,adi::detail::captureGuardRows(store,"devices",selector)});
        const auto branch = ids.next("device_chains");
        append("chain.create",{{"id",branch},{"device",nested},{"ord",order++},{"name",node->name},
                               {"muted",node->muted},{"soloed",node->soloed}});
        if (node->volumeDb!=0.) append("chain.setVolume",{{"id",branch},{"db",node->volumeDb}});
        if (node->pan!=0.) append("chain.setPan",{{"id",branch},{"pan",node->pan}});
        for (const auto &device : adi::detail::deviceChainOrder(db,id))
            append("device.move",{{"id",device.id},{"chain",branch},{"ord",device.ord}});
        if (node!=destination) {
            append("chain.delete",{{"id",id}});
            continue;
        }
        // Apply the individual mix once, inside the Instrument Rack.
        if (node->muted) append("chain.setMute",{{"id",id},{"muted",false}});
        if (node->soloed) append("chain.setSolo",{{"id",id},{"soloed",false}});
        if (node->volumeDb!=0.) append("chain.setVolume",{{"id",id},{"db",0.}});
        if (node->pan!=0.) append("chain.setPan",{{"id",id},{"pan",0.}});
    }
}
} // namespace
bool ProjectDocument::swapDrumPads(std::int64_t track, std::int64_t rack, int from, int to, bool layer) {
    if (refuseDuringExport()) return false;
    try {
        if (from < 0 || from > 127 || to < 0 || to > 127 || from == to)
            throw std::runtime_error("Choose two different drum pads.");
        const auto source = appliedSource(*store_);
        std::vector<OpRequest> requests;
        OpTransactionInputs inputs;
        CommitOptions options;
        {
            auto &db = store_->db();
            SQLite::Transaction read(db, SQLite::TransactionBehavior::DEFERRED);
            options.expectHead.emplace(OpJournal(*store_).headSeq());
            requireEditableDeviceTrack(db, track);
            const auto owner = adi::detail::captureRow(db, "devices", "id", rack);
            if (!owner || owner->at("is_rack") != 1 || owner->at("rack_kind") != "drum" ||
                adi::detail::deviceChainOwner(db, adi::detail::signedInteger(owner->at("chain_id"))) != track)
                throw std::runtime_error("The selected Drum Rack changed.");
            inputs.rowGuards.push_back({"devices", {{"id",rack}}, owner});
            if (layer) {
                layerDrumPads(*store_,track,rack,from,to,retainedDeviceId(),requests,inputs);
            } else {
                SQLite::Statement rows(db, "SELECT m.chain_id,m.receive_note,m.play_note,m.choke_group "
                                            "FROM rack_drum_chains m JOIN device_chains c ON c.id=m.chain_id "
                                            "WHERE c.parent_device_id=? AND m.receive_note IN (?,?) AND m.is_return=0 "
                                            "ORDER BY c.ord,c.id");
                rows.bind(1, rack);
                rows.bind(2, from);
                rows.bind(3, to);
                bool hasSource = false;
                while (rows.executeStep()) {
                    const auto id = rows.getColumn(0).getInt64();
                    const bool picked = rows.getColumn(1).getInt() == from;
                    hasSource = hasSource || picked;
                    Payload mapping{{"id", id}, {"receive", picked ? to : from}};
                    if (!rows.getColumn(2).isNull()) mapping["play"] = rows.getColumn(2).getInt();
                    if (!rows.getColumn(3).isNull()) mapping["choke"] = rows.getColumn(3).getInt();
                    requests.push_back(track_edits_detail::op("chain.setDrum", std::move(mapping), "Paste Into Drum Pad"));
                    inputs.rowGuards.push_back({"rack_drum_chains", {{"chain_id",id}},
                        adi::detail::captureRow(db, "rack_drum_chains", "chain_id", id)});
                }
                if (!hasSource) throw std::runtime_error("The dragged pad is empty.");
            }
        }
        const auto result = ops_.commitPrepared(requests, [&](Store &store, Actor) {
            return OpJournal(store).commitCaptured(requests, source, options, inputs);
        }, &options);
        error_ = result.error;
        if (!result.ok || !synchronise()) return false;
        feed_.publish(session_, realisedGeneration_);
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

bool ProjectDocument::saveSampleDropDefault(const DevicePanelData &target, bool drumRack) {
    auto values = captureDevicePreset(target);
    if (!values) return false;
    try {
        for (const auto &[role, bytes] : values->state) {
            if (!role.starts_with("sample:")) continue;
            if (!device::inspectBuiltinSample(json_reader::fromCbor(bytes)).empty)
                throw std::runtime_error("Choose an empty OneShot or Sampler.");
        }
        // The file being dropped supplies the sample, not the preset.
        values->state.clear();
        values->name = "Default";
        preset::writeSampleDrop(devicePresetLibrary ? devicePresetLibrary() : std::filesystem::path{}, drumRack, *values);
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

bool ProjectDocument::insertDrumDevice(const DrumTarget& target, const rows::PluginRef& ref) {
    if (refuseDuringExport()) return false;
    PluginInsertOptions options;
    if (ref.format!="internal" && pluginRouteDefault)
        options.expressionRoute = pluginRouteDefault(ref.format, ref.uid);
    return finishInsert(prepareDrumDevice(*store_, target, ref, retainedDeviceId(), options),
                        {ref.format, ref.uid, ref.shellId});
}
bool ProjectDocument::loadDrumSamples(std::int64_t track, std::int64_t rack, int key,
                                      std::span<const std::filesystem::path> files, std::int64_t nowUtc, bool layer) {
    if (refuseDuringExport()) return false;
    return finishSampleInstrument(prepareDrumSamples(*store_, track, rack, key, files, engineRate_, nowUtc,
                                                     &audio::defaultDecodeCache(), retainedDeviceId(), layer, copyImportedMedia()));
}
bool ProjectDocument::loadSampleInstrument(std::int64_t track, const std::filesystem::path &file,
                                           std::int64_t nowUtc) {
    std::optional<preset::Preset> drop;
    try {
        for (const auto &root : defaultRoots())
            if ((drop = preset::readSampleDrop(root, false))) break;
    } catch (const std::exception &e) {
        error_ = std::string("The sample drop default could not be read. ") + e.what();
        return false;
    }
    auto prepared = prepareSampleInstrument(*store_, track, file, engineRate_, nowUtc, &audio::defaultDecodeCache(),
                                            retainedDeviceId(), drop ? drop->device.uid : "org.adidaw.builtin.oneshot",
                                            copyImportedMedia());
    if (!prepared.ok) {
        error_ = prepared.error.empty() ? "The sample instrument could not be loaded." : prepared.error;
        return false;
    }
    if (drop) {
        for (const auto &[id, value] : drop->parameters) {
            OpRequest op;
            op.opType = "device.setParam";
            op.targetKind = "device";
            op.targetId = prepared.deviceId;
            op.label = prepared.requests.front().label;
            op.payload = {{"dev", prepared.deviceId}, {"param", id}, {"norm", value}};
            prepared.requests.push_back(std::move(op));
        }
    }
    return finishSampleInstrument(std::move(prepared));
}
bool ProjectDocument::finishSampleInstrument(PreparedSampleAssignment prepared) {
    if (!prepared.ok) {
        error_ = prepared.error.empty() ? "The sample instrument could not be loaded." : prepared.error;
        return false;
    }
    const auto result = ops_.commitPrepared(std::move(prepared), [](Store &store, PreparedSampleAssignment &sample, Actor actor) {
        return commitSampleAssignment(store, sample, actor);
    });
    error_ = result.error;
    // The first graph build for the new instrument reads the committed sample
    // state when it creates the runtime, before that runtime can play a note.
    if (!result.ok || !synchronise())
        return false;
    // The receipt was enqueued before this runtime existed. Acknowledge it
    // against the insertion's realised sequence before another edit advances it.
    (void)parameterOps_.retryApplied(captureNowMs());
    feed_.publish(session_, realisedGeneration_);
    return true;
}
bool ProjectDocument::assignSample(std::int64_t device, std::int32_t slot, const std::filesystem::path &file,
                                   std::int64_t nowUtc) {
    return assignSampleWithIdentity(device, slot, file, nowUtc, {}) == SampleAssignmentResult::Applied;
}

ProjectDocument::SampleAssignmentResult ProjectDocument::assignSampleWithIdentity(
    std::int64_t device, std::int32_t slot, const std::filesystem::path &file, std::int64_t nowUtc,
    std::string_view expectedHash) {
    // The decode cache takes every format the browser lists (AIFF, FLAC, MP3...), not WAV alone.
    auto prepared = prepareSampleAssignment(*store_, device, slot, file, engineRate_, nowUtc,
                                            &audio::defaultDecodeCache(), expectedHash, copyImportedMedia());
    const bool sourceChanged = prepared.sourceChanged;
    if (commitSampleEdit(std::move(prepared)))
        return SampleAssignmentResult::Applied;
    return sourceChanged ? SampleAssignmentResult::SourceChanged : SampleAssignmentResult::Failed;
}
bool ProjectDocument::clearSample(std::int64_t device, std::int32_t slot) {
    return commitSampleEdit(prepareSampleClear(*store_, device, slot));
}
ProjectDocument::SampleEditJob ProjectDocument::sampleEditJob(std::int64_t device, std::int32_t slot,
                                                              const std::filesystem::path &file, std::int64_t nowUtc) const {
    return {store_->path(), file, device, slot, nowUtc, engineRate_, OpJournal(*store_).headSeq(), {}, copyImportedMedia()};
}
ProjectDocument::SampleEditJob ProjectDocument::colorCabDesignJob(std::int64_t device, dsp::ColorCabOptions options) const {
    auto job = sampleEditJob(device, 1, {}, 0);
    job.colorCabOptions = options;
    return job;
}
PreparedSampleAssignment ProjectDocument::captureSampleEdit(const SampleEditJob &job) {
    PreparedSampleAssignment refused;
    StoreError error{};
    auto store = Store::open(job.project, error, true);
    if (!store) {
        refused.error = "The project could not be read for the sample edit: " + std::string(toString(error));
        return refused;
    }
    if (OpJournal(*store).headSeq() != job.head) {
        refused.error = "The project changed before the sample edit could start.";
        return refused;
    }
    auto prepared = job.colorCabOptions ? prepareColorCabDesign(*store, job.device, *job.colorCabOptions, job.rate)
                                     : prepareSampleAssignment(*store, job.device, job.slot, job.file, job.rate,
                                                               job.importedUtc, &audio::defaultDecodeCache(), {}, job.copyIn);
    if (prepared.ok && (!prepared.options.expectHead || *prepared.options.expectHead != job.head)) {
        refused.error = "The project changed while the sample edit was starting.";
        return refused;
    }
    return prepared;
}
bool ProjectDocument::applySampleEdit(PreparedSampleAssignment prepared, const SampleEditJob &job) {
    if (store_->path() != job.project || engineRate_ != job.rate || OpJournal(*store_).headSeq() != job.head) {
        error_ = "The project or its audio rate changed while the sample edit was prepared.";
        return false;
    }
    return commitSampleEdit(std::move(prepared));
}
bool ProjectDocument::commitSampleEdit(PreparedSampleAssignment prepared) {
    if (!prepared.ok) {
        error_ = prepared.error.empty() ? "The sample edit could not be prepared." : prepared.error;
        return false;
    }
    if (prepared.requests.empty()) {
        error_.clear();
        return true;
    }
    // A freshly inserted or restored instrument needs its receipt acknowledged
    // while it is still the current generation. A replacement can now carry
    // both the sample and its Mode, Loop and Gate in the same batch.
    const bool changesControls = std::any_of(prepared.requests.begin(), prepared.requests.end(),
                                             [](const auto &op) { return op.opType == "device.setParam"; });
    if (changesControls)
        (void)parameterOps_.retryApplied(captureNowMs());
    const auto states = changesControls ? std::vector<Payload>{} : loadStates(prepared);
    const auto result = ops_.commitPrepared(std::move(prepared), [](Store &s, PreparedSampleAssignment &p, Actor actor) {
        return commitSampleAssignment(s, p, actor);
    });
    error_ = result.error;
    if (!result.ok)
        return false;
    for (const auto &state : states)
        parameterOps_.appliedState(*store_, state, captureNowMs());
    if (!synchronise())
        return false;
    if (changesControls) {
        const auto applied = parameterOps_.retryApplied(captureNowMs());
        if (applied.state == engine::AppliedDeliveryState::Refused || applied.state == engine::AppliedDeliveryState::Invalidated) {
            error_ = "The sample was recorded, but could not be delivered to the device. " + applied.error;
            return false;
        }
    }
    feed_.publish(session_, realisedGeneration_);
    return true;
}
std::string ProjectDocument::deviceCopyIdentity() const {
    SQLite::Statement row(store_->db(), "PRAGMA database_list");
    while (row.executeStep())
        if (row.getColumn(1).getString() == "main")
            return row.getColumn(2).getString();
    return {};
}
bool ProjectDocument::pasteDevice(const DeviceCopy &copy, std::int64_t track, std::optional<std::int64_t> before) {
    return pasteDevices(std::span<const DeviceCopy>(&copy, 1), track, before);
}
bool ProjectDocument::pasteDevices(std::span<const DeviceCopy> copies, std::int64_t track,
                                   std::optional<std::int64_t> before, DevicePaste mode) {
    PreparedDevicePaste prepared;
    std::vector<std::int64_t> newIds;
    try {
        if (copies.empty())
            throw std::runtime_error("The device clipboard is empty.");
        auto &db = store_->db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        std::set<std::string> functions;
        for (const auto &copy : copies) {
            if (!copy.reference || !mix::functionForReference(copy.reference->format, copy.reference->uid))
                continue;
            if (!functions.insert(copy.reference->uid).second)
                throw std::runtime_error("The device clipboard contains the same Mix View function twice.");
            SQLite::Statement exists(db,
                "WITH RECURSIVE chains(id) AS (SELECT id FROM device_chains WHERE track_id=? "
                "UNION SELECT c.id FROM device_chains c JOIN devices owner ON owner.id=c.parent_device_id "
                "JOIN chains parent ON parent.id=owner.chain_id) "
                "SELECT 1 FROM devices d JOIN chains c ON c.id=d.chain_id JOIN plugin_refs p ON p.id=d.plugin_ref_id "
                "WHERE p.format='internal' AND p.uid=? LIMIT 1");
            exists.bind(1, track);
            exists.bind(2, copy.reference->uid);
            if (exists.executeStep())
                throw std::runtime_error("That function is already present on this channel.");
        }
        // Only a plain paste without an anchor falls back to the track chain.
        std::int64_t chain = mode == DevicePaste::Duplicate ? copies.front().insert.at("chain").get<std::int64_t>() : 0;
        if (before) {
            SQLite::Statement q(db, "SELECT chain_id FROM devices WHERE id = ?");
            q.bind(1, *before);
            if (!q.executeStep())
                throw std::runtime_error("The device selected for pasting before is gone.");
            const auto destination = q.getColumn(0).getInt64();
            if (chain && chain != destination)
                throw std::runtime_error("The next device changed chains.");
            chain = destination;
        }
        if (chain && adi::detail::deviceChainOwner(db, chain) != track)
            throw std::runtime_error("The paste position is on a different track.");
        auto floor = retainedDeviceId();
        for (const auto &copy : copies)
            if (copy.ok && copy.insert.contains("id") && copy.insert.at("id").is_number_integer())
                floor = std::max(floor, copy.insert.at("id").get<std::int64_t>());
        RowIds ids(db);
        ids.reserve("devices", floor);
        newIds.reserve(copies.size());
        for (std::size_t n = 0; n < copies.size(); ++n)
            newIds.push_back(ids.next("devices"));
        prepared = chain ? prepareDevicePaste(*store_, copies, newIds, chain, before)
                         : prepareDevicePasteForTrack(*store_, copies, newIds, track);
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
    if (!prepared.ok) {
        error_ = prepared.error == "destination chain is missing" ? "The track has no device chain to paste into."
                 : prepared.error.empty()                         ? "The device could not be pasted."
                                                                  : prepared.error;
        return false;
    }
    const auto result = ops_.commitPrepared(std::move(prepared), [](Store &s, PreparedDevicePaste &p, Actor actor) {
        return commitDevicePaste(s, p, actor);
    });
    error_ = result.error;
    if (!result.ok)
        return false;
    for (std::size_t i = 0; i < copies.size(); ++i)
        if (copies[i].rackAutoSelect.has_value())
            views_.rackAutoSelect().set(newIds[i], *copies[i].rackAutoSelect);
    if (!synchronise())
        return false;
    feed_.publish(session_, realisedGeneration_);
    return true;
}
std::optional<ProjectDocument::ClipRelinkTarget> ProjectDocument::clipRelinkTarget(std::int64_t clip) {
    SQLite::Statement file(store_->db(), "SELECT m.id,m.hash_blake3,m.orig_name FROM audio_clips a "
                                        "JOIN media_files m ON m.id=a.media_id WHERE a.clip_id=? AND m.embedded=0");
    file.bind(1, clip);
    if (!file.executeStep()) return std::nullopt;
    return ClipRelinkTarget{clip, file.getColumn(0).getInt64(), file.getColumn(1).getString(),
                                file.getColumn(2).getString()};
}
bool ProjectDocument::relinkClipMedia(const ClipRelinkTarget &target, const std::filesystem::path &path) {
    const auto current = clipRelinkTarget(target.clipId);
    if (!current || current->mediaId != target.mediaId || current->hash != target.hash) {
        error_ = "The clip's sample changed while the file chooser was open. Choose it again.";
        return false;
    }
    return relinkMediaFile(target.mediaId, path);
}
bool ProjectDocument::relinkMediaFile(std::int64_t mediaId, std::string_view expectedHash,
                                      const std::filesystem::path &path) {
    {
        SQLite::Statement current(store_->db(), "SELECT hash_blake3 FROM media_files WHERE id=? AND embedded=0");
        current.bind(1, mediaId);
        if (!current.executeStep() || current.getColumn(0).getString() != expectedHash) {
            error_ = "The project media entry changed while the file chooser was open. Choose it again.";
            return false;
        }
    }
    return relinkMediaFile(mediaId, path);
}
bool ProjectDocument::relinkMediaFile(std::int64_t mediaId, const std::filesystem::path &path) {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = "Finish the current recording before relinking media.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before relinking media.";
        return false;
    }
    if (trackRender_) {
        error_ = "Wait for the track render before relinking media.";
        return false;
    }
    const auto result = media::relinkMedia(*store_, mediaId, path);
    if (!result.ok) {
        error_ = result.error.starts_with("hash mismatch or unreadable file:")
            ? "That file could not be read or does not match the original sample."
            : "Sample relink failed: " + result.error;
        return false;
    }
    try {
        {
            SQLite::Statement hash(store_->db(), "SELECT hash_blake3 FROM media_files WHERE id=?");
            hash.bind(1, mediaId);
            if (hash.executeStep()) waveforms_.retry(hash.getColumn(0).getString());
        }
        view_.refresh(*store_, session_.overriddenLanes());
        if (synchronise()) return true;
    } catch (const std::exception &e) {
        error_ = e.what();
    }
    error_ = "Sample relinked. Playback could not refresh: " + error_;
    return false;
}
namespace {
bool prepareDroppedAudio(Store &store, const std::string &utf8Path, std::int64_t nowUtc, AudioImport &out,
                         std::string &why, const std::filesystem::path &defaultsIndex, std::stop_token stop = {}) {
    // Reserve past earlier files in the same drop. A file already in the pool keeps its id.
    RowIds rows(store.db());
    if (out.firstFreeId > 1)
        rows.reserve("media_files", out.firstFreeId - 1);
    OpRequest captured;
    const auto result = media::prepareImport(store, pathFromUtf8(utf8Path), rows.next("media_files"), nowUtc,
                                             captured, nullptr, stop);
    if (stop.stop_requested()) {
        why = "Cancelled.";
        return false;
    }
    if (!result.ok) {
        why = result.error.empty() ? "The file could not be read." : result.error;
        return false;
    }
    if (!result.audio || result.audio->frames <= 0 || result.audio->sampleRate <= 0) {
        why = "That file holds no audio ADI can play.";
        return false;
    }
    out.savedDefaults.reset();
    try {
        if (auto index = openSampleDefaults(defaultsIndex)) {
            if (auto saved = clip_edit::loadSampleDefaults(store, *index, result, captured))
                out.savedDefaults = std::make_shared<library::SampleSettings>(std::move(*saved));
        }
    } catch (const std::exception &e) {
        why = utf8Path + " was not imported: " + e.what();
        return false;
    }
    out.mediaId = result.mediaId;
    out.sampleRate = result.audio->sampleRate;
    out.frames = result.audio->frames;
    out.media = std::move(captured);
    why.clear();
    return true;
}
} // namespace

bool ProjectDocument::prepareImport(const std::string &utf8Path, std::int64_t nowUtc, AudioImport &out,
                                    const std::filesystem::path &defaultsIndex) {
    return prepareDroppedAudio(*store_, utf8Path, nowUtc, out, error_, defaultsIndex);
}

bool ProjectDocument::captureImport(const std::filesystem::path &project, const std::string &utf8Path,
                                    std::int64_t nowUtc, AudioImport &out, std::string &why, std::stop_token stop,
                                    const std::filesystem::path &defaultsIndex) {
    // The worker owns its read-only connection (SPEC 3.8); commits run on the owner's store.
    StoreError error{};
    auto store = Store::open(project, error, true);
    if (!store) {
        why = "The project could not be read for the import: " + std::string(toString(error));
        return false;
    }
    return prepareDroppedAudio(*store, utf8Path, nowUtc, out, why, defaultsIndex, stop);
}

bool ProjectDocument::saveSampleDefaults(std::int64_t clip, const std::filesystem::path &defaultsIndex) {
    auto index = library::Index::open(defaultsIndex, error_, false);
    if (!index) {
        error_ = "Cannot open the Library to save sample defaults: " + error_;
        return false;
    }
    const auto rate = engineRate_ > 0 ? engineRate_ : 48000.0;
    return clip_edit::saveSampleDefaults(*store_, clip, rate, *index, error_) == library::SampleSettingsProblem::None;
}
ProjectDocument::MaterialJob ProjectDocument::materialJob(const std::string &utf8Path, std::int64_t track,
                                                          std::int64_t atTicks, const ImportChoices &choices,
                                                          std::int64_t nowUtc, edit_plan::EditPolicy placementPolicy) const {
    MaterialJob job;
    job.project = store_->path();
    job.source = pathFromUtf8(utf8Path);
    job.track = track;
    job.atTicks = atTicks;
    job.importedUtc = nowUtc;
    job.choices = choices;
    job.placementPolicy = placementPolicy;
    job.rate = engineRate_ > 0 ? engineRate_ : 48000.0;
    // The next free ids as the project stands; a project changed before the commit refuses as stale.
    RowIds rows(store_->db()); // DF-E16: never an id a remark still holds
    job.clipId = rows.next("clips");
    job.mediaId = rows.next("media_files");
    return job;
}
clip_edit::MaterialEdit ProjectDocument::prepareMaterial(const MaterialJob &job, std::stop_token stop) {
    clip_edit::MaterialEdit out;
    // A read-only connection of the worker's own on the project's file (SPEC §3.8): the import only reads it.
    StoreError error{};
    auto store = Store::open(job.project, error, true);
    if (!store) {
        out.edit.error = "the project could not be read for the import: " + std::string(toString(error));
        return out;
    }
    clip_edit::ImportOptions options;
    options.source = job.source;
    options.track = job.track;
    options.clipId = job.clipId;
    options.mediaId = job.mediaId;
    options.importedUtc = job.importedUtc;
    options.at = {0, job.atTicks};
    options.copyIn = job.choices.copyIn;
    options.warp = job.choices.warp;
    options.edgeFades = job.choices.edgeFades;
    options.warpMode = job.choices.mode;
    options.shortSamplePolicy = job.shortSamplePolicy;
    options.stop = stop;
    options.arrangementPlacement = job.placementPolicy;
    try {
        auto index = openSampleDefaults(job.defaultsIndex);
        out = clip_edit::prepareImportAudio(*store, options, job.rate, index.get());
    } catch (const std::exception &e) {
        out.edit.error = e.what();
    }
    return out;
}
namespace {
std::string importRefusal(const std::filesystem::path &path, const std::string &why) {
    const std::string file = media::pathUtf8(path.filename());
    if (why.find("source tempo") != std::string::npos || why.find("beat") != std::string::npos)
        return file + ": ADI found no steady beat to warp it by. Import it with Warp off, then enter the source BPM in the Clip View.";
    return file + " was not imported: " + (why.empty() ? std::string("the file could not be read") : why);
}
} // namespace
std::int64_t ProjectDocument::commitMaterial(clip_edit::MaterialEdit &material, const MaterialJob &job) {
    if (!material.edit.ok) {
        // The engine's words, with the file named; an indeterminate beat with Warp on says what to do.
        error_ = importRefusal(job.source, material.edit.error);
        return 0;
    }
    const auto result = ops_.commitPrepared(material.edit.requests, [&](Store &s, Actor actor) {
        return clip_edit::commitMaterial(s, material, actor);
    });
    if (!result) {
        error_ = result.stale ? "The project changed while " + media::pathUtf8(job.source.filename()) +
                                    " was being prepared: drop it again."
                              : result.error;
        return 0;
    }
    error_.clear();
    return job.clipId;
}
std::optional<std::vector<OpRequest>> kindChangeFor(Store &store, const engine::Snapshot &snapshot, std::int64_t track,
                                                    bool midi, const char *label) {
    const auto *to = snapshot.findTrack(track);
    if (to == nullptr || (to->kind != "audio" && !isMidiTrack(*to)))
        return std::nullopt;
    if (isMidiTrack(*to) == midi)
        return std::vector<OpRequest>{};
    auto &db = store.db();
    SQLite::Statement holds(db, "SELECT EXISTS(SELECT 1 FROM clips WHERE track_id=?1) OR EXISTS(SELECT 1 FROM devices "
                                "JOIN device_chains ON device_chains.id=devices.chain_id WHERE device_chains.track_id=?1)");
    holds.bind(1, track);
    if (!convertsToTake(*to, midi, holds.executeStep() && holds.getColumn(0).getInt() != 0))
        return std::nullopt;
    std::vector<std::int64_t> midiTo;
    SQLite::Statement routes(db, "SELECT id, channel_map FROM routing WHERE src_kind='track' AND src_id=? AND "
                                 "dst_kind='hw_out' AND channel_map IS NOT NULL");
    routes.bind(1, track);
    while (isMidiTrack(*to) && routes.executeStep()) {
        const auto blob = routes.getColumn(1);
        if (rows::decodeMidiOutput({static_cast<const std::byte *>(blob.getBlob()), static_cast<std::size_t>(blob.getBytes())}))
            midiTo.push_back(routes.getColumn(0).getInt64());
    }
    auto edits = kindChangeOps(*to, midiTo, label);
    if (isMidiTrack(*to) && db.tableExists("midi_track_outputs")) {
        SQLite::Statement internal(db, "SELECT track_id FROM midi_track_outputs "
                                       "WHERE track_id=?1 OR destination_track_id=?1 ORDER BY track_id");
        internal.bind(1, track);
        while (internal.executeStep())
            edits.insert(edits.end() - 1, track_edits_detail::op("routing.setMidiTrackOutput",
                         {{"id", internal.getColumn(0).getInt64()}}, label));
    }
    return edits;
}
ProjectDocument::MaterialBatchJob ProjectDocument::materialBatchJob(
        const std::vector<std::pair<std::string, std::string>> &files, std::int64_t track, std::int64_t atTicks,
        bool separate, const ImportChoices &choices, const RecordingDefaults &defaults, std::int64_t nowUtc) const {
    if (files.empty()) throw std::runtime_error("Drop an audio file.");
    const auto current = view_.current();
    if (!current) throw std::runtime_error("Dropping audio needs an open project.");
    if (auto refusal = audioDropRefusal(*current, track); !refusal.empty())
        throw std::runtime_error(std::move(refusal));
    SQLite::Transaction read(store_->db(), SQLite::TransactionBehavior::DEFERRED);
    MaterialBatchJob job;
    job.project = store_->path();
    job.rate = engineRate_ > 0 ? engineRate_ : 48000.0;
    job.batch.expectedHead = OpJournal(*store_).headSeq();
    job.batch.consecutive = !separate;
    // SC-567: an empty MIDI track becomes an audio track in the import's own batch.
    if (track != 0) {
        auto change = kindChangeFor(*store_, *current, track, false, "Import Audio");
        if (!change)
            throw std::runtime_error("A MIDI track that holds anything takes no audio file.");
        job.batch.createTracks = std::move(*change);
    }
    auto index = static_cast<std::int64_t>(current->tracks.size());
    RowIds rows(store_->db());
    const auto forSong = recordingDefaultsFor(*store_, defaults);
    const auto addTrack = [&] {
        const auto id = rows.next("tracks");
        audio_drop_detail::appendAudioTrack(job.batch.createTracks, id, index++, &forSong, "Import Audio");
        return id;
    };
    const auto first = track == 0 ? addTrack() : track;
    job.batch.imports.reserve(files.size());
    for (std::size_t i = 0; i < files.size(); ++i) {
        clip_edit::ImportOptions options;
        options.source = pathFromUtf8(files[i].first);
        options.track = separate && i > 0 ? addTrack() : first;
        options.clipId = rows.next("clips");
        options.mediaId = rows.next("media_files");
        options.importedUtc = nowUtc;
        options.at = {0, std::max<std::int64_t>(0, atTicks)};
        options.copyIn = choices.copyIn;
        options.warp = choices.warp;
        options.edgeFades = choices.edgeFades;
        options.warpMode = choices.mode;
        job.batch.imports.push_back(std::move(options));
    }
    return job;
}
clip_edit::MaterialEdit ProjectDocument::prepareMaterialBatch(MaterialBatchJob job, std::stop_token stop) {
    StoreError error{};
    auto store = Store::open(job.project, error, true);
    if (!store) {
        clip_edit::MaterialEdit refused;
        refused.edit.error = "The project could not be read for the import: " + std::string(toString(error));
        return refused;
    }
    for (auto &options : job.batch.imports) options.stop = stop;
    try {
        auto index = openSampleDefaults(job.defaultsIndex);
        return clip_edit::prepareImportAudioBatch(*store, job.batch, job.rate, index.get());
    } catch (const std::exception &failure) {
        clip_edit::MaterialEdit refused;
        refused.edit.error = failure.what();
        return refused;
    }
}
bool ProjectDocument::commitMaterialBatch(clip_edit::MaterialEdit &material, const MaterialBatchJob &job) {
    if (!material.edit.ok) {
        error_ = material.edit.error;
        if (const auto failed = material.refusedImport; failed && *failed < job.batch.imports.size()) {
            error_ = importRefusal(job.batch.imports[*failed].source, material.edit.error);
            const auto untried = job.batch.imports.size() - *failed - 1;
            if (job.batch.imports.size() > 1)
                error_ += " (0 files imported; " + std::to_string(untried) + " not tried.)";
        }
        return false;
    }
    const auto result = ops_.commitPrepared(material.edit.requests, [&](Store &store, Actor actor) {
        return clip_edit::commitMaterial(store, material, actor);
    });
    if (!result) {
        error_ = result.stale ? "The project changed while the drop was being prepared: drop the files again."
                              : result.error;
        return false;
    }
    error_.clear();
    return true;
}
ProjectDocument::MaterialLanding ProjectDocument::landMaterialBatch(
    clip_edit::MaterialEdit &material, const MaterialBatchJob &job,
    const std::function<bool(std::vector<OpRequest> &)> &appendMidi, const std::function<std::string()> &midiError,
    bool stopRequested) {
    std::string midiWarning;
    if (material.edit.ok && appendMidi && !appendMidi(material.edit.requests))
        midiWarning = midiError();
    MaterialLanding landed;
    landed.committed = commitMaterialBatch(material, job);
    const auto &first = job.batch.imports.front();
    landed.clip = landed.committed ? first.clipId : 0;
    landed.track = first.track;
    landed.why = landed.committed ? std::move(midiWarning) : error_;
    // SC-389: an audio file that could not be read keeps no readable MIDI file out, as on the plain path.
    if (!landed.committed && material.refusedImport && !stopRequested && appendMidi) {
        std::vector<OpRequest> alone;
        if (appendMidi(alone))
            landed.why += (landed.why.ends_with('.') || landed.why.ends_with(".)") ? " " : ". ") +
                          std::string("The MIDI file came in.");
    }
    return landed;
}
bool ProjectDocument::deviceTargetCurrent(std::int64_t id, const engine::DeviceRuntimeToken &expected,
                                          std::uint64_t stamp) {
    const bool pending = realisedGeneration_ != view_.generation();
    if (!synchronise()) return false;
    if (pending) feed_.publish(session_, realisedGeneration_);
    const auto publication = feed_.current();
    const auto *shown = publishedDevice(*publication, id, stamp);
    if (!shown) return false;
    if (expected.claimIdentity().expired()) return shown->runtime.claimIdentity().expired();
    const auto current = session_.deviceRuntimeToken(id);
    return expected.sameInstance(current) && session_.resolveDevice(expected);
}
bool ProjectDocument::parameterGestureExpected(std::int64_t id, const std::string &param,
                                             engine::ParamEventKind kind, double value,
                                             const engine::DeviceRuntimeToken &expected, std::uint64_t stamp) {
    if (refuseDuringExport()) return false;
    const bool current = deviceTargetCurrent(id, expected, stamp);
    const auto publication = feed_.current();
    const auto *shown = publishedDevice(*publication, id, stamp);
    const bool available = shown && shown->available;
    if (!current || !available || !session_.resolveDevice(expected)) {
        const auto held = surfaceGestures_.find({id, param});
        if (held != surfaceGestures_.end() && held->second.instance == stamp) {
            // End the exact common owner issued to this surface. Sending a numeric-ID End to
            // a replacement would be unsafe; cancellation can retire a detached presentation
            // without invoking that obsolete SDK. A newer surface's owner is never cancelled.
            (void)parameterGesture(id, param, engine::ParamEventKind::Cancel, value);
        }
        error_ = "That device changed while it was being edited. Start a new edit.";
        return false;
    }
    const auto key = std::make_pair(id, param);
    const auto held = surfaceGestures_.find(key);
    if (kind == engine::ParamEventKind::Cancel &&
        (held == surfaceGestures_.end() || held->second.instance != stamp))
        return false;
    if (kind == engine::ParamEventKind::Begin &&
        (held == surfaceGestures_.end() || held->second.instance != stamp)) {
        for (const auto &pending : parameterOps_.pendingGestures())
            if (pending.deviceId == id && (pending.parameterId == param || pending.pairedParameterId == param)) {
                error_ = "Another editor is still editing that parameter.";
                return false;
            }
    }
    const bool taken = parameterGesture(id, param, kind, value);
    if (taken && kind == engine::ParamEventKind::Begin)
        if (auto opened = surfaceGestures_.find(key); opened != surfaceGestures_.end())
            opened->second.instance = stamp;
    return taken;
}
bool ProjectDocument::parameterGesture(std::int64_t id, const std::string &param,
                                       engine::ParamEventKind kind, double normalized) {
    if (refuseDuringExport()) return false;
    // A drag in the strip is an edit and goes through the capture, so a first touch emits its
    // opener and undo lands on a value (ADR-0124 d4, ADR-0181 d5). The engine's window producer
    // (`ParamOps::uiEvent`, N7, #390) sets the plug-in now and appends the gesture on End. Before
    // it judges a value it drains what completed before it, so an older gesture it completed is
    // committed whether or not this event was taken; a device, parameter or value it refuses
    // outright drains nothing and leaves the older gesture to the timer's frame
    // (docs/ENGINE-UI-PARAM-CAPTURE.md). The first accepted value overrides the parameter's
    // automation lane for this run, which is what lights Re-Enable Automation.
    std::vector<OpRequest> requests;
    // Dispatch can accept a new Begin while draining an older completed edit. If the
    // older transaction is refused below, this caller reports failure and cannot
    // subsequently own/End the new gesture. Track core-issued identities, never
    // infer its owner from a device/parameter id after store reconciliation.
    const auto key = std::make_pair(id, param);
    const auto initialHeld = surfaceGestures_.find(key);
    const bool resumingSettled =
        kind == engine::ParamEventKind::Value && initialHeld != surfaceGestures_.end() && initialHeld->second.settled;
    const auto before = (kind == engine::ParamEventKind::Begin || resumingSettled)
                            ? parameterOps_.pendingGestures()
                            : std::vector<engine::PendingParameterGesture>{};
    if (kind == engine::ParamEventKind::Begin) {
        if (const auto held = surfaceGestures_.find({id, param}); held != surfaceGestures_.end()) {
            const bool stillPending = std::any_of(before.begin(), before.end(), [&](const auto &pending) {
                return pending.owner && held->second.owner && pending.owner->sameOwner(*held->second.owner);
            });
            if (stillPending) {
                error_ = "Another editor is still editing that parameter.";
                return false;
            }
            surfaceGestures_.erase(held);
        }
    }
    // Explicit configuration uses this same owner, transaction and exact-runtime
    // path without treating the setting as automatable. Other non-automatable
    // parameters remain read-only.
    auto *instance = session_.instanceFor(id);
    if (instance && instance->listeningOnlyParam(param)) {
        if (kind == engine::ParamEventKind::Begin || kind == engine::ParamEventKind::End) {
            error_.clear();
            return true;
        }
        if (kind != engine::ParamEventKind::Value || !std::isfinite(normalized) || normalized < 0 || normalized > 1)
            return false;
        if (!instance->setParam(param, device::ParamValue::fromNormalized(normalized)))
            return false;
        feed_.publish(session_, realisedGeneration_);
        error_.clear();
        return true;
    }
    bool configuration = false;
    if (instance)
        for (std::int32_t i = 0; i < instance->paramCount(); ++i)
            if (const auto *d = instance->paramAt(i); d && d->id == param) {
                configuration = !d->automatable && d->configurable;
                break;
            }
    bool resume = false;
    std::uint64_t resumedInstance = 0;
    if (const auto held = surfaceGestures_.find(key); held != surfaceGestures_.end() && held->second.settled) {
        resumedInstance = held->second.instance;
        surfaceGestures_.erase(held);
        if (kind == engine::ParamEventKind::End || kind == engine::ParamEventKind::Cancel) {
            error_.clear();
            return true;
        }
        if (kind == engine::ParamEventKind::Value)
            resume = true;
    }
    if (kind == engine::ParamEventKind::Cancel) {
        // Cancel only the owner issued on Begin, even if a different edit now has this ID.
        const auto held = surfaceGestures_.find(key);
        if (held == surfaceGestures_.end()) return false;
        const auto owner = held->second.owner;
        // Stop and Save close every remaining write. Discard this one even
        // if the device needs another frame to accept its original value.
        const auto restoreLane = std::exchange(held->second.unoverriddenLane, std::nullopt);
        const bool cancelled = releaseParameterPreview(owner);
        if (cancelled) surfaceGestures_.erase(held);
        if (const auto pass = parameterWrites_.find(key); pass != parameterWrites_.end() &&
            pass->second.owner && owner->sameOwner(*pass->second.owner)) {
            if (const auto lane = pass->second.suspendedLane)
                session_.finishAutomationWrite(*lane, !pass->second.wasOverridden);
            parameterWrites_.erase(pass);
        }
        if (restoreLane && session_.overriddenLanes().contains(*restoreLane))
            (void)session_.reenableAutomation(*restoreLane);
        followOverrides();
        if (!cancelled) return false;
        feed_.publish(session_, realisedGeneration_);
        error_.clear();
        return true;
    }
    if(kind==engine::ParamEventKind::End && parameterWrites_.contains(key)) {
        const bool committed = commitParameterAutomation(id,param);
        if (committed) surfaceGestures_.erase(key);
        return committed;
    }
    AutomationPass *write=nullptr;
    bool created=false;
    engine::Session::DriverClock clock;
    if(kind==engine::ParamEventKind::Value && instance && !configuration && recording_ &&
       session_.automationArmed() && session_.readDriverClock(clock) && clock.playing) {
        if(auto found=parameterWrites_.find(key);found!=parameterWrites_.end())write=&found->second;
        else for(std::int32_t i=0;i<instance->paramCount();++i) {
            const auto *desc=instance->paramAt(i);
            if(!desc || desc->id!=param)continue;
            if(auto pass=prepareParameterAutomation(id,*desc,instance->getParam(param).normalized,normalized)) {
                write=&parameterWrites_.emplace(key,std::move(*pass)).first->second;
                suspendParameterAutomation(*write);
                created=true;
            }
            break;
        }
    }
    const auto sendUi = [&](engine::ParamEventKind eventKind) {
        return configuration
                   ? parameterOps_.uiConfigurationEvent(id, param, eventKind, normalized, captureNowMs(), requests)
                   : parameterOps_.uiEvent(id, param, eventKind, normalized, captureNowMs(), requests);
    };
    // A resumed Value immediately overrides the lane. Remember it first so Escape can restore it.
    const auto laneBeforeBegin = !configuration && (kind == engine::ParamEventKind::Begin || resume)
                                     ? activeDeviceAutomationLane(*store_, session_, id, param)
                                     : std::nullopt;
    const bool taken = (!resume || sendUi(engine::ParamEventKind::Begin)) && sendUi(kind);
    // The drain within uiEvent may also observe a native gesture. Find the
    // owned pass again before using it.
    if(write) {
        const auto found=parameterWrites_.find(key);
        if(found!=parameterWrites_.end() && taken) {
            auto &pass=found->second;
            if(!pass.owner)
                for(const auto &pending:parameterOps_.pendingGestures())
                    if(pending.deviceId==id && pending.parameterId==param && pending.owner) {
                        pass.owner=pending.owner;
                        break;
                    }
            pass.value(clock,std::clamp(normalized,0.0,1.0));
            pass.touched=true;
        } else if(found!=parameterWrites_.end() && created) {
            if(const auto lane=found->second.suspendedLane)
                session_.finishAutomationWrite(*lane,!found->second.wasOverridden);
            parameterWrites_.erase(found);
        }
    }
    std::shared_ptr<const gesture::OwnerToken> newOwner;
    if ((taken && kind == engine::ParamEventKind::Begin) || resume)
        for (const auto &pending : parameterOps_.pendingGestures())
            if (pending.owner && pending.deviceId == id && pending.parameterId == param &&
                std::none_of(before.begin(), before.end(), [&](const auto &old) {
                    return old.owner && old.owner->sameOwner(*pending.owner);
                })) {
                newOwner = pending.owner;
                break;
            }
    const bool appended = !requests.empty();
    const bool committed = commitCaptured(requests); // error_ says why when the store refused
    if ((!committed || !taken) && newOwner) {
        // cancelPending retains a pending restoration if the exact runtime is busy;
        // the normal owner pump retries it. Leave the older refusal and its error
        // untouched, and never send an End to an authored id's replacement.
        (void)parameterOps_.cancelPending(*newOwner, captureNowMs());
    }
    if (committed && taken && newOwner)
        surfaceGestures_[key] = {resumedInstance, newOwner, laneBeforeBegin, false};
    if (committed && taken && kind == engine::ParamEventKind::End) surfaceGestures_.erase(key);
    // A value taken overrode its lane with no op (ADR-0162): the snapshot says so before any
    // frame, so Re-Enable Automation lights with the knob's move.
    followOverrides();
    if (appended && committed)
        feed_.publish(session_, realisedGeneration_);
    if (!committed)
        return false;
    if (!taken) {
        error_ = refusalReason(id, param);
        return false;
    }
    error_.clear();
    return true;
}
bool ProjectDocument::parameterPairGestureExpected(std::int64_t id, const engine::ParameterPair &values,
                                                   engine::ParameterPairEvent event,
                                                   const engine::DeviceRuntimeToken &expected, std::uint64_t stamp,
                                                   std::shared_ptr<const gesture::OwnerToken> &owner) {
    if (refuseDuringExport()) return false;
    using Event = engine::ParameterPairEvent;
    std::vector<OpRequest> requests;
    const auto now = captureNowMs();
    const auto owns = [&](const AutomationPass &pass) {
        return owner && pass.owner && owner->sameOwner(*pass.owner);
    };
    const auto forgetPair = [&] {
        std::erase_if(pairAutomation_, [&](const PairAutomation &entry) {
            const auto locked = entry.owner.lock();
            return !locked || (owner && owner->sameOwner(*locked));
        });
    };
    const auto cancel = [&] {
        if (!owner) return true;
        const auto heldOwner = owner;
        const bool cancelled = parameterOps_.uiParameterPairEvent(id, values, Event::Cancel, now, owner, requests);
        // A busy preview remains owned for retry. Its two recording passes
        // must already be gone when Stop or Save next closes the writes.
        std::erase_if(parameterWrites_, [&](const auto &entry) {
            if (!entry.second.owner || !heldOwner->sameOwner(*entry.second.owner)) return false;
            if (const auto lane = entry.second.suspendedLane)
                session_.finishAutomationWrite(*lane, !entry.second.wasOverridden);
            return true;
        });
        std::erase_if(pairAutomation_, [&](const PairAutomation &entry) {
            const auto locked = entry.owner.lock();
            if (!locked) return true;
            if (!heldOwner->sameOwner(*locked)) return false;
            for (const auto lane : {entry.firstLane, entry.secondLane})
                if (lane && session_.overriddenLanes().contains(*lane))
                    (void)session_.reenableAutomation(*lane);
            return true;
        });
        followOverrides();
        return cancelled;
    };
    if (event == Event::Cancel) {
        const bool cancelled = cancel();
        if (cancelled) {
            feed_.publish(session_, realisedGeneration_);
            error_.clear();
        } else error_ = "The paired edit is waiting to restore its values.";
        return cancelled;
    }
    const auto published = feed_.current();
    const auto *shown = publishedDevice(*published, id, stamp);
    const bool available = shown && shown->available;
    if (!available || !deviceTargetCurrent(id, expected, stamp) || !session_.resolveDevice(expected)) {
        (void)cancel();
        error_ = "That device changed while it was being edited. Start a new edit.";
        return false;
    }
    // Stop has already committed this drag's automation and released its preview.
    // Only a further move needs a new preview and a separate Undo step.
    bool resume = false;
    if (owner && event != Event::Begin) {
        const auto held = std::ranges::find_if(stoppedPairs_, [&](const StoppedPair &pair) {
            return pair.owner.lock() == owner && pair.id == id && pair.device.sameInstance(expected) &&
                   pair.first == values[0].first && pair.second == values[1].first;
        });
        if (held != stoppedPairs_.end()) {
            stoppedPairs_.erase(held);
            owner.reset();
            if (event == Event::End) {
                error_.clear();
                return true;
            }
            resume = true;
        }
    }
    // Read both defaults before the preview changes either knob. Recording can
    // also start in the middle of a gesture, so retry on the first armed Value.
    engine::Session::DriverClock clock;
    const bool writing = (event == Event::Begin || event == Event::Value) && recording_ &&
                         session_.automationArmed() && session_.readDriverClock(clock) && clock.playing;
    std::array<std::optional<AutomationPass>, 2> opening;
    if (writing) {
        const auto *instance = session_.instanceFor(id);
        for (std::size_t axis = 0; instance && axis < values.size(); ++axis) {
            const auto &param = values[axis].first;
            if (parameterWrites_.contains({id, param})) continue;
            for (std::int32_t index = 0; index < instance->paramCount(); ++index) {
                const auto *desc = instance->paramAt(index);
                if (!desc || desc->id != param) continue;
                opening[axis] = prepareParameterAutomation(id, *desc, instance->getParam(param).normalized, std::nullopt);
                break;
            }
        }
    }
    std::optional<std::int64_t> firstLane, secondLane;
    if (event == Event::Begin || resume) {
        firstLane = activeDeviceAutomationLane(*store_, session_, id, values[0].first);
        secondLane = activeDeviceAutomationLane(*store_, session_, id, values[1].first);
    }
    const bool taken = (!resume || parameterOps_.uiParameterPairEvent(id, values, Event::Begin, now, owner, requests)) &&
                       parameterOps_.uiParameterPairEvent(id, values, event, now, owner, requests);
    const bool committed = commitCaptured(requests);
    followOverrides();
    if (!committed || !taken) {
        (void)cancel();
        feed_.publish(session_, realisedGeneration_);
        if (committed) error_ = "The plug-in did not take the paired edit.";
        return false;
    }
    if ((event == Event::Begin || resume) && owner) {
        std::erase_if(pairAutomation_, [](const PairAutomation &entry) { return entry.owner.expired(); });
        pairAutomation_.push_back({owner, firstLane, secondLane});
    }
    if (writing) {
        for (std::size_t axis = 0; axis < values.size(); ++axis) {
            const auto &[param, normalized] = values[axis];
            const auto key = std::make_pair(id, param);
            if (opening[axis]) {
                opening[axis]->owner = owner;
                parameterWrites_.try_emplace(key, std::move(*opening[axis]));
            }
            const auto found = parameterWrites_.find(key);
            if (event != Event::Value || found == parameterWrites_.end() || !owns(found->second)) continue;
            auto &pass = found->second;
            suspendParameterAutomation(pass);
            pass.value(clock, normalized);
            pass.touched = true;
        }
    }
    if (event == Event::End) {
        for (const auto &axis : values) {
            const auto found = parameterWrites_.find({id, axis.first});
            if (found == parameterWrites_.end() || !owns(found->second)) continue;
            if (!commitParameterAutomation(id, axis.first)) return false;
            forgetPair();
            owner.reset();
            return true;
        }
        const auto result = ops_.commitPrepared([&](Store &, Actor) -> CommitResult {
            auto outcome = parameterOps_.commitPending(*owner, now);
            if (outcome.durable) return std::move(*outcome.durable);
            CommitResult refused;
            refused.error = std::move(outcome.status.message);
            return refused;
        });
        if (!result.ok) {
            (void)cancel();
            feed_.publish(session_, realisedGeneration_);
            error_ = result.error;
            return false;
        }
        forgetPair();
        owner.reset();
        if (!synchronise()) return false;
        feed_.publish(session_, realisedGeneration_);
    }
    error_.clear();
    return true;
}
std::string ProjectDocument::refusalReason(std::int64_t id, const std::string &param) {
    // The producer says only no; the Status Bar says what was wrong, in the producer's order:
    // the device, then the parameter, then the value.
    const auto *entry = session_.entryFor(id);
    auto *instance = session_.instanceFor(id);
    if (!entry || entry->retired || entry->placeholder || !instance)
        return "That device is not loaded, so its values cannot be edited.";
    const device::ParamDescriptor *descriptor = nullptr;
    for (std::int32_t i = 0; i < instance->paramCount() && !descriptor; ++i)
        if (const auto *d = instance->paramAt(i); d && d->id == param)
            descriptor = d;
    if (!descriptor)
        return "The plug-in has no parameter \"" + param + "\".";
    if (descriptor->missing)
        return "The plug-in no longer has the parameter \"" + descriptor->name + "\".";
    if (!descriptor->automatable && !descriptor->configurable && !instance->listeningOnlyParam(param))
        return "The plug-in does not let \"" + descriptor->name + "\" be edited from here.";
    return "The plug-in did not take the value.";
}
void ProjectDocument::configureGraphWorkers(std::function<std::uint32_t(std::int32_t)> count,
                                            std::int32_t minimumFrames) {
    graphWorkerCount_ = std::move(count);
    graphWorkerMinimumFrames_ = minimumFrames;
}
void ProjectDocument::prepare(double rate, std::int32_t frames) {
    deviceStopped_.store(false, std::memory_order_release);
    const bool wasSelection = session_.transport().playing() && session_.transport().playbackRemaining() > 0;
    if (graphWorkerCount_)
        session_.prepareWithGraphWorkers(rate, frames, graphWorkerCount_(frames), graphWorkerMinimumFrames_);
    else
        session_.prepare(rate, frames);
    if (session_.deviceFormatReady()) {
        engineRate_ = rate;
        engineFrames_ = frames;
        if (mailbox_.sampleRate() != rate) {
            mailbox_.setSampleRate(rate);
            mailbox_.publish(session_.transport(), {}, wasSelection && !session_.transport().playing());
        }
    }
    // SC-384: the engine refuses a format outside 44.1 to 768 kHz or above 4096 frames (ADR-0157), and the
    // reason stayed inside the session while the window showed nothing. It is said in plain words.
    std::string problem;
    if (!std::isfinite(rate) || rate < 0. || rate > std::numeric_limits<int>::max())
        problem = "Choose a sample rate between 44.1 kHz and 768 kHz in Settings > Audio.";
    else if (rate < 44100.0 || rate > 768000.0)
        problem = "ADI cannot run at " + std::to_string(std::llround(rate)) + " Hz: it needs 44.1 kHz to 768 kHz. "
                  "Choose another sample rate in Settings > Audio.";
    else if (!engine::supportedDeviceRate(rate))
        problem = "Choose a whole-number sample rate in Settings > Audio.";
    else if (frames <= 0)
        problem = "Choose a Buffer Size between 1 and 4096 samples in Settings > Audio.";
    else if (!engine::supportedDeviceBuffer(frames))
        problem = "ADI cannot run with a buffer of " + std::to_string(frames) + " samples: 4096 at most. Choose a "
                  "smaller Buffer Size in Settings > Audio.";
    {
        const std::lock_guard lock(formatMutex_);
        if (problem != formatProblem_) {
            formatProblem_ = problem;
            formatPending_ = problem;
        }
    }
    refreshLimiterReductionSources();
    analysis_->refreshSources(true);
}
std::optional<std::string> ProjectDocument::takeFormatProblem() {
    const std::lock_guard lock(formatMutex_);
    return std::exchange(formatPending_, std::nullopt);
}
void ProjectDocument::release() {
    session_.release(); // stops a running capture; the timer lands what it holds
    externalInputMeter_->clear();
    mailbox_.publish(session_.transport(), {});
    playbackActivity_.release();
    deviceStopped_.store(true, std::memory_order_release);
}
void ProjectDocument::stopDetachedTransport() noexcept {
    if (!deviceStopped_.load(std::memory_order_acquire))
        return;
    mailbox_.stopDetached(session_.transport());
    playbackActivity_.release();
}
bool ProjectDocument::landTakeHere() {
    return waitForTake(false);
}
bool ProjectDocument::settleRecording() {
    return waitForTake(true);
}
bool ProjectDocument::waitForTake(bool forceDetached) {
    if (recording_)
        stopRecording();
    // Allow ten seconds for the callback and recorder to finish. A completed capture
    // belongs to this Store, so wait for its publication before switching or closing it.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (landing_) {
        pollRecording(forceDetached || deviceStopped_.load(std::memory_order_acquire));
        if (!landing_)
            break;
        if (!takePublication_ && std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}
void ProjectDocument::recordMixerValues(std::vector<AutomationPass> &mixerWrites,std::span<const OpRequest> requests,
                                        const gesture::RelativeScalarSelection &selection,double coordinate) {
    engine::Session::DriverClock clock;
    if(!session_.automationArmed() || !recording_ || !session_.readDriverClock(clock) || !clock.playing)return;
    // A relative preview omits values on their exact origin. Existing write
    // passes still need that value if the fader returns there before release.
    for(auto &pass:mixerWrites) {
        const auto found=std::find_if(requests.begin(),requests.end(),[&](const auto &request) {
            const auto lane=mixerLane(*store_,request);
            return lane && sameLane(pass.target,*lane);
        });
        if(found==requests.end())pass.value(clock,pass.target.defaultValue);
    }
    for(const auto &request:requests) {
        const auto lane=mixerLane(*store_,request);
        if(!lane)continue;
        auto found=std::find_if(mixerWrites.begin(),mixerWrites.end(),[&](const auto &pass) {
            return sameLane(pass.target,*lane);
        });
        if(found==mixerWrites.end()) {
            found=mixerWrites.emplace(mixerWrites.end());
            found->target=*lane;
        }
        found->value(clock,request.payload.at(request.payload.contains("db")?"db":"pan").get<double>());
        // Preview already established that the native value differs.
        found->touched=true;
    }
    // If the first touch on an actively automated control (driver or co-selected)
    // lands directly on its saved baseline, preview emitted no SQL op; record
    // that baseline value into the active lane anyway.
    const auto *opType=driverOpType(selection.kind);
    const auto [ownerKind,paramRef]=automationEndpoint(selection.kind);
    const auto snapshot=view_.committed();
    if(!opType || ownerKind.empty() || !snapshot)return;
    const bool grouped=std::find(selection.selected.begin(),selection.selected.end(),selection.driver)!=
                       selection.selected.end();
    const auto findStart=[&](std::int64_t id) -> std::optional<double> {
        const auto it=std::find_if(selection.startCoordinates.begin(),selection.startCoordinates.end(),
                                   [id](const auto &pair){return pair.first==id;});
        if(it==selection.startCoordinates.end())return std::nullopt;
        return std::clamp(it->second,selection.domain.minimum,selection.domain.maximum);
    };
    double driverStart=coordinate;
    if(const auto started=findStart(selection.driver)) {
        driverStart=*started;
    } else {
        OpRequest driverReq;
        driverReq.opType=opType;
        driverReq.payload={{"id",selection.driver}};
        if(const auto driverLane=mixerLane(*store_,driverReq))
            driverStart=std::clamp(driverLane->defaultValue,selection.domain.minimum,selection.domain.maximum);
    }
    const double change=coordinate-driverStart;
    const auto recordBaselineIfActive=[&](std::int64_t id) {
        const auto *active=laneOf(*snapshot,ownerKind,id,paramRef);
        if(!active || session_.overriddenLanes().contains(active->id) || !hasAuthoredPoints(*active))return;
        OpRequest synthetic;
        synthetic.opType=opType;
        synthetic.payload={{"id",id}};
        const auto lane=mixerLane(*store_,synthetic);
        if(!lane)return;
        const bool tracked=std::any_of(mixerWrites.begin(),mixerWrites.end(),
                                       [&](const auto &pass){return sameLane(pass.target,*lane);});
        if(tracked || isParkedSilencePeer(selection,id,lane->defaultValue))return;
        if(id!=selection.driver && !findStart(id) && change==0.0)return;
        auto &pass=mixerWrites.emplace_back();
        pass.target=*lane;
        pass.value(clock,lane->defaultValue);
        pass.touched=true;
    };
    if(grouped) {
        for(const auto id:selection.selected)recordBaselineIfActive(id);
    } else {
        recordBaselineIfActive(selection.driver);
    }
}

void ProjectDocument::advanceAutomationWrites() {
    const bool mixer=std::any_of(mixerDrags_.begin(),mixerDrags_.end(),[](const auto &drag){return !drag.second.writes.empty();});
    if(!mixer && parameterWrites_.empty() && nativeWrites_.empty())return;
    engine::Session::DriverClock clock;
    if(!session_.readDriverClock(clock))return;
    for(auto &[binding,drag]:mixerDrags_){(void)binding;for(auto &pass:drag.writes)pass.advance(clock,true);}
    for(auto &[key,pass]:parameterWrites_){(void)key;pass.advance(clock,true);}
    for(auto &pass:nativeWrites_)if(!pass.nativeReleased)pass.advance(clock,true);
}

bool ProjectDocument::closeAutomationWrites(std::optional<std::int64_t> deviceId) {
    std::optional<std::string> failure;
    if (!deviceId) {
        std::vector<std::optional<std::int64_t>> writing;
        for (const auto &[binding, drag] : mixerDrags_)
            if (!drag.writes.empty())
                writing.push_back(binding);
        for (const auto &binding : writing)
            if (!endMixerDrag(binding) && !failure)
                failure = error_;
    }
    std::optional<std::pair<std::int64_t, std::string>> lastKey;
    for (;;) {
        const auto found = lastKey ? parameterWrites_.upper_bound(*lastKey)
                                   : deviceId ? parameterWrites_.lower_bound({*deviceId, {}})
                                              : parameterWrites_.begin();
        if (found == parameterWrites_.end() || (deviceId && found->first.first != *deviceId))
            break;
        const auto key = found->first;
        lastKey = key;
        if (!commitParameterAutomation(key.first, key.second) && !failure)
            failure = error_;
    }
    const bool nativeClosed = finishNativeAutomation(true, deviceId);
    if (failure)
        error_ = std::move(*failure);
    return nativeClosed && !failure;
}

bool ProjectDocument::commitAutomation(std::vector<AutomationPass> passes,std::vector<OpRequest> requests) {
    std::vector<std::int64_t> follow;
    bool ok=false;
    try {
        edit::RowEdits rows(store_->db());clip_edit::CopyIds ids(store_->db());
        const edit::TimeMap time(store_->db());
        engine::Session::DriverClock clock;
        const bool observed=session_.readDriverClock(clock);
        for(auto &pass:passes) {
            const auto previous=matchingLane(*store_,pass.target);
            if(pass.suspendedLane)follow.push_back(*pass.suspendedLane);
            else if(previous && pass.touched && session_.overriddenLanes().contains(previous))follow.push_back(previous);
            if(!pass.touched || (pass.device && !session_.resolveDevice(*pass.device)))continue;
            if(!pass.nativeReleased)pass.close(observed?clock:pass.last);
            const auto laneId=previous?previous:ids.next("automation_lanes");
            if(!previous) {
                const auto &target=pass.target;
                const Payload low=target.minValue?Payload(*target.minValue):Payload(nullptr);
                const Payload high=target.maxValue?Payload(*target.maxValue):Payload(nullptr);
                rows.set("automation_lanes",laneId,edit::defaultRow(store_->db(),"automation_lanes",
                    {{"id",laneId},{"owner_kind",target.ownerKind},{"owner_id",target.ownerId},
                     {"param_ref",target.paramRef},{"param_name",target.paramName},{"value_domain",target.valueDomain},
                     {"unit",target.unit},{"default_value",target.defaultValue},{"min_value",low},{"max_value",high}}));
            }
            auto lane=rows.current("automation_lanes",laneId);
            if (pass.device && filter_scale::isType(store_->db(), *lane) &&
                !filter_scale::expanded(store_->db(), laneId, &rows)) {
                // Decide once for the whole take, including earlier loop passes.
                const bool dual = std::ranges::any_of(pass.spans, [](const auto& span) {
                    return std::ranges::any_of(span.points, [](const auto& point) { return point.value >= .95; });
                });
                if (dual || (!previous && pass.target.defaultValue >= .95)) {
                    if (previous) filter_scale::promote(store_->db(), rows, laneId, ids.next("extensions"));
                    else filter_scale::markNew(store_->db(), rows, laneId, ids.next("extensions"));
                } else {
                    if (!previous) {
                        (*lane)["default_value"] = filter_scale::previous(pass.target.defaultValue);
                        rows.set("automation_lanes", laneId, *lane);
                    }
                    for (auto& span : pass.spans)
                        for (auto& point : span.points) point.value = filter_scale::previous(point.value);
                }
            }
            const int base=lane->at("time_base");
            for(auto &span:pass.spans) {
                if(span.points.empty())continue;
                const double rate = span.sampleRate > 0 ? span.sampleRate : engineRate_;
                auto native=[&](std::int64_t sample) {
                    const auto nanos=edit::nanosFromSeconds(static_cast<double>(sample)/rate);
                    return base==0?time.ticks(nanos):nanos;
                };
                std::vector<automation::NativeSpliceKnot> replacement;
                const auto first=native(span.points.front().time);
                const auto last=native(std::max(span.points.back().time,edit::addTime(span.points.front().time,1)));
                if(first>=last)continue;
                for(auto point:span.points) {
                    point.time=native(point.time);
                    if(!replacement.empty() && replacement.back().point.time==point.time)replacement.back().point=point;
                    else replacement.push_back({point,{}});
                }
                if(replacement.back().point.time<last) {
                    auto end=replacement.back();end.point.time=last;replacement.push_back(end);
                }
                automation::stageEnvelopeSplice(*store_,rows,ids,time,laneId,first,last,replacement,rate);
            }
        }
        auto changes=rows.changes();
        if(!changes.empty()) {
            OpRequest request;request.opType="arranger.splice";
            request.payload={{"id",0},{"changes",std::move(changes)}};
            requests.push_back(std::move(request));
        }
        for(auto &request:requests)request.label="Record Automation";
        ok=commitCaptured(requests);
        if(ok)error_.clear();
    } catch(const std::exception &error) {
        error_=error.what();
    }
    for(const auto lane:follow) {
        if(session_.writingAutomationLanes().contains(lane))session_.finishAutomationWrite(lane);
        else if(ok && session_.overriddenLanes().contains(lane))session_.reenableAutomation(lane);
    }
    followOverrides();
    feed_.publish(session_,realisedGeneration_);
    return ok;
}

std::optional<ProjectDocument::AutomationPass> ProjectDocument::prepareParameterAutomation(std::int64_t id,
        const device::ParamDescriptor &descriptor,double before,std::optional<double> after) {
    const auto *instance=session_.instanceFor(id);
    if(!instance || !descriptor.automatable || descriptor.missing || !std::isfinite(before) ||
       (after && (!std::isfinite(*after) || before==std::clamp(*after,0.0,1.0))))return std::nullopt;
    const auto ref=engine::automationParamRef(instance->identity().format,descriptor.id);
    std::uint32_t numeric=0;
    if(!ref || !parseDeviceParamRef(*ref,numeric))return std::nullopt;
    AutomationPass pass;
    pass.target.ownerKind="device";pass.target.ownerId=id;pass.target.paramRef=std::to_string(numeric);
    pass.target.paramName=descriptor.name;pass.target.defaultValue=before;
    pass.target.minValue=0;pass.target.maxValue=1;
    pass.device=session_.deviceRuntimeToken(id);
    pass.stepped=descriptor.shape!=device::ParamShape::Continuous || descriptor.stepCount>1;
    return pass;
}

void ProjectDocument::suspendParameterAutomation(AutomationPass &pass) {
    if(pass.suspendedLane)return;
    if(const auto lane=matchingLane(*store_,pass.target);lane>0) {
        const bool wasOverridden = session_.overriddenLanes().contains(lane);
        (void)session_.beginAutomationWrite(lane);
        if(session_.writingAutomationLanes().contains(lane)) {
            pass.suspendedLane=lane;
            pass.wasOverridden=wasOverridden;
        }
    }
}

bool ProjectDocument::observeNativeAutomation(std::int64_t id,const device::ParamDescriptor &descriptor,
        engine::ParamEventKind kind,double before,double after,
        const std::shared_ptr<const gesture::OwnerToken> &owner) {
    if(!owner)return false;
    auto existing=std::find_if(nativeWrites_.begin(),nativeWrites_.end(),[&](const auto &pass) {
        return pass.owner->sameOwner(*owner);
    });
    engine::Session::DriverClock clock;
    if(kind==engine::ParamEventKind::End) {
        if(existing==nativeWrites_.end())return false;
        if(session_.readDriverClock(clock))existing->close(clock);
        existing->nativeReleased=true;
        return true;
    }
    if(!recording_ || !session_.automationArmed() || !session_.readDriverClock(clock) || !clock.playing)return false;
    if(existing==nativeWrites_.end()) {
        auto pass=prepareParameterAutomation(id,descriptor,before,after);
        if(!pass)return false;
        pass->owner=owner;
        existing=nativeWrites_.emplace(nativeWrites_.end(),std::move(*pass));
    }
    existing->value(clock,std::clamp(after,0.0,1.0));
    existing->touched=true;
    return true;
}

bool ProjectDocument::finishNativeAutomation(bool stop, std::optional<std::int64_t> deviceId) {
    std::optional<std::string> failure;
    for(std::size_t i=0;i<nativeWrites_.size();) {
        if (deviceId && nativeWrites_[i].target.ownerId != *deviceId) {
            ++i;
            continue;
        }
        if(!stop && !nativeWrites_[i].nativeReleased) {
            // The parameter drain relies on the attached runtime. Change its
            // playback ownership only after the drain releases it.
            suspendParameterAutomation(nativeWrites_[i]);
            ++i;
            continue;
        }
        const auto owner=nativeWrites_[i].owner;
        if (!releaseParameterPreview(owner)) {
            if (!failure)
                failure = error_;
            ++i;
            continue;
        }
        std::vector<AutomationPass> passes;
        passes.push_back(std::move(nativeWrites_[i]));
        nativeWrites_.erase(nativeWrites_.begin()+static_cast<std::ptrdiff_t>(i));
        if (!commitAutomation(std::move(passes)) && !failure)
            failure = error_;
    }
    if (failure)
        error_ = std::move(*failure);
    return !failure;
}

bool ProjectDocument::releaseParameterPreview(const std::shared_ptr<const gesture::OwnerToken> &owner) {
    if(!owner)return true;
    for(const auto &pending:parameterOps_.pendingGestures()) {
        if(!pending.owner || !pending.owner->sameOwner(*owner))continue;
        const auto cancelled=pending.state==gesture::State::Cancelling
            ? parameterOps_.retryPendingCancel(*owner,captureNowMs())
            : parameterOps_.cancelPending(*owner,captureNowMs());
        if(!cancelled.status.ok()) {
            error_=cancelled.status.message;
            return false;
        }
        break;
    }
    return true;
}

bool ProjectDocument::commitParameterAutomation(std::int64_t id,const std::string &param) {
    const auto found=parameterWrites_.find({id,param});
    if(found==parameterWrites_.end() || !releaseParameterPreview(found->second.owner))return false;
    std::vector<AutomationPass> passes;
    // A paired gesture has one preview and one history step, including when
    // Stop closes the writes before the pointer is released.
    const auto owner = found->second.owner;
    passes.push_back(std::move(found->second));
    parameterWrites_.erase(found);
    if (owner) {
        for (auto it = parameterWrites_.begin(); it != parameterWrites_.end();) {
            if (it->second.owner && owner->sameOwner(*it->second.owner)) {
                passes.push_back(std::move(it->second));
                it = parameterWrites_.erase(it);
            } else ++it;
        }
    }
    for (auto &[key, surface] : surfaceGestures_) {
        const bool same = owner ? (surface.owner && owner->sameOwner(*surface.owner))
                                : (key.first == id && key.second == param);
        if (!same) continue;
        surface.settled = true;
        surface.owner.reset();
        surface.unoverriddenLane.reset();
    }
    return commitAutomation(std::move(passes));
}

bool ProjectDocument::beginMixerDrag(const gesture::RelativeScalarSelection &selection, std::optional<double> coordinate,
                                     const std::string &label, std::optional<std::int64_t> binding) {
    if (refuseDuringExport()) return false;
    // The mixer's own drag ends every open drag, as one drag did before; a binding ends only its own.
    if (!binding)
        endMixerDrags();
    else if (mixerDrags_.contains(binding))
        endMixerDrag(binding);
    const bool realised = realisedGeneration_ == view_.generation() && view_.storeCurrent(*store_);
    const auto sequence = session_.realisedAppliedSequence();
    // The live values are the session's and the view's. Attached on every drag: Save As replaces the
    // store's gesture domain, and a coordinator kept from before would refuse.
    auto attached = gesture::Coordinator::attach(*store_, std::make_shared<gesture::EnginePresentation>(view_, session_));
    if (!attached.status.ok() || !attached.value) {
        error_ = "The mixer cannot be dragged live: " + attached.status.message;
        return false;
    }
    coordinator_ = std::move(attached.value);
    gesture::Spec spec;
    spec.strategy = gesture::Strategy::LiveValues;
    spec.label = label;
    auto resolvedSelection = selection;
    populateAutomatedOrigins(resolvedSelection, view_.current().get(), session_, mailbox_);
    auto begun = coordinator_->begin(spec, gesture::relativeScalarProducer(resolvedSelection));
    if (!begun.status.ok() || !begun.session) {
        error_ = begun.status.message.empty() ? "The drag could not begin." : begun.status.message;
        return false;
    }
    auto &slot = mixerDrags_[binding];
    slot.session = std::move(begun.session);
    slot.selection = std::move(resolvedSelection);
    slot.moved = false;
    if (realised && realisedGeneration_ != view_.generation() && session_.realisedAppliedSequence() == sequence &&
        appliedSource(*store_).sequence() == sequence) {
        // Beginning may have adopted a newer committed image for the preview.
        // Its graph has already been realized; reconnect the document feeds.
        refreshSessionSources();
        syncMonitorInputs();
    }
    if (!coordinate) {
        error_.clear();
        return true;
    }
    if (mixerDrag(*coordinate, binding))
        return true;
    // The first value was refused: the gesture goes, so Undo and Save As are not held by it.
    const auto reason = error_;
    cancelMixerDrag(binding);
    error_ = reason;
    return false;
}
bool ProjectDocument::mixerDrag(double coordinate, std::optional<std::int64_t> binding) {
    const auto open = mixerDrags_.find(binding);
    if (open == mixerDrags_.end())
        return false;
    const bool realised = realisedGeneration_ == view_.generation();
    const auto committed = view_.committedGeneration();
    const auto updated = open->second.session->update(std::make_unique<gesture::RelativeScalarInput>(coordinate));
    if (!updated.status.ok()) {
        error_ = updated.status.message;
        return false;
    }
    if (realised && committed == view_.committedGeneration())
        realisedGeneration_ = view_.generation();
    open->second.moved = true;
    if (updated.preview)
        recordMixerValues(open->second.writes, updated.preview->requests(), open->second.selection, coordinate);
    error_.clear();
    return true;
}
bool ProjectDocument::endMixerDrags() {
    std::optional<std::string> failure;
    while (!mixerDrags_.empty())
        if (!endMixerDrag(mixerDrags_.begin()->first) && !failure)
            failure = error_;
    if (failure)
        error_ = std::move(*failure);
    return !failure;
}
bool ProjectDocument::endMixerDrag(std::optional<std::int64_t> binding) {
    const auto open = mixerDrags_.find(binding);
    if (open == mixerDrags_.end())
        return false;
    auto drag = std::move(open->second.session);
    auto mixerWrites = std::move(open->second.writes);
    const auto selection = std::move(open->second.selection);
    const bool moved = open->second.moved;
    mixerDrags_.erase(open);
    if(!mixerWrites.empty()) {
        std::vector<OpRequest> other;
        if(const auto preview=drag->preview())
            for(const auto &request:preview->requests()) {
                const auto lane=mixerLane(*store_,request);
                if(!lane || std::none_of(mixerWrites.begin(),mixerWrites.end(),[&](const auto &pass) {
                    return sameLane(pass.target,*lane);
                }))other.push_back(request);
            }
        const auto cancelled=drag->cancel();
        if(!cancelled.status.ok()) {
            error_=cancelled.status.message;
            return false;
        }
        const bool recorded=commitAutomation(std::move(mixerWrites),std::move(other));
        // The take's commit published the committed values. A drag still open is put back at once,
        // so a mapped control that is still turning is not heard at its committed value for a tick.
        republishMixerDrags();
        return recorded;
    }
    const bool realised = realisedGeneration_ == view_.generation();
    const auto sequence = session_.realisedAppliedSequence();
    const auto graph = session_.graph().stats().published;
    // Override any moved automated lane landing on its saved baseline before
    // drag->commit() clears preview so audio never reverts between clear and rebuild.
    const auto overrideSavedLanes = [&](const std::shared_ptr<const gesture::Preview> &preview,
                                        std::vector<std::int64_t> &newlyOverridden) {
        const auto [ownerKind, paramRef] = automationEndpoint(selection.kind);
        const auto snapshot = view_.committed();
        if (!snapshot || ownerKind.empty())
            return;
        const auto *opType = driverOpType(selection.kind);
        const bool grouped = std::find(selection.selected.begin(), selection.selected.end(), selection.driver) !=
                             selection.selected.end();
        const auto hasPendingOp = [&](std::int64_t id) {
            if (!preview || !opType)
                return false;
            return std::any_of(preview->requests().begin(), preview->requests().end(), [&](const OpRequest &req) {
                return req.opType == opType && req.payload.contains("id") &&
                       req.payload.at("id").is_number_integer() &&
                       req.payload.at("id").get<std::int64_t>() == id;
            });
        };
        const auto overrideIfActive = [&](std::int64_t id) {
            if (hasPendingOp(id))
                return;
            const auto *lane = laneOf(*snapshot, ownerKind, id, paramRef);
            if (!lane || !hasAuthoredPoints(*lane) || session_.overriddenLanes().contains(lane->id))
                return;
            if (id != selection.driver && selection.domain.silence) {
                double savedNative = selection.domain.minimum;
                if (ownerKind == "track") {
                    const auto *track = snapshot->findTrack(id);
                    if (!track)
                        return;
                    savedNative = track->volumeDb;
                } else if (ownerKind == "routing") {
                    const auto route = std::find_if(snapshot->sends.begin(), snapshot->sends.end(),
                                                    [id](const auto &s) { return s && s->id == id; });
                    if (route == snapshot->sends.end())
                        return;
                    savedNative = (*route)->gainDb;
                }
                if (isParkedSilencePeer(selection, id, savedNative))
                    return;
            }
            if (session_.overrideAutomationLane(lane->id))
                newlyOverridden.push_back(lane->id);
        };
        if (grouped) {
            for (const auto id : selection.selected)
                overrideIfActive(id);
        } else {
            overrideIfActive(selection.driver);
        }
    };
    std::vector<std::int64_t> preOverridden;
    if (moved)
        overrideSavedLanes(drag->preview(), preOverridden);
    const auto outcome = drag->commit();
    if (!outcome.status.ok()) {
        error_ = outcome.status.message;
        (void)drag->cancel(); // nothing written: the values go back
        for (const auto laneId : preOverridden)
            (void)session_.reenableAutomation(laneId);
        synchronise();
        republishMixerDrags();
        return false;
    }
    std::vector<std::int64_t> postOverridden;
    if (moved)
        overrideSavedLanes(nullptr, postOverridden);
    const bool overrodeSaved = !preOverridden.empty() || !postOverridden.empty();
    const auto currentSequence = session_.realisedAppliedSequence();
    const bool direct = !overrodeSaved && (outcome.semanticNoOp ? currentSequence == sequence
                                                                : currentSequence == sequence + 1);
    if (realised && direct && outcome.presentation.state == gesture::PresentationState::Current &&
        currentSequence == appliedSource(*store_).sequence() && session_.graph().stats().published == graph) {
        // Native promotion already installed the committed rows and view.
        realisedGeneration_ = view_.generation();
    } else {
        view_.refresh(*store_, session_.overriddenLanes());
        synchronise();
        republishMixerDrags();
    }
    error_.clear();
    return true;
}
void ProjectDocument::republishMixerDrags() {
    if (mixerDrags_.empty())
        return;
    const auto reason = error_;
    for (auto &held : mixerDrags_) {
        const bool realised = realisedGeneration_ == view_.generation();
        const auto committed = view_.committedGeneration();
        // Its value is unchanged, so nothing new is recorded.
        if (held.second.session->reapply().status.ok() && realised && committed == view_.committedGeneration())
            realisedGeneration_ = view_.generation();
    }
    feed_.publish(session_, realisedGeneration_);
    error_ = reason;
}
void ProjectDocument::cancelMixerDrag(std::optional<std::int64_t> binding) {
    const auto open = mixerDrags_.find(binding);
    if (open == mixerDrags_.end())
        return;
    auto drag = std::move(open->second.session);
    mixerDrags_.erase(open);
    (void)drag->cancel();
    synchronise();
    republishMixerDrags();
}
void ProjectDocument::process(const engine::AudioIo &io) noexcept {
    externalInputMeter_->measure(io);
    // One render handle for the callback, so a Record start (`startPlayback`, which applies the saved
    // song start and Count-In) and the block it starts in read the same graph.
    auto block = session_.beginRender();
    auto &transport = session_.transport();
    const auto rolling = [&transport] { return transport.playing() || transport.countInRemaining() > 0; };
    const auto admit = [this]() noexcept { return playbackActivity_.tryAcquire(); };
    if (rolling() && !admit())
        transport.play(false);
    mailbox_.drain(transport, [&block, &transport](std::int64_t insertTick) noexcept {
        if (!block.startPlayback(insertTick, true))
            transport.play(true);
    }, [&block, &io](std::int64_t sample) noexcept {
        // Keep the first audible block at the held playhead. A source that
        // has already failed is silent and cannot hold otherwise valid clips.
        return block.sourcesReadyAt(sample, io.frames, true);
    }, admit, [&block](std::int64_t tick) noexcept { return block.sampleAtTick(tick); });
    const bool playingSelection = transport.playing() && transport.playbackRemaining() > 0;
    (void)block.process(io, captureReady_.load(std::memory_order_acquire));
    mailbox_.publish(transport, block.countInPosition(), playingSelection && !transport.playing());
    if (!rolling())
        playbackActivity_.release();
}
void ProjectDocument::processDropout(std::int64_t streamStart, std::int32_t frames) noexcept {
    auto block = session_.beginRender();
    const auto &transport = session_.transport();
    const bool playingSelection = transport.playing() && transport.playbackRemaining() > 0;
    block.processDropout(streamStart, frames, captureReady_.load(std::memory_order_acquire));
    mailbox_.publish(transport, block.countInPosition(), playingSelection && !transport.playing());
    if (!transport.playing() && transport.countInRemaining() == 0)
        playbackActivity_.release();
}
RecordStates ProjectDocument::recordStates() const {
    RecordStates out;
    for (const auto &t : session_.model().tracks)
        out[t.id] = {session_.recordArmed(t), t.monitorMode == 1 ? Monitor::In : t.monitorMode == 2 ? Monitor::Auto : Monitor::Off};
    return out;
}
bool ProjectDocument::setPhaseNudge(int direction) {
    const int dir = direction < 0 ? -1 : direction > 0 ? 1 : 0;
    if (dir == 0) {
        if (phaseNudgeDirection_ == 0)
            return true;
        phaseNudgeDirection_ = 0;
        if (mailbox_.playing()) {
            const auto tick = std::max<std::int64_t>(0, session_.tickAtSample(mailbox_.position()));
            return session_.setExternalTempoAt(*store_, std::nullopt, tick);
        }
        if (performedTempoActive_) {
            performedTempoActive_ = false;
            return session_.setExternalTempo(*store_, std::nullopt);
        }
        return true;
    }
    if (exporting() || recording_ || landing_ || !mailbox_.playing())
        return false;
    const auto tick = std::max<std::int64_t>(0, session_.tickAtSample(mailbox_.position()));
    const auto shown = view_.current();
    const double baseBpm = (shown && shown->tempo) ? shown->tempo->bpmAt(tick) : 120.0;
    const double nudged = std::clamp(baseBpm * (dir < 0 ? 0.96 : 1.04), 20.0, 999.0);
    if (!session_.setExternalTempoAt(*store_, nudged, tick))
        return false;
    phaseNudgeDirection_ = dir;
    performedTempoActive_ = true;
    return true;
}
bool ProjectDocument::startRecording(std::int64_t insertTick, std::int32_t inputs, bool playing,
                                     std::int64_t deviceLatencySamples, const std::string &recordFolder,
                                     audio::WavFormat format, bool overdub, bool edgeFades,
                                     std::optional<media::FileIdentity> untitledSource) {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_) {
        error_ = recording_ ? "Recording is already running." : "The last take is still being saved.";
        return false;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        error_ = "Wait for the project save before recording.";
        return false;
    }
    if (!session_.deviceFormatReady()) {
        error_ = "Choose a supported sample rate and Buffer Size in Settings > Audio before recording.";
        return false;
    }
    if (performedTempoActive_) {
        phaseNudgeDirection_ = 0;
        performedTempoActive_ = false;
        (void)session_.setExternalTempo(*store_, std::nullopt);
    }
    recordEdgeFades_ = edgeFades;
    if (!recordingActivity_.tryAcquire()) {
        error_ = "Wait for the running render before recording.";
        return false;
    }
    struct ReleaseUnused {
        ProjectDocument &doc;
        ~ReleaseUnused() { if (!doc.recording_ && !doc.landing_) doc.recordingActivity_.release(); }
    } releaseUnused{*this};
    const auto current = view_.current();
    if (!current) {
        error_ = "Recording needs an open project.";
        return false;
    }
    const auto states = recordStates();
    const auto armed = armedTracks(current->tracks, states);
    if (armed.audio.empty() && armed.midi.empty()) {
        if (!automationArmed()) {
            error_ = "Arm a track to record into it.";
            return false;
        }
        if (deviceStopped_.load(std::memory_order_acquire) || !session_.live()) {
            error_ = "Recording needs an active audio device.";
            return false;
        }
        if (!playing && !mailbox_.post(TransportMailbox::Command::Record, insertTick)) {
            error_ = "Transport command queue is full";
            return false;
        }
        captureReady_.store(false, std::memory_order_release);
        recording_ = true;
        session_.setAutomationWriteState(true, true);
        session_.setRecordingForDevices(true);
        error_.clear();
        return true;
    }
    const auto availableInputs = static_cast<std::uint32_t>(std::max(0, inputs));
    const auto stagedAudioInput = [&](std::int64_t id) -> const rows::TrackAudioInput* {
        for (const auto& track : session_.model().tracks)
            if (track.id == id && track.audioInput)
                return &*track.audioInput;
        return nullptr;
    };
    if (availableInputs == 0 && !externalAudioInputs_ &&
        std::any_of(armed.audio.begin(), armed.audio.end(), [&](std::int64_t id) {
            const auto *track = current->findTrack(id);
            return !stagedAudioInput(id) && (!track || track->inputRef != kResamplingInput);
        })) {
        error_ = "The audio device has no inputs to record from. Choose an input device in the Settings' Audio page.";
        return false;
    }
    if (deviceStopped_.load(std::memory_order_acquire) || !session_.live()) {
        error_ = "Recording needs an active audio device.";
        return false;
    }
    engine::AudioRecordingSpec spec;
    // Scrub and Continue prepare the writer before the driver gets Play.
    // While stopped use the actual target, independent of the song start override.
    std::optional<std::int64_t> playingSample;
    if (playing)
        playingSample = mailbox_.desiredPlaying() || !current->tempo ? mailbox_.position()
            : TransportMailbox::locateSample(*current->tempo, insertTick, engineRate_);
    if (current->transport.loopEnabled && !session_.recordingStartsAfterLoop(insertTick, playingSample) &&
        !session_.configureArrangementLoopRecording(spec, error_))
        return false;
    if (!playing && !mailbox_.hasRoom()) {
        error_ = "Transport command queue is full";
        return false;
    }
    std::unique_ptr<MidiRecording> midi;
    if (!armed.midi.empty()) {
        midi = std::make_unique<MidiRecording>();
        midi->tempo = current->tempo;
        midi->overdub = overdub || spec.loop.has_value();
        midi->loop = spec.loop;
        midi->loopBeginTick = current->transport.loopStartTicks;
        midi->loopEndTick = current->transport.loopEndTicks;
        midi->sampleRate = engineRate_;
        midi->tracks.resize(armed.midi.size());
        midi->preview.resize(armed.midi.size());
        const SnapshotReader source(current);
        for (std::size_t i = 0; i < armed.midi.size(); ++i) {
            const auto track = armed.midi[i];
            midi->preview[i].track = track;
            auto &timing = midi->tracks[i];
            if (const auto *node = source.findTrack(track)) {
                timing.filter = engine::midiInputFilter(node->inputRef);
                timing.layout = node->controllerLayout.value_or(ControllerLayout::All);
                timing.quantizeGrid = recordQuantizeGrids(node->recording);
            }
        }
    }
    if ((!armed.audio.empty() || (midi && recordingRecoveryEnabled_ && recordFolder.empty())) &&
        store_->projectFileMoved()) {
        error_ = kProjectMoved;
        return false;
    }
    spec.workFolder = media::projectFolder(*store_);
    if ((!armed.audio.empty() || recordingRecoveryEnabled_) && !recordFolder.empty()) {
        if (recordFolder.find('\0') != std::string::npos) {
            error_ = "Choose a valid recording folder in Settings.";
            return false;
        }
        try {
            spec.workFolder = pathFromUtf8(recordFolder);
        } catch (const std::filesystem::filesystem_error &error) {
            error_ = std::string("Could not read the recording folder. ") + error.what();
            return false;
        }
    }
    spec.sampleRate = static_cast<std::uint32_t>(std::lround(engineRate_));
    spec.maxFrames = static_cast<std::uint32_t>(std::max<std::int32_t>(1, engineFrames_));
    spec.format = format;
    // Two seconds of input between the callback and the writer, at least eight blocks.
    spec.ringFrames = std::max<std::uint32_t>(spec.sampleRate * 2, spec.maxFrames * 8);
    for (const auto id : armed.audio) {
        if (const auto* input = stagedAudioInput(id)) {
            spec.targets.push_back({id, {0, 1}, std::nullopt, engine::RecordingSource::TrackTap, *input});
            continue;
        }
        const auto *track = current->findTrack(id);
        if (track && track->inputRef == kResamplingInput) {
            // Main is on the project's callback clock, the song's delay late. The hardware
            // input's round-trip correction does not apply to this stereo bus.
            spec.targets.push_back({id, {0, 1}, std::nullopt, engine::RecordingSource::MainMix});
            continue;
        }
        const auto channels = track ? channelsForInput(track->inputRef, inputs) : std::span<const std::uint32_t>{};
        if (channels.empty() || std::any_of(channels.begin(), channels.end(), [availableInputs](auto channel) {
                return channel >= availableInputs;
            })) {
            const auto name = shownTrackName(SnapshotReader(current), id);
            error_ = "No available recording input for " + (name.empty() ? std::string("the armed track") : name) +
                     ". Choose an enabled input under Audio From.";
            return false;
        }
        const bool keep = track->recording.keepMonitoringLatency &&
                          recordState(states, id).monitor != Monitor::Off;
        spec.targets.push_back({id, std::vector<std::uint32_t>(channels.begin(), channels.end()),
                                keep ? std::optional<std::int64_t>{0} : std::nullopt});
    }
    std::string why;
    if ((!spec.targets.empty() || midi) && recordingRecoveryEnabled_) {
        if (canRetireUntitled())
            spec.untitledSource = untitledSource;
        const bool viewWasCurrent = view_.storeCurrent(*store_);
        if (!recording::configureRecovery(*store_, spec, why)) {
            error_ = "Recording recovery could not be prepared. " + why;
            return false;
        }
        if (viewWasCurrent) view_.acknowledgeAdvisoryWrite(*store_);
        if (midi) {
            engine::MidiRecoveryPlan mp;
            mp.loop = midi->loop.has_value();
            mp.overdub = midi->overdub;
            mp.loopBeginTick = midi->loopBeginTick;
            mp.loopEndTick = midi->loopEndTick;
            mp.tracks.reserve(midi->tracks.size());
            for (std::size_t i = 0; i < midi->tracks.size(); ++i)
                mp.tracks.push_back({midi->preview[i].track, midi->tracks[i].quantizeGrid.grid,
                                     midi->tracks[i].quantizeGrid.alternate});
            spec.midi = std::move(mp);
        }
    }
    std::vector<std::pair<std::int64_t, std::int64_t>> clearedAuditions;
    clearedAuditions.reserve(armed.audio.size() + armed.midi.size());
    const auto restoreAuditions = [&] {
        for (const auto &[trackId, laneId] : clearedAuditions)
            (void)session_.auditionTakeLane(*store_, trackId, laneId);
    };
    const auto clearAudition = [&](const std::vector<std::int64_t> &tracks) {
        for (const auto id : tracks)
            if (const auto lane = session_.auditionedTakeLane(id)) {
                if (!session_.auditionTakeLane(*store_, id, 0))
                    return false;
                clearedAuditions.emplace_back(id, *lane);
            }
        return true;
    };
    if (!clearAudition(armed.audio) || !clearAudition(armed.midi)) {
        error_ = "Recording did not start: " + session_.error();
        restoreAuditions();
        return false;
    }
    // Clearing a take audition can rebuild the graph. Read all recording
    // clocks from that graph, after the last audition change.
    // A loop pass is corrected too: it reads the shared file the round trip later (loopPassPlacement).
    // Delay compensation sends Main out the song's delay late (a slow device anywhere), and the player
    // plays to what they hear: the input arrives that much later too (SC-694).
    const auto *realized = session_.graph().current();
    const auto *graph = session_.graph().currentGraph();
    const std::int64_t songDelay = (graph && graph->delayCompensation()) ? graph->latencySamples() : 0;
    spec.placementOffsetSamples = deviceLatencySamples + songDelay;
    spec.songDelaySamples = songDelay; // it moves the audio, never the clip's start (recordingPlacementRange)
    for (auto &target : spec.targets) {
        if (target.source == engine::RecordingSource::MainMix) {
            target.placementOffsetSamples = songDelay;
        } else if (target.source == engine::RecordingSource::TrackTap && target.trackTap) {
            const auto tap = realized ? realized->recordingTapFor(target.trackId, *target.trackTap) : engine::kInvalidNode;
            target.placementOffsetSamples = graph && graph->delayCompensation() && tap != engine::kInvalidNode
                ? graph->outputLatencyOf(tap).value_or(std::int64_t{0}) : 0;
        }
    }
    if (midi) {
        for (std::size_t i = 0; i < armed.midi.size(); ++i)
            midi->tracks[i].monitor = session_.midiRecordMonitor(armed.midi[i]);
    }
    if (!spec.targets.empty() && !session_.startRecording(spec, why)) {
        restoreAuditions();
        error_ = "Recording did not start: " + why;
        return false;
    }
    recordingAudio_ = !spec.targets.empty();
    if (midi && recordingRecoveryEnabled_) {
        if (recordingAudio_) {
            midi->recoveryDir = session_.recording().recoveryDirectory();
            midi->recoveryId = session_.recording().recoveryId();
            midi->recoveryProjectUuid = spec.recoveryProjectUuid;
            midi->ownsRecoveryDir = false;
        } else {
            try {
                auto owned = engine::recording_recovery::beginMidiTake(spec, spec.workFolder, spec.recoveryProjectUuid);
                midi->recoveryDir = std::move(owned.directory);
                midi->recoveryId = std::move(owned.owned.plan.recordingId);
                midi->recoveryProjectUuid = std::move(owned.owned.plan.projectUuid);
                midi->recoveryOwnership = std::move(owned.owned.ownership);
                midi->ownsRecoveryDir = true;
            } catch (const std::exception &failure) {
                restoreAuditions();
                error_ = std::string("Recording recovery could not be prepared. ") + failure.what();
                return false;
            }
        }
    }
    if (midi && !session_.startMidiInputCapture(armed.midi, why, midi->overdub)) {
        midi->discardRecovery();
        if (recordingAudio_) {
            session_.recording().stop(true);
            cancelTake_ = true;
            landing_ = true;
            captureReady_.store(true, std::memory_order_release);
        }
        restoreAuditions();
        error_ = "MIDI recording did not start: " + why;
        return false;
    }
    midiRecording_ = std::move(midi);
    captureReady_.store(true, std::memory_order_release);
    if (!playing && !mailbox_.post(TransportMailbox::Command::Record, insertTick)) {
        if (recordingAudio_)
            session_.recording().stop(true);
        if (midiRecording_) {
            midiRecording_->discardRecovery();
            session_.midiInputCapture().stop();
        }
        cancelTake_ = true;
        landing_ = true;
        restoreAuditions();
        error_ = "Transport command queue is full";
        return false;
    }
    recording_ = true;
    dropoutsAtStart_ = deviceDropouts();
    overrunsAtStart_ = processingOverruns();
    dropoutNote_.clear();
    session_.setRecordingForDevices(true); // SC-333
    session_.setAutomationWriteState(automationArmed(), true);
    error_.clear();
    return true;
}
void ProjectDocument::stopRecording() {
    if (!recording_)
        return;
    std::erase_if(stoppedPairs_, [](const StoppedPair &pair) { return pair.owner.expired(); });
    const auto previous = stoppedPairs_.size();
    if (!parameterWrites_.empty()) {
        for (const auto &pending : parameterOps_.pendingGestures()) {
            if (!pending.owner || pending.pairedParameterId.empty()) continue;
            const auto pass = std::ranges::find_if(parameterWrites_, [&](const auto &entry) {
                return entry.second.owner == pending.owner;
            });
            if (pass != parameterWrites_.end() && pass->second.device)
                stoppedPairs_.push_back({pending.owner, *pass->second.device, pending.deviceId,
                                         pending.parameterId, pending.pairedParameterId});
        }
    }
    if (!closeAutomationWrites()) stoppedPairs_.resize(previous);
    if (recordingAudio_)
        session_.recording().stop();
    if (midiRecording_)
        session_.midiInputCapture().stop();
    landing_ = recordingAudio_ || static_cast<bool>(midiRecording_);
    recording_ = false;
    if (!landing_)
        recordingActivity_.release();
    session_.setAutomationWriteState(automationArmed(), false);
    session_.setRecordingForDevices(false);
}
std::span<const LiveMidiTake> ProjectDocument::liveMidiTakes() const noexcept {
    const auto *midi = midiRecording_.get();
    if (!midi && takePublication_ && !takePublication_->outcome.ok)
        midi = takePublication_->midi.get();
    if (!midi || !midi->started || cancelTake_)
        return {};
    return midi->preview;
}
bool ProjectDocument::canRetireUntitled() const noexcept {
    return store_ && store_->ownsCreatedFile();
}
std::optional<media::FileIdentity> ProjectDocument::untitledAtOpen(
    bool create, const engine::recording_recovery::LaunchTake *startupTake) const {
    if (create) {
        std::error_code error;
        return media::readFileIdentity(store_->path(), error);
    }
    // First Save can retire the source. A name or project UUID alone also fits a saved copy.
    if (!startupTake || !startupTake->untitledSource || store_->readOnly() || !store_->fileLease_ ||
        store_->fileLease_->identity() != *startupTake->untitledSource || store_->projectFileMoved() ||
        startupTake->projectUuid.empty() || store_->projectUuid() != startupTake->projectUuid)
        return std::nullopt;
    try {
        // A user may have deferred recovery or saved the unnamed song in place.
        if (deviceCopyIdentity() != startupTake->sourceProject ||
            store_->db().execAndGet(
                "SELECT EXISTS(SELECT 1 FROM history_snapshots WHERE auto=0) OR "
                "EXISTS(SELECT 1 FROM adi_meta WHERE key='untitled.saved_in_place')").getInt() != 0)
            return std::nullopt;
    } catch (const SQLite::Exception &) {
        return std::nullopt;
    }
    return startupTake->untitledSource;
}
bool ProjectDocument::startTakeRecovery(const engine::recording_recovery::LaunchTake &take) {
    if (refuseDuringExport()) return false;
    if (recording_ || landing_ || store_->readOnly()) {
        error_ = store_->readOnly() ? "Project is read-only." : "Finish the current recording first.";
        return false;
    }
    if (!recordingActivity_.tryAcquire()) {
        error_ = "Wait for the background render before recovering a recording.";
        return false;
    }
    const auto project = store_->path();
    try {
        const auto unnamed = untitledAtOpen(false, &take);
        auto work = std::make_unique<RecoveryWork>();
        work->result = std::async(std::launch::async, [project, take, stop = work->stop.get_token()] {
            StoreError opened{};
            auto snapshot = Store::open(project, opened, true);
            if (!snapshot)
                return recording::RecoveryTake{recording::RecoveryStatus::Refused, {}, toString(opened), {}};
            return recording::prepareInterrupted(*snapshot, take.directory.parent_path(), take.directory,
                                                 take.recordingId, stop);
        });
        recoveringUntitled_ = unnamed;
        recoveryWork_ = std::move(work);
        landing_ = true;
        error_.clear();
        return true;
    } catch (const std::exception &failure) {
        recordingActivity_.release();
        error_ = failure.what();
        return false;
    }
}
void ProjectDocument::pollRecording(bool deviceStopped) {
    struct ReleaseSettled {
        ProjectDocument &doc;
        ~ReleaseSettled() {
            if (doc.recording_ || doc.landing_) return;
            // Recovery can finish here or after the audio writer has published.
            // A refused take must keep its original project for a later retry.
            if (const auto source = std::exchange(doc.recoveringUntitled_, std::nullopt);
                source && doc.landed_ && !doc.landed_->warns())
                doc.store_->adoptRecoveredUntitled(*source);
            doc.recordingActivity_.release();
        }
    } releaseSettled{*this};
    if (!recording_ && !landing_)
        return;
    if (takePublication_) {
        pollTakePublication();
        return;
    }
    if (recoveryWork_) {
        if (recoveryWork_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        auto recovered = recoveryWork_->result.get();
        recoveryWork_.reset();
        if (recovered.status == recording::RecoveryStatus::Ready) {
            if (recovered.capture.hasAttachableAudio())
                audioTake_ = std::move(recovered.capture);
            if (recovered.midi)
                midiRecording_ = MidiRecording::fromRecovered(*recovered.midi);
            landTake();
        } else {
            landing_ = false;
            const auto message = recovered.status == recording::RecoveryStatus::AlreadyPlaced
                ? "The interrupted take has already been recovered."
                : "Could not recover the interrupted take. " + recovered.error;
            landed_ = TakeLanded{false, {}, message, false};
        }
        return;
    }
    if (!recordingAudio_ && !midiRecording_) {
        if (deviceStopped)
            stopRecording();
        return;
    }
    if (deviceStopped && midiRecording_)
        session_.finishMidiInputCapture();
    if (midiRecording_)
        midiRecording_->drain(session_.midiInputCapture());
    if (recordingAudio_ && !audioTake_)
        audioTake_ = session_.recording().poll(deviceStopped);
    const bool midiDone = !midiRecording_ || midiRecording_->finished();
    const bool audioDone = !recordingAudio_ || audioTake_.has_value();
    // MIDI completes at Punch Out. Delayed input may still belong to the
    // punch, so let an active audio take collect its own compensated tail.
    const bool collectingTail = !deviceStopped && recordingAudio_ && !audioDone && midiRecording_ &&
        midiRecording_->state == engine::MidiCaptureState::Complete && midiRecording_->punchWindow.out &&
        session_.recording().acceptedFrames() > 0;
    if ((midiRecording_ && midiDone && !collectingTail) || (recordingAudio_ && audioDone))
        stopRecording();
    if (midiDone && audioDone) {
        captureReady_.store(false, std::memory_order_release);
        recording_ = false;
        session_.setAutomationWriteState(automationArmed(), false);
        session_.setRecordingForDevices(false);
        landTake();
    }
}
std::optional<ProjectDocument::TakeLanded> ProjectDocument::takeLanded() {
    auto out = std::move(landed_);
    landed_.reset();
    if (out && !dropoutNote_.empty())
        out->message += std::exchange(dropoutNote_, std::string());
    return out;
}
std::optional<int> ProjectDocument::deviceDropouts() const {
    if (!deviceDropoutCount)
        return std::nullopt;
    const int count = deviceDropoutCount();
    return count < 0 ? std::nullopt : std::optional<int>(count);
}
std::optional<int> ProjectDocument::processingOverruns() const {
    if (!processingOverrunCount)
        return std::nullopt;
    const int count = processingOverrunCount();
    return count < 0 ? std::nullopt : std::optional<int>(count);
}
namespace {
// A length or a song position in minutes, seconds and tenths: "1:23.4".
std::string recordedTime(std::uint64_t frames, std::uint32_t sampleRate) {
    if (sampleRate == 0)
        return "0:00.0";
    const auto tenths = (frames * 10 + sampleRate / 2) / sampleRate;
    const auto seconds = tenths / 10;
    auto text = std::to_string(seconds / 60) + ":";
    if (seconds % 60 < 10)
        text += "0";
    return text + std::to_string(seconds % 60) + "." + std::to_string(tenths % 10);
}
// A length: milliseconds below ten seconds, else as recordedTime.
std::string recordedLength(std::uint64_t frames, std::uint32_t sampleRate) {
    if (sampleRate == 0 || frames >= 10ULL * sampleRate)
        return recordedTime(frames, sampleRate);
    return std::to_string((frames * 1000 + sampleRate / 2) / sampleRate) + " ms";
}
// ADR-0271 d13: a gap a slow disk left in the take is said when the take lands.
std::string recordingGaps(const engine::AudioRecordingResult &r) {
    const engine::RecordedGap *first = nullptr;
    std::size_t count = 0;
    std::uint64_t silent = 0;
    for (const auto &gap : r.gaps())
        if (gap.diskBacklog) {
            if (first == nullptr) first = &gap;
            ++count;
            silent += gap.frames;
        }
    if (first == nullptr) return {};
    const auto at = static_cast<std::uint64_t>(std::max<std::int64_t>(0, first->timelineStartSample));
    const auto times = count == 1 ? std::string("once") : std::to_string(count) + " times";
    return " The disk could not keep up " + times + ": " + recordedLength(silent, r.sampleRate) +
           (count == 1 ? " of input is silence in the take, at " : " of input in all is silence in the take, the first at ") +
           recordedTime(at, r.sampleRate) + " in the song.";
}
std::string recordingFailure(const engine::AudioRecordingResult &r) {
    using F = engine::RecordingFailure;
    switch (r.failure) {
    case F::None: return {};
    case F::Overflow: return "the input came faster than it could be written, and the take was stopped";
    case F::DiskFull:
        return "the recording drive was nearly full, so recording stopped after " + recordedLength(r.frames, r.sampleRate);
    case F::MissingInput: return "the audio device did not deliver the input channels the track records from";
    case F::BlockSize: return "the audio device changed its block size while recording";
    case F::Discontinuity: return "the audio stream jumped while recording (a locate, a loop or a device change)";
    case F::Cancelled: return "the recording was cancelled";
    case F::Io:
        if (r.hasAttachableAudio())
            return "writing to disk failed after " + recordedLength(r.frames, r.sampleRate);
        return "the take could not be written to disk" + (r.error.empty() ? std::string() : " (" + r.error + ")");
    case F::NoFrames: return "nothing was recorded";
    case F::InvalidCapture: return "the capture was not valid" + (r.error.empty() ? std::string() : " (" + r.error + ")");
    case F::PassLimit: return "the loop recorded more passes than a take can hold";
    }
    return r.error;
}
std::string recordingGapNotice(const engine::AudioRecordingResult &recorded) {
    std::string notice;
    for (const auto& gap : recorded.gaps()) {
        if (gap.diskBacklog) continue;
        notice += " " + std::to_string(gap.frames) + (gap.frames == 1 ? " frame" : " frames") +
                  " of audio lost at take frame " + std::to_string(gap.sourceStartFrame) +
                  " and replaced with silence.";
    }
    return notice;
}
std::string midiRecordingFailure(engine::MidiCaptureState state) {
    using State = engine::MidiCaptureState;
    switch (state) {
    case State::InputReset: return "the MIDI input was reset";
    case State::Discontinuity: return "the MIDI recording clock jumped";
    case State::Overflow: return "the MIDI recording buffer filled";
    case State::DeviceStopped: return "the MIDI recording device stopped";
    default: return {};
    }
}
std::string retainedCaptureLocation(const engine::AudioRecordingResult &result) {
    const auto &original = result.recovered() ? result.recoverySource() : result.directory();
    return " Look for the recorded WAV files in " + media::pathUtf8(original) + ".";
}
// SC-679: the tracks a take lost, as their headers show them: "3 Audio" and "4 Audio".
std::string quotedTrackNames(const std::vector<std::string> &names) {
    std::string list;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i != 0)
            list += i + 1 == names.size() ? " and " : ", ";
        list += "\"" + (names[i].empty() ? std::string("Take") : names[i]) + "\"";
    }
    return list;
}
std::string recordedTakeMessage(std::size_t clips, const std::string &audioProblem,
                                const std::string &midiProblem, bool hasAudio, bool hasMidi,
                                const std::string &audioLocation = {}) {
    auto message = clips == 1 ? std::string("Recorded one take.")
                              : "Recorded " + std::to_string(clips) + " takes.";
    if (!audioProblem.empty())
        message = hasAudio ? "Kept the audio recorded before the interruption: " + audioProblem + "."
                           : message + " Audio recording ended: " + audioProblem + "." + audioLocation;
    if (!midiProblem.empty())
        message += (hasMidi ? " MIDI recording ended: " : " MIDI was not kept: ") + midiProblem + ".";
    return message;
}
constexpr auto captureMidiHint = " Try Capture MIDI for recent input. With playback stopped, it starts at the cursor.";
std::string attachmentFailure(const engine::AudioRecordingResult &recorded, const std::string &error) {
    return "Could not add the recorded take. " + error + "." + recordingGapNotice(recorded) +
           recordingGaps(recorded) + retainedCaptureLocation(recorded);
}
std::vector<recording::ClipIds> takeClipIds(RowIds &rows, const SnapshotReader &current,
                                           const engine::AudioRecordingResult &take) {
    // The displayed track name supplies both the clip name and the audio filename.
    // Allocate past the IDs still held by remarks as well as existing rows (DF-E16).
    std::vector<recording::ClipIds> ids;
    ids.reserve(take.tracks.size());
    for (const auto &track : take.tracks) {
        auto name = shownTrackName(current, track.trackId);
        ids.push_back({rows.next("clips"), rows.next("media_files"),
                       name.empty() ? std::string("Take") : name, std::move(name)});
    }
    return ids;
}
} // namespace
// For an empty or cancelled capture, report if the system refuses to remove its private directory.
std::string ProjectDocument::discardTake(engine::AudioRecordingResult &result) {
    const auto refused = result.discard();
    if (!refused)
        return {};
    return " Its recorded files could not be removed (" + refused.message() + "); they stay in " +
           media::pathUtf8(result.directory()) + ".";
}
void ProjectDocument::finishMidiTake(const MidiRecording &midi, const recording::RecordingEdit &edit,
                                      const SubmitResult &committed, TakeLanded &outcome) {
    std::vector<recording::MidiRecordQuantize> targets;
    bool keptInTakeLane = false;
    for (std::size_t i = 0; i < edit.midiLandings.size(); ++i) {
        const auto &landing = edit.midiLandings[i];
        outcome.clips.push_back(landing.clip);
        keptInTakeLane = keptInTakeLane || landing.inTakeLane;
        if (midi.loop || midi.recoveredTake)
            continue; // Loop and recovered Rec-Q stay inside the single commit step.
        const auto &span = midi.preview[i];
        const auto grids = midi.tracks[i].quantizeGrid;
        if (grids.grid != 0 && !landing.noteIds.empty())
            targets.push_back({landing.clip, landing.sourceStart, span.start, span.end - span.start, grids, landing.noteIds});
    }
    if (keptInTakeLane)
        outcome.message += " Kept overdub in a Take Lane where merging would change other material.";
    if (targets.empty())
        return;
    auto quantized = recording::prepareRecordQuantize(*store_, targets);
    std::string problem;
    if (!quantized.ok) {
        problem = std::move(quantized.error);
    } else if (!quantized.requests.empty()) {
        if (committed.seqs.empty() || !quantized.options.expectHead ||
            *quantized.options.expectHead != committed.seqs.back()) {
            problem = "the project changed after recording";
        } else {
            const auto snapped = ops_.commitPrepared(std::move(quantized), notes::commitDiff);
            if (!snapped)
                problem = snapped.error;
        }
    }
    if (!problem.empty())
        outcome.message += " Record Quantize could not be applied: " + problem + ".";
}
ProjectDocument::TakeLanded ProjectDocument::commitMidiTake(MidiRecording &midi, const std::string &audioProblem,
                                                            const std::string &audioLocation,
                                                            std::string *midiRefusal, bool retainAudioRecovery) {
    const auto fail = [&](const std::string &why) -> TakeLanded {
        if (midiRefusal)
            *midiRefusal = why;
        auto message = "Could not add the recorded take. " + why + ".";
        if (!audioProblem.empty())
            message += " Audio recording ended: " + audioProblem + ".";
        message += audioLocation;
        if (!audioProblem.empty() && !store_->readOnly() && midi.canTryCapture(session_))
            message += captureMidiHint;
        return {false, {}, std::move(message), false};
    };
    TakeLanded outcome;
    try {
        if (midi.recoveredTake && !midi.loop)
            for (std::size_t i = 0; i < midi.tracks.size(); ++i)
                midi.quantizePass(midi.tracks[i], midi.preview[i].start);
        RowIds rows(store_->db());
        const auto placement = midi.placements(rows, SnapshotReader(view_.current()));
        auto edit = midi.loop ? recording::prepareMidiLoopOverdub(*store_, placement.loopPasses, midi.sampleRate)
                              : recording::prepareMidiLinearCommit(*store_, placement.linear(), midi.sampleRate);
        if (!edit.ok)
            return fail(edit.error);
        if (edit.requests.empty()) {
            midi.discardRecovery();
            outcome.message = "No MIDI notes or controllers were recorded.";
            if (!audioProblem.empty())
                outcome.message += " Audio recording ended: " + audioProblem + "." + audioLocation;
            if (const auto problem = midiRecordingFailure(midi.state); !problem.empty())
                outcome.message += " MIDI recording ended: " + problem + ".";
            return outcome;
        }
        if (!midi.recoveryId.empty()) {
            if (midi.ownsRecoveryDir) {
                edit.attachMidiRecovery(midi.recoveryId, midi.recoveryProjectUuid, midi.recoveryDir,
                                        std::move(midi.recoveryOwnership), midi.recoveredTake);
                midi.ownsRecoveryDir = false;
            } else {
                // When audio failed temporarily, keep it recoverable with a MIDI-only receipt
                // so retries never duplicate MIDI; unplaceable audio retires the take.
                edit.attachMidiRecovery(midi.recoveryId, midi.recoveryProjectUuid, {}, {},
                                        midi.recoveredTake, retainAudioRecovery);
            }
        }
        outcome.clips.reserve(edit.midiLandings.size());
        outcome.message = midi.recoveredTake
            ? std::string(midi.loop ? "Recovered the interrupted MIDI loop recording."
                                    : "Recovered the interrupted MIDI recording.")
            : recordedTakeMessage(edit.midiLandings.size(), audioProblem,
                                  midiRecordingFailure(midi.state), false, true, audioLocation);
        if (midi.recoveredWithoutAudio)
            outcome.message += " None of its audio could be recovered.";
        const auto committed = ops_.commitPrepared(edit.requests, [&](Store &store, Actor actor) {
            return recording::commit(store, edit, actor);
        });
        if (!committed)
            return fail(committed.error);
        finishMidiTake(midi, edit, committed, outcome);
    } catch (const std::exception &error) {
        return fail(error.what());
    }
    outcome.ok = true;
    synchronise();
    return outcome;
}
ProjectDocument::TakeLanded ProjectDocument::keepMidiWithoutAudio(MidiRecording &midi,
                                                                  const engine::AudioRecordingResult &recorded,
                                                                  const std::string &reason, bool outsideRange) {
    const auto location = retainedCaptureLocation(recorded);
    std::string midiRefusal;
    auto outcome = commitMidiTake(midi, {}, location, &midiRefusal, !outsideRange);
    if (!outcome.ok) {
        outcome.message = attachmentFailure(recorded, reason);
        if (!midiRefusal.empty()) {
            outcome.message += " The MIDI could not be added. " + midiRefusal + ".";
            if (!store_->readOnly() && midi.canTryCapture(session_))
                outcome.message += captureMidiHint;
        }
        return outcome;
    }
    if (outsideRange)
        outcome.message += " Audio stayed in the recording folder because " + reason + "." + location;
    else
        outcome.message += " The MIDI was added. The audio could not be added: " + reason + "." +
                           recordingGapNotice(recorded) + recordingGaps(recorded) + location;
    outcome.audioRefused = true;
    return outcome;
}
bool ProjectDocument::canCaptureMidi() const noexcept {
    return !store_->readOnly() && !exporting() && !recording_ && !landing_ &&
           !(saveJob_ && !saveJob_->terminal()) && !trackRender_ && session_.midiHistoryAvailable();
}

ProjectDocument::TakeLanded ProjectDocument::captureRecentMidi(std::int64_t positionTick, bool playing) {
    TakeLanded outcome;
    if (refuseDuringExport()) {
        outcome.message = error_;
        return outcome;
    }
    if (recording_ || landing_) {
        outcome.message = "Finish Arrangement Record before using Capture MIDI.";
        return outcome;
    }
    if (saveJob_ && !saveJob_->terminal()) {
        outcome.message = "Wait for the project save before using Capture MIDI.";
        return outcome;
    }
    if (trackRender_) {
        outcome.message = "Wait for the track render before using Capture MIDI.";
        return outcome;
    }
    std::vector<engine::MidiMemorySnapshot> histories;
    if (!session_.readMidiHistories(histories, outcome.message)) return outcome;
    std::erase_if(histories, [this](const auto& history) {
        if (std::any_of(history.events.begin(), history.events.end(), [](const auto& event) {
                return capture::canStartCapture(event.event);
            })) return false;
        session_.consumeMidiHistories(std::span(&history, 1));
        return true;
    });
    if (histories.empty()) {
        outcome.message = "No new MIDI notes or controllers to capture.";
        return outcome;
    }
    try {
        const auto first = std::min_element(histories.begin(), histories.end(), [](const auto& a, const auto& b) {
            return a.events.front().sample < b.events.front().sample;
        })->events.front().sample;
        const auto latest = std::max_element(histories.begin(), histories.end(), [](const auto& a, const auto& b) {
            return a.endSample < b.endSample;
        })->endSample;
        auto start = std::max<std::int64_t>(0, positionTick);
        if (playing) {
            const edit::TimeMap time(store_->db());
            const auto now = time.nanos(start);
            const double ago = static_cast<double>(latest - first) * 1e9 / histories.front().sampleRate;
            start = ago >= static_cast<double>(now) ? 0 : time.ticks(now - std::llround(ago));
        }
        RowIds rows(store_->db());
        const SnapshotReader current(view_.current());
        std::vector<capture::MidiSpec> specs;
        for (const auto& history : histories) {
            std::set<std::uint64_t> held;
            for (const auto& remembered : history.events) {
                const auto& event = remembered.event;
                if (event.type == engine::EventType::NoteOn) held.insert(event.noteId);
                else if (event.type == engine::EventType::NoteOff) held.erase(event.noteId);
            }
            auto name = shownTrackName(current, history.trackId);
            auto& spec = specs.emplace_back();
            spec.clip = rows.next("clips");
            spec.positionTicks = start;
            spec.firstSample = first;
            spec.endSample = held.empty() ? history.events.back().sample + 1 : history.endSample;
            if (!name.empty()) spec.name = std::move(name);
            spec.liveHistory = true;
        }
        auto prepared = capture::prepareMidiBatch(*store_, histories, specs, outcome.message);
        if (!prepared) return outcome;
        const auto committed = ops_.commitPrepared(prepared->requests, [&](Store& store, Actor) {
            return capture::commitMidi(store, *prepared);
        });
        if (!committed) {
            outcome.message = committed.error;
            return outcome;
        }
        session_.consumeMidiHistories(histories);
        synchronise();
        for (const auto& spec : specs) outcome.clips.push_back(spec.clip);
        outcome.ok = true;
        outcome.message = outcome.clips.size() == 1 ? "Captured one MIDI clip." :
            "Captured " + std::to_string(outcome.clips.size()) + " MIDI clips.";
    } catch (const std::exception& exception) {
        outcome.message = exception.what();
    }
    return outcome;
}

void ProjectDocument::landTake() {
    auto audio = std::move(audioTake_);
    audioTake_.reset();
    auto midi = std::move(midiRecording_);
    recordingAudio_ = false;
    // Dropouts the device counted while the take ran: input that never reached ADI, said with the take.
    const auto dropoutsBefore = std::exchange(dropoutsAtStart_, std::nullopt);
    const auto overrunsBefore = std::exchange(overrunsAtStart_, std::nullopt);
    dropoutNote_.clear();
    const bool reportedLoss = audio &&
        std::ranges::any_of(audio->gaps(), [](const auto &gap) { return !gap.diskBacklog; });
    if (const auto dropoutsAfter = deviceDropouts();
        audio && !reportedLoss && dropoutsBefore && dropoutsAfter && *dropoutsAfter > *dropoutsBefore) {
        const auto count = *dropoutsAfter - *dropoutsBefore;
        dropoutNote_ = count == 1 ? std::string(" The audio device reported a dropout while recording, so part of the "
                                                "take may be missing.")
                                  : " The audio device reported " + std::to_string(count) +
                                        " dropouts while recording, so parts of the take may be missing.";
    }
    // Not the device's fault: the computer took longer than a buffer's time to process audio.
    if (const auto overrunsAfter = processingOverruns();
        audio && !reportedLoss && overrunsBefore && overrunsAfter && *overrunsAfter > *overrunsBefore) {
        const auto count = *overrunsAfter - *overrunsBefore;
        dropoutNote_ += count == 1 ? std::string(" The computer fell behind processing audio once while recording, "
                                                 "so part of the take may be missing.")
                                   : " The computer fell behind processing audio " + std::to_string(count) +
                                         " times while recording, so parts of the take may be missing.";
    }
    if (std::exchange(cancelTake_, false)) {
        dropoutNote_.clear();
        landing_ = false;
        if (midi)
            midi->discardRecovery();
        if (audio) {
            const auto kept = discardTake(*audio);
            if (!kept.empty())
                landed_ = TakeLanded{false, {}, "The cancelled take was not kept." + kept, false};
        }
        return;
    }

    const auto audioProblem = audio ? recordingFailure(*audio) : std::string{};
    auto midiProblem = midi ? midiRecordingFailure(midi->state) : std::string{};
    const bool hasAudio = audio && audio->hasAttachableAudio();
    const bool hasMidi = midi && midi->started;
    if (hasMidi && (midi->loop || midi->recoveredTake))
        for (std::size_t i = 0; i < midi->tracks.size(); ++i)
            midi->quantizePass(midi->tracks[i], midi->preview[i].start);
    if (hasAudio && audio->loopSpec()) {
        // Loop recording uses its per-pass Undo groups. The staged linear
        // publisher cannot build the rolling main-lane and take-lane images.
        landing_ = false;
        TakeLanded outcome;
        std::vector<std::int64_t> lastPassClips;
        const auto capturedPasses = audio->passes();
        std::vector<bool> heardPasses(capturedPasses.size());
        bool unplacedTrack = false, committedTake = false;
        std::vector<std::string> unplacedNames;
        const auto refuse = [&](const std::string &reason) {
            landed_ = hasMidi && !committedTake ? keepMidiWithoutAudio(*midi, *audio, reason)
                                                : TakeLanded{false, {}, attachmentFailure(*audio, reason), false};
        };
        try {
            RowIds rows(store_->db());
            const SnapshotReader current(view_.current());
            std::vector<recording::LoopTrackIds> loopIds;
            loopIds.reserve(audio->tracks.size());
            lastPassClips.reserve(audio->tracks.size());
            for (const auto &track : audio->tracks) {
                recording::LoopTrackIds target{rows.next("media_files"), {}, shownTrackName(current, track.trackId)};
                target.passes.reserve(capturedPasses.size());
                const auto offset = track.placementOffsetSamples.value_or(audio->placementOffsetSamples);
                std::optional<std::int64_t> last;
                for (std::size_t pass = 0; pass < capturedPasses.size(); ++pass) {
                    target.passes.push_back({rows.next("lanes"), rows.next("clips"), {}});
                    if (engine::loopPassPlacement(capturedPasses[pass], audio->frames, offset)) {
                        heardPasses[pass] = true;
                        last = target.passes.back().clip;
                    }
                }
                if (last) lastPassClips.push_back(*last);
                else unplacedNames.push_back(target.trackName);
                loopIds.push_back(std::move(target));
            }
            const auto placement = hasMidi ? midi->placements(rows, current) : MidiRecording::Placement{};
            auto edit = recording::prepareLoopCommit(*store_, *audio, loopIds, {}, placement.loopPasses, recordEdgeFades_);
            if (!edit.ok) {
                refuse(edit.error);
                return;
            }
            unplacedTrack = edit.audioOutsidePunch;
            const auto committed = ops_.commitPrepared(edit.requests, [&](Store &store, Actor actor) {
                return recording::commit(store, edit, actor);
            });
            if (!committed) {
                refuse(committed.error);
                return;
            }
            committedTake = true;
            if (hasMidi)
                finishMidiTake(*midi, edit, committed, outcome);
        } catch (const std::exception &error) {
            refuse(error.what());
            return;
        }
        synchronise();
        // The last partial pass may have left other main-lane clips. Select
        // its audible copy by the same placement and source range as the take.
        try {
            SQLite::Statement main(store_->db(),
                                   "SELECT c.id FROM clips p JOIN audio_clips pa ON pa.clip_id=p.id "
                                   "JOIN clips c ON c.track_id=p.track_id AND c.lane_id IS NULL "
                                   "AND c.time_base=p.time_base AND c.pos_ticks IS p.pos_ticks AND c.length_ticks IS p.length_ticks "
                                   "AND c.pos_ns IS p.pos_ns AND c.length_ns IS p.length_ns "
                                   "JOIN audio_clips a ON a.clip_id=c.id AND a.media_id=pa.media_id "
                                   "AND a.src_start_frames=pa.src_start_frames WHERE p.id=?" +
                                   engine::excludeSlotClips(store_->db(), "c.id"));
            for (const auto id : lastPassClips) {
                main.bind(1, id);
                if (main.executeStep())
                    outcome.clips.push_back(main.getColumn(0).getInt64());
                main.reset();
            }
        } catch (const SQLite::Exception &) {
            // The take is committed even if finding its selection fails.
        }
        if (const auto snapshot = view_.current(); snapshot && audio->preview) {
            try {
                waveforms_.seedRecording(*snapshot, outcome.clips, *audio->preview);
            } catch (const std::exception &) {
                // The committed clip's waveform can still be read from the file.
            }
        }
        outcome.ok = true;
        const auto midiPlacementNotice = std::move(outcome.message);
        const auto passes = std::count(heardPasses.begin(), heardPasses.end(), true);
        outcome.message = passes == 1 ? "Recorded one pass of the loop."
                                      : "Recorded " + std::to_string(passes) + " passes of the loop, a take each.";
        if (passes == 0 && hasMidi) outcome.message = "Recorded MIDI in the loop.";
        if (audio->recovered()) outcome.message = "Recovered the interrupted loop recording.";
        if (unplacedTrack) {
            // SC-679: a track with nothing in any pass lost the sound of every pass, and the window shows it.
            const auto passCount = capturedPasses.size();
            outcome.message += " The sound of " +
                               (passCount == 1 ? std::string("pass 1")
                                : passCount == 2 ? std::string("passes 1 and 2")
                                                 : "passes 1 to " + std::to_string(passCount)) +
                               " on " + quotedTrackNames(unplacedNames) +
                               " is missing: after latency compensation, none of it lies within the take." +
                               retainedCaptureLocation(*audio);
            outcome.audioRefused = true;
        }
        if (!audio->recoveryWarning().empty()) outcome.message += " " + audio->recoveryWarning();
        if (!audioProblem.empty())
            outcome.message += " Capture stopped because " + audioProblem + ".";
        if (!midiProblem.empty())
            outcome.message += " MIDI recording ended because " + midiProblem + ".";
        outcome.message += recordingGapNotice(*audio);
        outcome.message += recordingGaps(*audio);
        outcome.message += midiPlacementNotice;
        landed_ = std::move(outcome);
        return;
    }
    if (hasAudio) {
        landing_ = true;
        try {
            takePublication_ = std::make_unique<TakePublication>();
            auto &take = *takePublication_;
            take.recorded = std::move(*audio);
            if (hasMidi)
                take.midi = std::move(midi);
            take.midiProblem = std::move(midiProblem);
            if (store_->projectFileMoved()) throw std::runtime_error(kProjectMoved);
            take.startStaging(media::projectFolder(*store_));
        } catch (const std::exception &error) {
            const auto publication = std::move(takePublication_);
            const auto &recorded = publication ? publication->recorded : *audio;
            auto *played = publication && publication->midi ? publication->midi.get() : hasMidi ? midi.get() : nullptr;
            landing_ = false;
            landed_ = played ? keepMidiWithoutAudio(*played, recorded, error.what())
                             : TakeLanded{false, {}, attachmentFailure(recorded, error.what()), false};
        }
        return;
    }

    landing_ = false;
    using Failure = engine::RecordingFailure;
    const bool discardAudio = audio && (audio->failure == Failure::Cancelled || audio->failure == Failure::NoFrames);
    const bool retainAudio = audio && !discardAudio && !audio->directory().empty();
    const auto audioLocation = discardAudio ? discardTake(*audio) :
                               retainAudio ? retainedCaptureLocation(*audio) : std::string{};
    if (hasMidi) {
        landed_ = commitMidiTake(*midi, audioProblem, audioLocation);
        return;
    }
    if (midi)
        midi->discardRecovery();
    const auto reason = !audioProblem.empty() ? audioProblem : !midiProblem.empty() ? midiProblem : "nothing was recorded";
    landed_ = TakeLanded{false, {}, (retainAudio ? "Recording stopped because " : "The take was not kept: ") +
                                  reason + "." + audioLocation, false};
}
void ProjectDocument::pollTakePublication() {
    auto &take = *takePublication_;
    const auto finish = [&](TakeLanded outcome) {
        landed_ = std::move(outcome);
        takePublication_.reset();
        landing_ = false;
    };
    const auto refuse = [&](const std::string &error) {
        finish(take.midi ? keepMidiWithoutAudio(*take.midi, take.recorded, error)
                         : TakeLanded{false, {}, attachmentFailure(take.recorded, error), false});
    };
    const auto keepPlaceableMidi = [&](const std::string &reason) {
        finish(keepMidiWithoutAudio(*take.midi, take.recorded, reason, true));
    };
    const auto ready = [](auto &task) { return task.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
    const auto preparePlacement = [&] {
        RowIds rows(store_->db());
        const SnapshotReader current(view_.current());
        take.ids = takeClipIds(rows, current, take.recorded);
        auto midi = take.midi ? take.midi->placements(rows, current) : MidiRecording::Placement{};
        take.outcome.clips.clear();
        take.outcome.clips.reserve(take.ids.size() + midi.linear().size());
        return midi;
    };
    try {
        if (take.cleanup.valid()) {
            if (!ready(take.cleanup))
                return;
            const auto warning = take.cleanup.get();
            if (!warning.empty())
                take.outcome.message += " " + warning;
            finish(std::move(take.outcome));
            return;
        }
        if (take.staging.valid()) {
            if (!ready(take.staging))
                return;
            take.staged = take.staging.get();
            if (!take.staged.ok) {
                refuse(take.staged.error);
                return;
            }
            const auto midi = preparePlacement();
            auto edit = recording::prepareStagedCommit(*store_, take.staged, take.ids, midi.linear(),
                                                       take.recorded.placementOffsetSamples, recordEdgeFades_);
            if (!edit.ok) {
                if (edit.audioOutsidePunch && take.midi)
                    keepPlaceableMidi(edit.error);
                else
                    refuse(edit.error);
                return;
            }
            take.publication = std::async(std::launch::async, [edit = std::move(edit), stop = take.stop.get_token()]() mutable {
                edit.ok = recording::publishStagedTake(edit, stop);
                return std::move(edit);
            });
            return;
        }
        if (!ready(take.publication))
            return;
        auto edit = take.publication.get();
        if (edit.ok && edit.options.expectHead && *edit.options.expectHead != OpJournal(*store_).headSeq()) {
            const auto midi = preparePlacement();
            const auto refreshed = recording::refreshStagedCommit(*store_, take.staged, edit, take.ids, midi.linear(),
                                                                  take.recorded.placementOffsetSamples, recordEdgeFades_);
            if (refreshed == recording::StagedRefresh::restage && !take.retried) {
                if (store_->projectFileMoved()) throw std::runtime_error(kProjectMoved);
                take.retried = true;
                take.startStaging(media::projectFolder(*store_));
                return;
            }
            edit.ok = refreshed == recording::StagedRefresh::ready;
        }
        if (!edit.ok) {
            if (edit.audioOutsidePunch && take.midi)
                keepPlaceableMidi(edit.error);
            else
                refuse(edit.error);
            return;
        }
        take.outcome.clips.insert(take.outcome.clips.begin(), edit.placedAudioClips.begin(), edit.placedAudioClips.end());
        take.outcome.message = recordedTakeMessage(take.outcome.clips.size() + edit.midiLandings.size(), recordingFailure(take.recorded),
                                                   take.midiProblem, true, take.midi != nullptr);
        if (take.recorded.recovered()) take.outcome.message = "Recovered the interrupted audio recording.";
        take.outcome.message += recordingGapNotice(take.recorded);
        if (!take.recorded.recoveryWarning().empty()) take.outcome.message += " " + take.recorded.recoveryWarning();
        take.outcome.message += recordingGaps(take.recorded);
        const auto skippedAudioTracks = take.ids.size() - edit.placedAudioClips.size();
        if (skippedAudioTracks > 0) {
            // SC-679: the take lost these tracks' audio, and the window shows it.
            std::vector<std::string> skipped;
            for (const auto &target : take.ids)
                if (std::find(edit.placedAudioClips.begin(), edit.placedAudioClips.end(), target.clip) ==
                    edit.placedAudioClips.end())
                    skipped.push_back(target.trackName);
            take.outcome.message += " A piece of the take is missing: the audio of " + quotedTrackNames(skipped);
            take.outcome.audioRefused = true;
            if (take.recorded.punchWindow().active())
                take.outcome.message += skippedAudioTracks == 1 ? " fell outside its compensated punch range."
                                                                : " fell outside their compensated punch ranges.";
            else
                take.outcome.message += " fell before the song's start after latency compensation.";
            take.outcome.message += retainedCaptureLocation(take.recorded);
        }
        const auto committed =
            ops_.commitPrepared(edit.requests, [&](Store &store, Actor actor) { return recording::commit(store, edit, actor); });
        if (!committed) {
            refuse(committed.error);
            return;
        }
        take.outcome.ok = true;
        if (take.midi)
            finishMidiTake(*take.midi, edit, committed, take.outcome);
        synchronise();
        if (const auto snapshot = view_.current(); snapshot && take.recorded.preview) {
            try {
                waveforms_.seedRecording(*snapshot, take.outcome.clips, *take.recorded.preview);
            } catch (const std::exception &) {
                // The committed clip's waveform can still be read from the file.
            }
        }
        take.staged = {}; // The edit still owns staging until the cleanup worker releases it.
        take.cleanup = std::async(std::launch::async, [edit = std::move(edit)]() mutable {
            auto warning = recording::cleanupStagedTake(edit);
            edit = {};
            return warning;
        });
    } catch (const std::exception &error) {
        if (!take.outcome.ok) {
            refuse(error.what());
            return;
        }
        take.outcome.message += " Could not clean up the private recording." + retainedCaptureLocation(take.recorded);
        finish(std::move(take.outcome));
    }
}
} // namespace adi::ui
