// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Export page's choices (EX-11; Live 12 manual 5.2.1, Export Audio/Video) and the render job they make
// (`render::Job`, the engine's renderer on main: `render::renderWav`). No JUCE: the page lays them out,
// the tests make jobs from them.
//
// Live's dialog, in its order: Rendered Track; Render Start and Render Length; Include Return and Main
// Effects; Render as Loop; Convert to Mono; Normalize; Create Analysis File; Sample Rate; the PCM
// encoding (Encode PCM, File Type, Bit Depth, Dither Options); MP3; Video. What the renderer cannot do yet
// is shown and says why (`unsupported`), never silently dropped.
#pragma once
#include "adi/engine/snapshot.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/render/queue.hpp"
#include "adi/render/flac_writer.hpp"
#include "adi/render/mp3_writer.hpp"
#include "adi/ui/meters.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace adi::ui {
enum class ExportTracks { One, All, Selected };
struct ExportTrack {
    std::int64_t id;
    std::string name;
    bool selected = false;
    bool hasAudio = true;
    // For the advanced side's list (sheet 2): the row's kind ("audio", "midi", "instrument", "group",
    // "return", "master"), its depth under groups, its colour (ARGB), and whether it is frozen.
    std::string kind = "audio";
    int depth = 0;
    std::uint32_t colour = 0xff8f8f8f;
    bool frozen = false;
    bool hardwareMidi = false; // plays through a hardware MIDI output: admitted to a batch by name
};
// A tick on the project's tempo map as a sample at `rate`.
inline std::int64_t exportSample(const engine::TempoMap &tempo, std::int64_t ticks, double rate) noexcept {
    const double s = tempo.ticksToSeconds(ticks) * rate;
    if (!std::isfinite(s) || s < 0)
        return 0;
    return s >= static_cast<double>(std::numeric_limits<std::int64_t>::max()) ? std::numeric_limits<std::int64_t>::max()
                                                                             : static_cast<std::int64_t>(std::llround(s));
}
// Keep the two clocks until the format card chooses its rate. Locators and
// beat-based clips end on ticks, linear audio on exact nanoseconds.
struct SongEnd {
    std::int64_t ticks = 0, ns = 0;
    bool operator==(const SongEnd &) const = default;
    void include(const engine::ClipNode &clip) noexcept {
        if (clip.timeBase == 1 && clip.posNs && clip.lengthNs && *clip.posNs >= 0 && *clip.lengthNs > 0 &&
            *clip.lengthNs <= std::numeric_limits<std::int64_t>::max() - *clip.posNs)
            ns = std::max(ns, *clip.posNs + *clip.lengthNs);
        else
            ticks = std::max(ticks, clip.posTicks + clip.lengthTicks);
    }
    std::int64_t sample(const engine::TempoMap &tempo, std::int64_t endTick, int rate) const noexcept {
        if (ns == 0 || rate <= 0 || rate > 768000)
            return exportSample(tempo, endTick, rate);
        // As in ClipPlayback, keep exact half-sample ties even for long songs.
        constexpr std::int64_t second = 1000000000;
        const auto linear = (ns / second) * rate + ((ns % second) * rate + second / 2) / second;
        return std::max(linear, exportSample(tempo, ticks, rate));
    }
    std::int64_t position(const engine::TempoMap &tempo, int rate) const noexcept {
        if (ns == 0)
            return ticks;
        auto end = tempo.storedNanosecondsToTicks(ns);
        const auto want = sample(tempo, end, rate);
        const auto got = exportSample(tempo, end, rate);
        if (got < want && end < std::numeric_limits<std::int64_t>::max())
            ++end;
        else if (got > want && end > 0)
            --end;
        return std::max(ticks, end);
    }
};
// --- The advanced side (sheet 2, collab/window/design/proposals/export-2) ------------------------------------
// Many sources, many parts of the song and many formats in one run: one file for each ticked source, part
// and format, named by a pattern. Each file is one render of the song (the renderer has no shared pass).
struct ExportPart {
    std::string name; // "Whole song", "The loop", "The time selection", or a locator's name
    std::int64_t start = 0, length = 0;
    bool on = false;
    SongEnd songEnd{};
    bool operator==(const ExportPart &) const = default;
};
struct ExportFormat {
    std::string name;             // the card's own name ("WAV for mastering")
    std::string container = "WAV"; // WAV, AIFF, FLAC, MP3
    int sampleRate = 0;           // 0: the project's
    int bitDepth = 24;            // 16, 24, 32 (float)
    std::string dither = "No Dither";
    bool normalize = false;       // Off, or Peak at 0 dB / a loudness target as `normalization` says
    render::Normalization normalization{render::NormalizeMode::Peak, -14, -1};
    bool on = true;
    bool operator==(const ExportFormat &other) const {
        return name == other.name && container == other.container && sampleRate == other.sampleRate &&
               bitDepth == other.bitDepth && dither == other.dither && normalize == other.normalize &&
               normalization.mode == other.normalization.mode &&
               normalization.targetLufs == other.normalization.targetLufs &&
               normalization.truePeakCeilingDb == other.normalization.truePeakCeilingDb && on == other.on;
    }
};
inline std::string defaultExportFormatName(const ExportFormat &format) {
    if (format.container == "MP3")
        return format.container;
    return format.container + " " + std::to_string(format.bitDepth) + " bit";
}
// A part of the file name: one of the page's tokens, or text between them.
struct ExportNamePart {
    enum class Kind { Text, Song, Part, Track, Tempo, Number, Format, Date, Key, Preset } kind = Kind::Text;
    std::string text; // for Text
    bool operator==(const ExportNamePart &) const = default;
};
inline const char *exportTokenName(ExportNamePart::Kind kind) {
    using K = ExportNamePart::Kind;
    switch (kind) {
    case K::Song: return "Song";
    case K::Part: return "Part";
    case K::Track: return "Track";
    case K::Tempo: return "Tempo";
    case K::Number: return "Number";
    case K::Format: return "Format";
    case K::Date: return "Date";
    case K::Key: return "Key";
    case K::Preset: return "Preset";
    case K::Text: break;
    }
    return "";
}
struct ExportBatch {
    bool advanced = false; // the page shows this side
    // What to export: the ticked lines (0 is Main), how each is taken.
    std::vector<std::int64_t> sources;
    std::vector<std::int64_t> leftOut; // ticked, but named under "Before it starts" and left out (ADR-0270 d2)
    bool throughMix = false;     // each track as it reaches the mix, with its sends, group and Main
    bool dry = false;            // each track dry, before the fader
    bool returnsPrinted = false; // returns printed into the tracks that feed them
    bool frozenAsTheyAre = true; // frozen tracks as their freeze plays them
    // Which parts of the song.
    std::vector<ExportPart> parts;
    bool countIn = false; // a bar of silence before each part
    // In which formats, and what else is written.
    std::vector<ExportFormat> formats;
    bool monoBeside = false, listFile = false;
    // Names and where.
    std::vector<ExportNamePart> pattern;
    bool addNumber = true; // if a file exists: add a number (else stop)
    std::filesystem::path folder;
    std::string preset; // the preset's name, for the Preset token
    int projectRate = 48000;
    // The names as the page shows them, which the files take: the song's, and each line's (Main's too).
    std::string song;
    std::vector<std::pair<std::int64_t, std::string>> names;
    bool operator==(const ExportBatch &) const = default;
};
// The sheet's pattern: Song_Part_Track.
inline std::vector<ExportNamePart> defaultExportPattern() {
    using K = ExportNamePart::Kind;
    return {{K::Song, {}}, {K::Text, "_"}, {K::Part, {}}, {K::Text, "_"}, {K::Track, {}}};
}
struct ExportChoices {
    std::int64_t track = 0;                  // Rendered Track: 0 is Main, else the track's id
    ExportTracks tracks = ExportTracks::One;
    std::vector<std::int64_t> stemTracks;
    // The batch includes tracks that may need real time even when they produce no PCM stem.
    std::vector<std::int64_t> batchAdmissionTracks;
    std::int64_t startTicks = 0, lengthTicks = 0; // Render Start and Render Length
    bool includeReturnAndMain = false;       // Direct track exports are available
    bool includeTail = false;                // the sheet's "Include the tail of reverbs and delays" (ADI's)
    bool renderAsLoop = false;
    bool convertToMono = false;
    bool monoFileToo = false;                // the sheet's "Create a mono file too": a second, mono file
    bool normalize = false;
    bool createAnalysisFile = false;
    int sampleRate = 48000;
    bool encodePcm = true;
    std::string fileType = "WAV";            // WAV, AIFF, FLAC
    int bitDepth = 24;                       // 16, 24, 32 (float)
    std::string dither = "Triangular";       // No Dither, Rectangular, Triangular, Shaped 1, 2, 3
    bool encodeMp3 = false;
    bool video = false;
    // Peak is Live's Normalize and ignores the ceiling; the ceiling is the sheet's -1 dBTP until a loudness
    // target uses it.
    render::Normalization normalization{render::NormalizeMode::Peak, -14, -1};
    ExportBatch batch; // the advanced side's (sheet 2)
    SongEnd songEnd{};
};
// The loudness targets the page offers besides Off and Live's Normalize (peak at 0 dB). READING: Live 12 has
// no loudness target; these are the streaming services' (-14), the podcasts' (-16) and EBU R128's (-23).
inline constexpr std::array<double, 3> kExportLoudnessTargets{-14, -16, -23};
// A range the page's Range offers: where it starts and how long it runs, in ticks; and the three it offers,
// the loop and the time selection where the song has them.
struct ExportRange {
    std::int64_t start = 0, length = 0;
    SongEnd songEnd{};
    bool operator==(const ExportRange &) const = default;
};
struct ExportRanges {
    std::optional<ExportRange> loop, selection;
    ExportRange song;
};
inline constexpr std::array<int, 8> kExportSampleRates{22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
inline constexpr std::array<const char *, 4> kExportFileTypes{"WAV", "AIFF", "FLAC", "AAC"};
inline render::PcmContainer exportContainer(const ExportChoices &c) {
    if (c.encodeMp3 || c.fileType == "MP3") return render::PcmContainer::Mp3;
    if (c.fileType == "FLAC") return render::PcmContainer::Flac;
    return c.fileType == "AIFF" ? render::PcmContainer::Aiff : render::PcmContainer::Wav;
}
inline constexpr std::array<int, 3> kExportBitDepths{16, 24, 32};
inline constexpr std::array<const char *, 6> kExportDithers{"No Dither", "Rectangular", "Triangular",
                                                            "Shaped 1", "Shaped 2", "Shaped 3"};
inline bool mp3Rate(int hz) { return hz == 44100 || hz == 48000; }
inline std::string encoderRefusal(const std::string &type, int hz, int bits, bool normalize) {
    if (type == "MP3") {
        if (!render::mp3ExportAvailable()) return "This build has no MP3 encoder.";
        if (!mp3Rate(hz)) return "MP3 needs 44100 or 48000 Hz.";
        if (normalize) return "Turn normalization off for MP3.";
    } else if (type == "FLAC") {
        if (!render::flacExportAvailable()) return "This build has no FLAC encoder.";
        if (hz < 44100 || hz > 655350) return "FLAC needs a render rate from 44100 to 655350 Hz.";
        if (bits != 16 && bits != 24) return "FLAC needs 16 or 24 bit audio.";
    } else if (type != "WAV" && type != "AIFF") {
        return type + " export is unavailable. Choose WAV or AIFF.";
    } else if (hz < 44100 || hz > 768000) {
        return type + " needs a render rate from 44100 to 768000 Hz.";
    }
    return {};
}
// Why a choice cannot be made yet, for the page to show beside it; empty when the renderer takes it.
inline std::string unsupported(const ExportChoices &c, const char *choice) {
    const std::string what(choice);
    // The renderer takes a track's own signal after its fader; a track through the returns and Main is
    // the engine's through-Main stems, not on main yet. Main always renders whole.
    if (what == "includeReturnAndMain" && (c.track != 0 || c.tracks != ExportTracks::One) &&
        c.includeReturnAndMain)
        return "Turn Include Return and Main Effects off to export individual track signals.";
    // The renderer stops at the range's end: a tail needs it to run on until the reverbs and delays fall silent.
    if (what == "includeTail" && c.includeTail)
        return "The tail of reverbs and delays cannot be rendered yet. Turn it off to export the range as it is.";
    if (what == "renderAsLoop" && c.renderAsLoop)
        return "Loop export is unavailable. Turn off Render as Loop to export the selected range.";
    if (what == "convertToMono" && c.convertToMono)
        return "Mono export is unavailable. Turn off Convert to Mono to export in stereo.";
    if (what == "monoFileToo" && c.monoFileToo)
        return "A mono file beside the stereo one cannot be written yet. Turn off Create a mono file too.";
    if (what == "createAnalysisFile" && c.createAnalysisFile)
        return "Analysis files are unavailable. Turn off Create Analysis File to export audio.";
    if (what == "fileType" && c.encodePcm)
        return encoderRefusal(c.fileType, c.sampleRate, c.bitDepth, c.normalize);
    // A float file is never dithered: the dither the greyed-out control holds then counts for nothing.
    if (what == "dither" && c.encodePcm && c.bitDepth != 32 && c.dither.starts_with("Shaped "))
        return "Shaped dither is unavailable. Choose triangular, rectangular or no dither.";
    if (what == "encodeMp3" && c.encodeMp3)
        return c.encodePcm ? "Choose either MP3 or PCM." : encoderRefusal("MP3", c.sampleRate, c.bitDepth, c.normalize);
    if (what == "video" && c.video)
        return "Video export is unavailable. Turn off Export Video to export audio.";
    // MP3 alone is one choice of the File type; its own line says why.
    if (what == "encodePcm" && !c.encodePcm && !c.encodeMp3)
        return "Turn on Encode PCM to export an audio file.";
    return {};
}
inline constexpr char kExportNoAudioTracks[] = "Choose at least one track with audio to export.";
// Every reason the choices cannot render now: empty when Export can go.
inline std::vector<std::string> exportRefusals(const ExportChoices &c, std::string admissionError = {}) {
    std::vector<std::string> out;
    const bool admitted = admissionError.empty();
    if (!admitted)
        out.push_back(std::move(admissionError));
    for (const char *choice : {"includeReturnAndMain", "includeTail", "renderAsLoop", "convertToMono", "createAnalysisFile",
                               "encodePcm", "fileType", "dither", "encodeMp3", "monoFileToo", "video"})
        if (auto why = unsupported(c, choice); !why.empty())
            out.push_back(std::move(why));
    if (c.lengthTicks <= 0)
        out.push_back("Render Length is zero: there is nothing to render.");
    if (admitted && c.tracks != ExportTracks::One && c.stemTracks.empty())
        out.push_back(kExportNoAudioTracks);
    return out;
}
// Render Length as Live's field shows it: bars, beats and sixteenths, each from 0, in the meter in force at
// the start (`barSpan`); and back, from text such as "4.0.0" (parts left out are 0). None for text that
// is not a length.
inline std::string exportLengthText(std::int64_t start, std::int64_t length, const std::vector<textproj::Meter> &meters) {
    const auto span = barSpan(start, length, meters);
    return std::to_string(span.bar) + "." + std::to_string(span.beat) + "." + std::to_string(span.sixteenth);
}
inline std::optional<std::int64_t> parseExportLength(std::string_view text, std::int64_t start,
                                               const std::vector<textproj::Meter> &meters) {
    std::array<std::int64_t, 3> parts{0, 0, 0};
    std::size_t n = 0;
    bool digit = false;
    for (const char ch : text) {
        if (ch >= '0' && ch <= '9') {
            if (n == parts.size() || parts[n] > 100000)
                return std::nullopt;
            parts[n] = parts[n] * 10 + (ch - '0');
            digit = true;
        } else if (ch == '.' || ch == ',' || ch == ':' || ch == ' ') {
            if (digit)
                ++n;
            digit = false;
        } else
            return std::nullopt;
    }
    const auto &m = meterAt(start, meters);
    if (m.denominator == 0 || m.barTicks() <= 0)
        return std::nullopt;
    const auto beatTicks = textproj::kWhole / static_cast<std::int64_t>(m.denominator);
    return parts[0] * m.barTicks() + parts[1] * beatTicks + parts[2] * (textproj::kWhole / 16);
}
// A file name as the renderer's name template: its stem with the template's braces doubled, so the
// name is taken as written.
inline std::string literalTemplate(const std::string &stem) {
    std::string out;
    for (const char ch : stem) {
        out += ch;
        if (ch == '{' || ch == '}')
            out += ch;
    }
    return out;
}
// The render job for `c`: the project's file, the chosen file (its folder and its name, the extension the
// renderer's), the range on the tempo map at the chosen rate, the source (Main, or a track post-fader),
// the PCM format and dither, Peak normalization to 0 dB as Live's Normalize.
inline render::Job exportJob(const ExportChoices &c, const std::filesystem::path &project,
                             const std::filesystem::path &file, const engine::TempoMap &tempo) {
    render::Job job;
    job.project = project;
    job.directory = file.parent_path();
    auto stem = file.stem().u8string();
    job.nameTemplate = literalTemplate(std::string(stem.begin(), stem.end()));
    job.container = exportContainer(c);
    job.session.sampleRate = static_cast<double>(c.sampleRate);
    job.session.exporting = true;
    job.session.offline = true;
    job.session.performanceState = false;
    job.beginSample = exportSample(tempo, c.startTicks, job.session.sampleRate);
    job.endSample = c.songEnd.sample(tempo, c.startTicks + c.lengthTicks, c.sampleRate);
    job.source.trackId = c.track;
    job.source.tap = engine::OfflineTap::PostFader;
    job.encoding.format = c.bitDepth == 16 ? audio::WavFormat::Pcm16
                          : c.bitDepth == 32 ? audio::WavFormat::Float32
                                             : audio::WavFormat::Pcm24;
    job.encoding.dither = job.container == render::PcmContainer::Mp3 || c.bitDepth == 32 || c.dither == "No Dither" ? audio::WavDither::None
                          : c.dither == "Rectangular" ? audio::WavDither::Rectangular
                                                      : audio::WavDither::Triangular;
    if (c.normalize)
        job.normalization = c.normalization;
    // The page moves a file the user chose to replace to the trash before it renders; a file that appeared
    // since is not overwritten.
    job.collision = render::Collision::Fail;
    return job;
}
inline std::vector<render::Job> exportBatchJobs(const ExportChoices &, const std::filesystem::path &,
                                                const engine::TempoMap &);
inline std::vector<render::Job> exportJobs(const ExportChoices &c, const std::filesystem::path &project,
                                           const std::filesystem::path &file, const engine::TempoMap &tempo) {
    if (c.batch.advanced)
        return exportBatchJobs(c, project, tempo);
    auto job = exportJob(c, project, file, tempo);
    if (c.tracks == ExportTracks::One) {
        const auto filename = file.filename().u8string();
        job.exactPcmFilename = std::string(filename.begin(), filename.end());
        return {std::move(job)};
    }
    job.nameTemplate += " - {track}";
    job.collision = render::Collision::Increment;
    std::vector<render::Job> jobs;
    jobs.reserve(c.stemTracks.size());
    for (const auto track : c.stemTracks) {
        job.source.trackId = track;
        jobs.push_back(job);
    }
    return jobs;
}
// --- The advanced side's parts, refusals and jobs ------------------------------------------------------------
// The parts between locators (sheet 2): each runs from its locator to the next, the last to the song's end.
// `locators` in time order, as (name, position); time before the first is no part, and a part of no length is
// left out. An unnamed locator is named by its number among them.
inline std::vector<ExportPart> partsBetweenLocators(const std::vector<std::pair<std::string, std::int64_t>> &locators,
                                                    std::int64_t songEnd, SongEnd exact = {}) {
    std::vector<ExportPart> parts;
    for (std::size_t i = 0; i < locators.size(); ++i) {
        const auto start = locators[i].second;
        const auto end = i + 1 < locators.size() ? locators[i + 1].second : songEnd;
        if (end <= start)
            continue;
        auto name = locators[i].first.empty() ? "Locator " + std::to_string(i + 1) : locators[i].first;
        parts.push_back({std::move(name), start, end - start, false});
        if (i + 1 == locators.size())
            parts.back().songEnd = exact;
    }
    return parts;
}
// Why a format card cannot be written now; empty when the renderer takes it.
inline std::string exportFormatRefusal(const ExportFormat &f, int projectRate = 48000) {
    const auto name = "\"" + (f.name.empty() ? f.container : f.name) + "\": ";
    const auto why = encoderRefusal(f.container, f.sampleRate ? f.sampleRate : projectRate, f.bitDepth, f.normalize);
    if (!why.empty()) return name + why;
    if (f.container != "MP3" && f.bitDepth != 32 && f.dither.starts_with("Shaped "))
        return name + "shaped dither is unavailable. Choose triangular, rectangular or no dither.";
    if (f.normalize && f.normalization.mode == render::NormalizeMode::Loudness &&
        !(f.normalization.truePeakCeilingDb >= -12 && f.normalization.truePeakCeilingDb <= 0))
        return name + "the true peak ceiling is a level from -12 to 0 dBTP.";
    return {};
}
inline std::vector<const ExportFormat *> exportFormatsOn(const ExportBatch &b) {
    std::vector<const ExportFormat *> on;
    for (const auto &f : b.formats)
        if (f.on)
            on.push_back(&f);
    return on;
}
inline std::vector<const ExportPart *> exportPartsOn(const ExportBatch &b) {
    std::vector<const ExportPart *> on;
    for (const auto &p : b.parts)
        if (p.on && p.length > 0)
            on.push_back(&p);
    return on;
}
inline std::vector<std::int64_t> exportSourcesOn(const ExportBatch &b) {
    std::vector<std::int64_t> on;
    for (const auto id : b.sources)
        if (std::find(b.leftOut.begin(), b.leftOut.end(), id) == b.leftOut.end())
            on.push_back(id);
    return on;
}
// How many files the advanced side writes: each source, part and format ticked.
inline std::size_t exportFileCount(const ExportBatch &b) {
    return exportSourcesOn(b).size() * exportPartsOn(b).size() * exportFormatsOn(b).size();
}
inline bool exportPatternHas(const ExportBatch &b, ExportNamePart::Kind kind) {
    return std::any_of(b.pattern.begin(), b.pattern.end(), [kind](const ExportNamePart &p) { return p.kind == kind; });
}
// Every reason the advanced side cannot render now, in the page's order: empty when Export can go.
inline std::vector<std::string> exportBatchFileNames(const ExportBatch &,
                                                     const std::function<std::string(std::int64_t)> &,
                                                     std::string *why);
inline std::string exportSharedName(const std::vector<std::string> &);
// `tempoAt`: the tempo's text at a tick, for names with Tempo in them.
inline std::vector<std::string> exportBatchRefusals(const ExportChoices &c,
                                                    const std::function<std::string(std::int64_t)> &tempoAt = {}) {
    const auto &b = c.batch;
    std::vector<std::string> out;
    using K = ExportNamePart::Kind;
    // What to export.
    if (b.throughMix)
        out.push_back("Each track as it reaches the mix cannot be rendered yet: the renderer takes a track's own "
                      "signal. Turn it off.");
    if (b.dry)
        out.push_back("Each track dry cannot be rendered yet: the renderer takes a track after its effects. Turn it off.");
    if (b.returnsPrinted)
        out.push_back("Returns printed into the tracks that feed them cannot be rendered yet. Turn it off.");
    if (!b.frozenAsTheyAre)
        out.push_back("A frozen track renders as its freeze plays it. Unfreeze it to export its devices.");
    if (b.sources.empty())
        out.push_back("Tick at least one track, group or return, or Main.");
    else if (exportSourcesOn(b).empty())
        out.push_back("Every ticked line is left out (named under Before it starts). Tick another.");
    // Which parts.
    for (const char *choice : {"includeTail", "renderAsLoop"})
        if (auto why = unsupported(c, choice); !why.empty())
            out.push_back(std::move(why));
    if (b.countIn)
        out.push_back("A bar of silence before each part cannot be rendered yet. Turn it off.");
    if (exportPartsOn(b).empty())
        out.push_back("Tick at least one part of the song.");
    // Formats.
    for (const auto *f : exportFormatsOn(b))
        if (auto why = exportFormatRefusal(*f, b.projectRate); !why.empty())
            out.push_back(std::move(why));
    if (b.monoBeside)
        out.push_back("A mono file beside each cannot be written yet. Turn it off.");
    if (exportFormatsOn(b).empty())
        out.push_back("Tick at least one format.");
    // Names: every file told apart, and only the tokens a name can hold now.
    for (const auto kind : {K::Date, K::Key})
        if (exportPatternHas(b, kind))
            out.push_back(std::string(exportTokenName(kind)) + " cannot be part of a name yet. Take it out of the name.");
    if (b.pattern.empty())
        out.push_back("The name is empty. Add Song, Part or Track.");
    if (exportSourcesOn(b).size() > 1 && !exportPatternHas(b, K::Track))
        out.push_back("The name does not tell the tracks apart. Add Track to it.");
    if (exportPartsOn(b).size() > 1 && !exportPatternHas(b, K::Part))
        out.push_back("The name does not tell the parts apart. Add Part to it.");
    if (exportFormatsOn(b).size() > 1 && !exportPatternHas(b, K::Format)) {
        // Two formats in different files (WAV and AIFF) are told apart by their extension.
        std::vector<std::string> containers;
        for (const auto *f : exportFormatsOn(b))
            if (std::find(containers.begin(), containers.end(), f->container) != containers.end()) {
                out.push_back("The name does not tell the formats apart. Add Format to it.");
                break;
            } else
                containers.push_back(f->container);
    }
    // The names as the files will take them: none empty, and no two the same.
    if (out.empty()) {
        std::string why;
        const auto files = exportBatchFileNames(b, tempoAt, &why);
        if (!why.empty())
            out.push_back("A file cannot be named: " + why + ". Change the name.");
        else if (const auto shared = exportSharedName(files); !shared.empty())
            out.push_back("Two files would be named " + shared + ". Rename a locator, a format or a track, or add "
                          "Number to the name.");
    }
    if (b.folder.empty())
        out.push_back("Choose a folder for the files.");
    return out;
}
// The file name's template for one file: every token written as the text the page shows (the song's name,
// the line's name, the part's, the format's, the tempo at the part's start, the preset's, or nothing while no
// preset is chosen), so the files take the names the list shows; Number is the renderer's {counter}, the
// file's place in the run from 1.
inline std::string exportTrackName(const ExportBatch &b, std::int64_t id) {
    for (const auto &[line, name] : b.names)
        if (line == id)
            return name;
    return id == 0 ? std::string("Main") : "Track " + std::to_string(id);
}
inline std::string exportNameTemplate(const ExportBatch &b, std::int64_t source, const ExportPart &part,
                                      const ExportFormat &format, const std::string &tempo) {
    using K = ExportNamePart::Kind;
    std::string name;
    for (const auto &p : b.pattern)
        switch (p.kind) {
        case K::Text: name += literalTemplate(p.text); break;
        case K::Song: name += literalTemplate(b.song.empty() ? std::string("Song") : b.song); break;
        case K::Track: name += literalTemplate(exportTrackName(b, source)); break;
        case K::Tempo: name += literalTemplate(tempo); break;
        case K::Number: name += "{counter}"; break;
        case K::Part: name += literalTemplate(part.name); break;
        case K::Format: name += literalTemplate(format.name.empty() ? format.container : format.name); break;
        case K::Preset: name += literalTemplate(b.preset); break; // nothing while no preset is chosen
        case K::Date:
        case K::Key: break; // refused before a job is made
        }
    return name;
}
inline const char *exportSuffix(const ExportFormat &f) {
    return f.container == "AIFF" ? ".aiff" : f.container == "FLAC" ? ".flac" : f.container == "MP3" ? ".mp3" : ".wav";
}
// The names the files take, in the run's order (each source, part and format), as the renderer resolves them;
// `tempoAt` gives the tempo's text at a part's start (empty without one). A name that cannot be made is empty,
// with `why` saying so.
inline std::vector<std::string> exportBatchFileNames(const ExportBatch &b,
                                                     const std::function<std::string(std::int64_t)> &tempoAt,
                                                     std::string *why) {
    std::vector<std::string> files;
    std::uint64_t counter = 0;
    for (const auto source : exportSourcesOn(b))
        for (const auto *part : exportPartsOn(b))
            for (const auto *format : exportFormatsOn(b)) {
                render::NameContext context;
                context.counter = ++counter;
                try {
                    const auto tempo = tempoAt ? tempoAt(part->start) : std::string();
                    auto resolved = render::resolveName(exportNameTemplate(b, source, *part, *format, tempo), context) +
                                    exportSuffix(*format);
                    render::validateOutputName(media::pathFromUtf8(resolved));
                    files.push_back(std::move(resolved));
                } catch (const std::exception &e) {
                    if (why && why->empty())
                        *why = e.what();
                    files.emplace_back();
                }
            }
    return files;
}
// A file's name folded as the renderer compares names for a clash (every letter's case, composed accents), so
// the page refuses exactly the names the renderer would find taken; a name that is not UTF-8 stays as it is.
inline std::string exportFoldedName(const std::string &file) {
    try {
        return render::foldedFileName(file);
    } catch (const std::exception &) {
        return file;
    }
}
// The first name two files would share (folded as above, as a file system may), or empty.
inline std::string exportSharedName(const std::vector<std::string> &files) {
    std::vector<std::string> folded;
    for (const auto &file : files) {
        auto key = exportFoldedName(file);
        if (!file.empty() && std::find(folded.begin(), folded.end(), key) != folded.end())
            return file;
        folded.push_back(std::move(key));
    }
    return {};
}
// With "If a file exists: Stop", the files of the run (`files`, as exportBatchFileNames gives them) already in
// the folder, as the renderer would find them at delivery (the same folding, and the file system's own lookup),
// so the page can say so before anything renders. Empty with Add a number, without a folder, or when it cannot
// be read.
inline std::vector<std::string> exportFilesAlreadyThere(const ExportBatch &b, const std::vector<std::string> &files) {
    std::vector<std::string> there;
    if (b.addNumber || b.folder.empty())
        return there;
    std::error_code error;
    if (!std::filesystem::is_directory(b.folder, error) || error)
        return there;
    std::vector<std::string> present;
    for (std::filesystem::directory_iterator entry(b.folder, error), end; !error && entry != end; entry.increment(error))
        present.push_back(exportFoldedName(media::pathUtf8(entry->path().filename())));
    for (const auto &file : files) {
        if (file.empty())
            continue;
        const auto key = exportFoldedName(file);
        std::error_code missing;
        if ((std::find(present.begin(), present.end(), key) != present.end() ||
             std::filesystem::exists(b.folder / media::pathFromUtf8(file), missing)) &&
            std::find(there.begin(), there.end(), file) == there.end())
            there.push_back(file);
    }
    return there;
}
// The line "Before it starts" gives for them: the first three by name, and how many more.
inline std::string exportFilesThereRefusal(const std::vector<std::string> &there) {
    if (there.empty())
        return {};
    std::string names;
    const std::size_t shown = std::min<std::size_t>(there.size(), 3);
    for (std::size_t i = 0; i < shown; ++i)
        names += (i == 0 ? "" : i + 1 == shown && there.size() == shown ? " and " : ", ") + there[i];
    if (there.size() > shown)
        names += " and " + std::to_string(there.size() - shown) + " more";
    return "Already in the folder: " + names +
           ". If a file exists is Stop: choose Add a number, another folder or another name.";
}
// The advanced side's jobs: one for each source, part and format ticked, in that order, all into the folder.
inline std::vector<render::Job> exportBatchJobs(const ExportChoices &c, const std::filesystem::path &project,
                                                const engine::TempoMap &tempo) {
    const auto &b = c.batch;
    std::vector<render::Job> jobs;
    const auto sources = exportSourcesOn(b);
    const auto parts = exportPartsOn(b);
    const auto formats = exportFormatsOn(b);
    jobs.reserve(sources.size() * parts.size() * formats.size());
    for (const auto source : sources)
        for (const auto *part : parts)
            for (const auto *format : formats) {
                ExportChoices one = c;
                one.track = source;
                one.startTicks = part->start;
                one.lengthTicks = part->length;
                one.songEnd = part->songEnd;
                one.fileType = format->container;
                one.encodeMp3 = format->container == "MP3";
                one.encodePcm = !one.encodeMp3;
                one.sampleRate = format->sampleRate > 0 ? format->sampleRate : b.projectRate;
                one.bitDepth = format->bitDepth;
                one.dither = format->dither;
                one.normalize = format->normalize;
                one.normalization = format->normalization;
                auto job = exportJob(one, project, b.folder / "x.wav", tempo);
                job.directory = b.folder;
                job.nameTemplate = exportNameTemplate(b, source, *part, *format,
                                                      textproj::renderF64(tempo.bpmAt(part->start)));
                job.collision = b.addNumber ? render::Collision::Increment : render::Collision::Fail;
                jobs.push_back(std::move(job));
            }
    return jobs;
}
} // namespace adi::ui
