// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/audio_recording.hpp"
#include "adi/media/publish_file.hpp"
#include <span>
#include <string_view>
#include <vector>

namespace adi::engine::recording_recovery {
// Versioned, immutable pre-capture intent. Target i owns only take-i.wav; no
// serialized path is ever resolved. First accepted placement is separate from
// this prepared phase because count-in can finish after begin() returns.
struct TakePlan {
    std::string recordingId, projectUuid;
    std::string sourceProject; // resolved SQLite path, metadata only while parsed
    std::uint32_t sampleRate = 0;
    audio::WavFormat format = audio::WavFormat::Float32;
    std::int64_t placementOffsetSamples = 0;
    std::int64_t songDelaySamples = 0; // schema 3 only; earlier plans had none
    std::vector<RecordingTarget> targets;
    std::optional<AudioRecordingLoop> loop;
    std::vector<media::FileIdentity> identities; // exact target order
    std::optional<MidiRecoveryPlan> midi; // schema 4 only
};
struct OwnedPlan {
    TakePlan plan;
    // Held by live capture AND inactive inspection. Never replace owner.lock;
    // its exclusive native lease is released only after the owned work ends.
    std::shared_ptr<media::ProjectFileLease> ownership;
    std::string warning; // publication succeeded; directory sync was advisory
};
struct LaunchTake {
    std::filesystem::path directory;
    std::string sourceProject,projectUuid,recordingId;
    std::vector<std::int64_t> tracks;
    std::string projectName{}, trackNames{};
    bool hasAudio = false;
    std::optional<media::FileIdentity> untitledSource{};
};

// Register before any audio is accepted. The process shares a single native
// session marker. A launch sweep only reads markers it can lease exclusively.
[[nodiscard]] std::string registerLaunchTake(const std::filesystem::path&,const TakePlan&,
                                             std::optional<media::FileIdentity> untitledSource = {});
void forgetLaunchTake(std::string_view recordingId) noexcept;
// A fresh installation can open its song without waiting for a recovery sweep.
[[nodiscard]] bool hasLaunchRegistry();
[[nodiscard]] std::vector<LaunchTake> findLaunchTakes();

// Owner/worker only, never the callback. Throw on invalid data or pre-publication
// failure. directory must be a canonical, privately reserved ordinary directory
// containing exactly the freshly created standard take-i.wav files. Their
// writers may be open. begin publishes take.json before capture is admitted.
[[nodiscard]] OwnedPlan begin(const AudioRecordingSpec&,
                             const std::filesystem::path& directory,
                             std::string_view projectUuid);
// The caller holds OwnedPlan::ownership throughout these calls. start.json is
// immutable: an identical repeat is allowed, a different ID/sample is refused.
// Missing start metadata throws: absence means capture never established its
// placement, and is not guessed from an arm-time transport position.
struct TakeStart {
    std::int64_t sample = 0;
    RecordingPunchWindow punch;
    bool operator==(const TakeStart&) const = default;
};
[[nodiscard]] TakeStart readStart(const std::filesystem::path& directory, std::string_view recordingId);
// A nonempty return is an advisory directory durability warning, not failure.
// File data sync must succeed before publication. No physical-audio durability
// or bounded power-loss window is claimed by persisting this metadata alone.
[[nodiscard]] std::string writeStart(const std::filesystem::path& directory,
                                     std::string_view recordingId,
                                     std::int64_t startSample, const RecordingPunchWindow& = {});
// ADR-0271 d13/d14: the gaps written into the take, so that a take recovered
// after a crash still says them. gaps.json is replaced as gaps appear or grow, by
// the writer, never the callback. It is advisory: the audio holds the silence
// either way, so a missing note is a take without gaps and a damaged one refuses
// only itself (the caller recovers the audio and warns). At most maxNotedGaps.
inline constexpr std::size_t maxNotedGaps = 2048;
void writeGaps(const std::filesystem::path& directory, std::string_view recordingId,
               std::span<const RecordedGap> gaps);
[[nodiscard]] std::vector<RecordedGap> readGaps(const std::filesystem::path& directory,
                                                std::string_view recordingId);
// Acquires the exclusive lifetime marker BEFORE reading any recovery metadata.
// Active captures, unknown fields/versions/files, links, name-surrogate reparse points and
// changed take identities refuse. Missing start.json is a valid unstarted plan.
// No WAV repair, deletion, project access or automatic discovery happens here.
[[nodiscard]] OwnedPlan openInactive(const std::filesystem::path& directory);

// SC-680: append-only MIDI event journal stored in the take's recovery folder
// (midi.jsonl) so an interrupted MIDI take, alone or beside audio, recovers at
// launch with the notes, expressions, controllers and loop passes drained
// before the crash.
struct MidiOwnedTake {
    OwnedPlan owned;
    std::filesystem::path directory;
};
struct MidiJournalSpan {
    std::int64_t capturedStart = 0, capturedEnd = 0;
    std::vector<std::int64_t> starts, ends;
};
struct MidiJournalNote {
    std::size_t track = 0, pass = 0, index = 0;
    std::int64_t startTicks = 0, duration = 1;
    int key = 0, velocity = 1, releaseVelocity = 0, channel = 0;
    double cents = 0.0;
};
struct MidiJournalExpr {
    std::size_t track = 0, pass = 0, index = 0;
    std::uint16_t dim = 0;
    std::int64_t timeTicks = 0;
    float value = 0.0f;
};
struct MidiJournalController {
    std::size_t track = 0, pass = 0;
    int channel = 0, controller = 0;
    std::int64_t timeTicks = 0;
    double value = 0.0;
};
struct MidiJournalRecord {
    enum class Kind { Span, Wrap, NoteOn, NoteOff, NoteDrop, Expression, Controller };
    Kind kind = Kind::Span;
    MidiJournalSpan span;
    MidiJournalNote note;
    MidiJournalExpr expr;
    MidiJournalController cc;
};
struct RecoveredMidiJournal {
    std::vector<MidiJournalRecord> records;
    bool truncatedTail = false;
};
[[nodiscard]] MidiOwnedTake beginMidiTake(const AudioRecordingSpec&,
                                          const std::filesystem::path& workFolder,
                                          std::string_view projectUuid);
std::error_code discardMidiTake(std::string_view recordingId,
                                const std::filesystem::path& directory,
                                std::shared_ptr<media::ProjectFileLease>& ownership) noexcept;
void appendMidiRecords(const std::filesystem::path& directory,
                       std::string_view recordingId,
                       std::span<const MidiJournalRecord> records);
[[nodiscard]] RecoveredMidiJournal readMidiJournal(const std::filesystem::path& directory,
                                                   std::string_view recordingId);
[[nodiscard]] bool hasRecoverableMidi(const std::filesystem::path& directory,
                                      std::string_view recordingId);
}
