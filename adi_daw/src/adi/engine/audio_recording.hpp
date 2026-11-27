// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/audio/wav_file.hpp"
#include "adi/engine/process.hpp"
#include "adi/engine/transport.hpp"
#include "adi/media/peaks.hpp"
#include <array>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>
namespace adi::engine {
class Transport;
struct AudioMemorySnapshot;
struct TempoMap;
enum class Tap : std::uint8_t;
struct AudioMemoryTakeSpec {
    std::filesystem::path workFolder;
    std::string sourceProject; // resolved by recording::captureMemory on the owner
    std::int64_t trackId=0,startSample=0; // explicit destination timeline, NOT input stream clock
};
enum class RecordingSource : std::uint8_t { Hardware, Main, TrackTap };
struct TrackRecordingTap {
    std::int64_t sourceTrack = 0;
    Tap tap{};
    auto operator<=>(const TrackRecordingTap&) const = default;
};
struct RecordingTarget {
    std::int64_t trackId=0;
    std::vector<std::uint32_t> channels; // indices in the selected source
    std::optional<std::int64_t> placementOffsetSamples{}; // linear take override for this track
    RecordingSource source=RecordingSource::Hardware;
    std::optional<TrackRecordingTap> trackTap{};
};
/// Explicit frozen sample-domain loop contract. One row per nonempty pass,
/// allocated before callback publication. Musical loop retiming ends this job.
struct AudioRecordingLoop {
    std::int64_t beginSample=0,endSample=0;
    std::uint32_t maxPasses=1024; // 1..65536; exhaustion refuses a whole callback
    std::shared_ptr<const TempoMap> tempo{}; // authored and playback clocks agreed at Arrangement admission
};
struct RecordedPass {
    std::uint64_t sourceStartFrame=0,frames=0;
    std::int64_t timelineStartSample=0,timelineEndSample=0; // half-open
};
// Subtract the signed correction from the captured timeline position and clamp
// at song zero. An unrepresentable sample position cannot be placed.
[[nodiscard]] std::optional<std::int64_t> recordingPlacementStart(std::int64_t startSample,
                                                                 std::int64_t offsetSamples) noexcept;
[[nodiscard]] std::int64_t recordingLatencyCorrection(std::int64_t driverSamples, double sampleRate,
                                                      double errorMilliseconds) noexcept;
// Intersect a latency-corrected linear take with its captured punch bounds.
[[nodiscard]] std::optional<RecordedPass> recordingPlacementRange(std::int64_t startSample,
    std::uint64_t frames,std::int64_t offsetSamples,const RecordingPunchWindow&) noexcept;
struct AudioRecordingSpec {
    std::filesystem::path workFolder;
    std::string sourceProject; // Session supplies its resolved project identity
    std::uint32_t sampleRate=44100,maxFrames=512,ringFrames=88200;
    audio::WavFormat format=audio::WavFormat::Float32;
    std::vector<RecordingTarget> targets;
    std::optional<AudioRecordingLoop> loop; // absent retains linear capture
    std::int64_t placementOffsetSamples = 0; // captured with the device settings for a linear take
    std::uint64_t firstGraphGeneration = 0; // Session pins this for named graph inputs
};
enum class RecordingFailure : std::uint8_t {None,Overflow,MissingInput,BlockSize,Discontinuity,Cancelled,Io,NoFrames,InvalidCapture,PassLimit};
struct RecordedTrack {
    std::int64_t trackId=0;
    std::uint16_t channels=0;
    std::filesystem::path file;
    std::optional<std::int64_t> placementOffsetSamples{};
};
struct AudioRecordingPreview {
    struct Track {
        std::int64_t trackId=0;
        std::vector<std::uint32_t> channels; // indices into the preview's unique input channels
        std::optional<std::int64_t> placementOffsetSamples{}; // linear track override
    };
    std::int64_t startSample=0; // clip position on the timeline after the default placement correction
    std::int64_t rawStartSample=0; // captured start used by a track's linear override
    media::MediaPeaks peaks; // in file-frame order, shared by tracks with the same input
    std::vector<Track> tracks;
    struct PunchedPlacement {
        std::int64_t rawStartSample, offsetSamples;
        RecordingPunchWindow window;
    };
    std::optional<PunchedPlacement> punchedPlacement;
    std::optional<AudioRecordingLoop> loop; // bounds frozen when the recording starts
    struct Range {
        std::int64_t startSample;
        std::uint64_t sourceStartFrame, frames;
    };
    [[nodiscard]] Range latestPass(std::uint64_t acceptedFrames,
                                   std::optional<std::int64_t> trackOffsetSamples = {}) const noexcept;
};
/// A completed/failed capture is retained on disk for retry/recovery. Only
/// discard() or successful publication removes its newly owned directory.
class AudioRecordingResult {
public:
    RecordingFailure failure=RecordingFailure::None;
    std::string error;
    std::uint32_t sampleRate=0;
    std::uint64_t frames=0;
    std::int64_t startSample=0;
    std::int64_t placementOffsetSamples=0;
    std::vector<RecordedTrack> tracks;
    std::shared_ptr<const AudioRecordingPreview> preview;
    [[nodiscard]] const std::filesystem::path& directory()const noexcept;
    [[nodiscard]] const std::string& sourceProject()const noexcept{return sourceProject_;}
    [[nodiscard]] const std::optional<AudioRecordingLoop>& loopSpec()const noexcept{return loop_;}
    [[nodiscard]] const RecordingPunchWindow& punchWindow()const noexcept{return punchWindow_;}
    [[nodiscard]] std::span<const RecordedPass> passes()const noexcept{return passes_;}
    [[nodiscard]] bool hasAttachableAudio()const noexcept;
    // Owner thread, after recording has finished. A cleanup error retains the
    // directory reference so the owner can report and retry it.
    std::error_code discard();
    // Owner/worker only. Creates a private Float32 WAV, preserving snapshot
    // bits, for the existing prepareCommit/commit publication and undo path.
    // No project rows change; failure cleans only this attempt's private work.
    // Keep the snapshot for retry. Placement is supplied explicitly in session
    // samples at the captured rate, independently of the input stream clock.
    [[nodiscard]] static AudioRecordingResult fromMemory(const AudioMemorySnapshot&,const AudioMemoryTakeSpec&);
private:
    struct Files;
    std::shared_ptr<Files> files_;
    std::string sourceProject_;
    std::optional<AudioRecordingLoop> loop_;
    RecordingPunchWindow punchWindow_;
    std::vector<RecordedPass> passes_;
    bool finalizedPrefix_=false;
    friend class AudioInputRecorder;
};
/// Optional off-callback writer adapter. The default is an actual WavWriter.
/// A sink is created before publication and thereafter used by one worker.
class AudioRecordingSink {
public:
    virtual ~AudioRecordingSink()=default;
    virtual void write(std::span<const float> interleaved,std::uint32_t frames)=0;
    virtual void close()=0;
};
using AudioRecordingSinkFactory=std::function<std::unique_ptr<AudioRecordingSink>(
    const std::filesystem::path&,std::uint32_t,std::uint16_t,audio::WavFormat)>;
/// One owner and one callback reader, matching SnapshotPublisher. Construction,
/// start/stop/poll/destruction are off the callback. Destruction requires the
/// device stopped. Linear capture remains the default. Explicit loop capture
/// keeps one source per target and a bounded pass log; it does not publish take
/// lanes. Seeks, stream discontinuities and loop reconfiguration fail explicitly.
class AudioInputRecorder {
    struct Job;
public:
    AudioInputRecorder();
    ~AudioInputRecorder();
    AudioInputRecorder(const AudioInputRecorder&)=delete;
    AudioInputRecorder& operator=(const AudioInputRecorder&)=delete;
    bool start(const AudioRecordingSpec&,std::string& error,AudioRecordingSinkFactory={});
    void stop(bool cancel=false);
    /// Returns a result once the callback has moved past the stopped capture
    /// and the worker has drained/finalized it. A result is returned once.
    /// deviceStopped=true requires the driver already quiescent.
    [[nodiscard]] std::optional<AudioRecordingResult> poll(bool deviceStopped=false);
    // One admitted callback slice. The recorder keeps its published job alive
    // until the driver begins the next slice, even if the owner calls stop().
    class Slice {
    public:
        Slice() noexcept = default;
        Slice(const Slice&) = delete;
        Slice& operator=(const Slice&) = delete;
        [[nodiscard]] std::span<const std::int64_t> tracks() const noexcept;
        [[nodiscard]] std::span<const std::int64_t> resamplingTracks() const noexcept;
        struct TrackTapBuffer {
            TrackRecordingTap source;
            std::array<float*, 2> planes{};
            bool rendered = false;
        };
        // One owner-allocated stereo buffer per distinct tap. Fill it from
        // this slice's graph and mark it rendered before calling write().
        [[nodiscard]] std::span<TrackTapBuffer> trackTaps() noexcept;
        // Valid once, before the transport advances or another slice begins.
        // Hardware-only capture needs no Main planes. Missing planes for a
        // rendered target fail the whole slice without changing its prefix.
        bool write(std::span<const float* const> main = {}) noexcept;
    private:
        friend class AudioInputRecorder;
        Slice(Job&, const AudioIo&, const Transport&, const RecordingPunchWindow&, const std::uint64_t&) noexcept;
        [[nodiscard]] bool valid() const noexcept;
        Job* job_ = nullptr;
        AudioIo io_;
        const Transport* transport_ = nullptr;
        RecordingPunchWindow window_;
        const std::uint64_t* driverSlice_ = nullptr;
        std::uint64_t slice_ = 0;
        bool finished_ = false;
    };
    [[nodiscard]] Slice beginCapture(const AudioIo&,const Transport&,
                                    RecordingPunch=RecordingPunch::Within,
                                    const RecordingPunchWindow& = {}, const TempoMap* clock=nullptr,
                                    std::uint64_t clockGeneration=0) noexcept;
    // Callback only. Returns the sorted track IDs whose input was accepted in
    // this hardware-only slice. The view is valid until the next beginCapture.
    std::span<const std::int64_t> capture(const AudioIo&,const Transport&,
                                         RecordingPunch=RecordingPunch::Within,
                                         const RecordingPunchWindow& = {}, const TempoMap* clock=nullptr,
                                         std::uint64_t clockGeneration=0)noexcept;
    // Owner-thread status queries.
    [[nodiscard]] bool pending()const noexcept;
    [[nodiscard]] std::uint64_t acceptedFrames()const noexcept;
    // Writer-published peaks for the prefix written to every target so far.
    [[nodiscard]] std::shared_ptr<const AudioRecordingPreview> preview()const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
