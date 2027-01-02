// SPDX-License-Identifier: GPL-3.0-or-later
//
// ADR-0156: one decoder for imported audio, into the decoding cache.
// Fixtures: tests/fixtures/decode (README.md there says how each was made).
#include "adi/appdata.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/library/index.hpp"
#include "adi/media/analysis_cache.hpp"
#include "temp_directory.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace adi::audio;

namespace {
int checks = 0, failures = 0;
void check(bool ok, const std::string& name) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL %s\n", name.c_str()); }
}

const fs::path fixtures = ADI_DECODE_FIXTURES;
fs::path fixture(const char* name) { return fixtures / name; }

struct Pcm {
    std::uint32_t rate = 0;
    std::uint16_t channels = 0;
    WavFormat format = WavFormat::Pcm16;
    std::vector<float> samples;
    [[nodiscard]] std::size_t frames() const { return channels ? samples.size() / channels : 0; }
};

Pcm load(const fs::path& p) {
    WavReader r(p);
    Pcm out;
    out.rate = r.sampleRate(); out.channels = r.channels(); out.format = r.format();
    out.samples.resize(static_cast<std::size_t>(r.frames()) * r.channels());
    const auto got = r.read(out.samples.data(), static_cast<std::uint32_t>(r.frames()));
    out.samples.resize(static_cast<std::size_t>(got) * r.channels());
    return out;
}

/// Best signal-to-noise ratio in dB over lags of +-2400 frames: MP3 and Vorbis
/// may shift the signal by their encoder delay.
double snr(const Pcm& ref, const Pcm& got, long* lagOut = nullptr) {
    if (ref.channels != got.channels || ref.channels == 0) return -1000;
    const long c = ref.channels;
    const long rf = static_cast<long>(ref.frames()), gf = static_cast<long>(got.frames());
    double best = -1000;
    for (long lag = -2400; lag <= 2400; ++lag) {
        double signal = 0, noise = 0;
        long used = 0;
        for (long n = 0; n < rf; ++n) {
            const long m = n + lag;
            if (m < 0 || m >= gf) continue;
            for (long k = 0; k < c; ++k) {
                const double a = ref.samples[static_cast<std::size_t>(n * c + k)];
                const double b = got.samples[static_cast<std::size_t>(m * c + k)];
                signal += a * a; noise += (a - b) * (a - b);
            }
            ++used;
        }
        if (used < rf * 9 / 10 || noise <= 0) continue;
        const double db = 10 * std::log10(signal / noise);
        if (db > best) { best = db; if (lagOut) *lagOut = lag; }
    }
    return best;
}

std::uint64_t folderBytes(const fs::path& folder) {
    std::uint64_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) total += static_cast<std::uint64_t>(it->file_size(ec));
    return total;
}

int leftovers(const fs::path& folder) {
    int n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().string().find(".partial-") != std::string::npos) ++n;
    return n;
}

/// A clock the test moves by hand.
struct Clock {
    std::int64_t now = 1000;
    DecodeCacheHooks hooks(std::function<std::uint64_t(const fs::path&)> space = {}) {
        DecodeCacheHooks h;
        h.clock = [this] { return now; };
        h.freeSpace = std::move(space);
        if (!h.freeSpace) h.freeSpace = [](const fs::path&) { return std::uint64_t{1} << 50; };
        return h;
    }
};

DecodeCacheLimits unlimited() { return {std::uint64_t{1} << 50, 0}; }

template <class F>
DecodeProblem problemOf(F&& f, std::string* message = nullptr) {
    try { f(); }
    catch (const DecodeError& e) { if (message) *message = e.what(); return e.problem(); }
    catch (const std::exception& e) { if (message) *message = e.what(); return static_cast<DecodeProblem>(-1); }
    return static_cast<DecodeProblem>(-2);
}

// --- formats ------------------------------------------------------------------------------

void formats(const fs::path& root) {
    check(sniff(fixture("tone16.flac")) == SourceFormat::Flac, "sniff: FLAC");
    check(sniff(fixture("tone.mp3")) == SourceFormat::Mp3, "sniff: MP3");
    check(sniff(fixture("tone.ogg")) == SourceFormat::Ogg, "sniff: Ogg");
    check(sniff(fixture("tone.aiff")) == SourceFormat::Aiff && sniff(fixture("tone.aifc")) == SourceFormat::Aiff, "sniff: AIFF and AIFC");
    check(sniff(fixture("u8.wav")) == SourceFormat::Riff, "sniff: RIFF");
    check(sniff(fixture("not_audio.bin")) == SourceFormat::Unknown, "sniff: not audio");

    Clock clock;
    DecodeCache cache(root / "formats", unlimited(), clock.hooks());
    const auto src16 = load(fixture("src16.wav"));
    const auto src24 = load(fixture("src24.wav"));

    const auto flac16 = load(cache.playable(fixture("tone16.flac")));
    check(flac16.format == WavFormat::Float32, "decoded copies are 32-bit float");
    check(flac16.rate == 48000 && flac16.channels == 2 && flac16.frames() == 9600, "FLAC 16-bit: rate, channels, frame count");
    check(flac16.samples == src16.samples, "FLAC 16-bit decodes bit-exact to its source PCM");
    const auto flac24 = load(cache.playable(fixture("tone24.flac")));
    check(flac24.rate == 44100 && flac24.channels == 1 && flac24.frames() == 4410, "FLAC 24-bit: rate, channels, frame count");
    check(flac24.samples == src24.samples, "FLAC 24-bit decodes bit-exact to its source PCM");

    const auto hi = load(cache.playable(fixture("rate768.flac")));
    check(hi.rate == 768000 && hi.frames() == 7680, "768 kHz FLAC decodes at 768 kHz, every frame");
    const auto lo = load(cache.playable(fixture("rate8k.flac")));
    check(lo.rate == 8000 && lo.frames() == 1600, "8 kHz FLAC decodes at 8 kHz: lower rates are kept, the clip path converts");

    const auto aiff = load(cache.playable(fixture("tone.aiff")));
    check(aiff.rate == 48000 && aiff.channels == 2 && aiff.samples == src16.samples, "AIFF: big-endian 16-bit decodes bit-exact");
    const auto aifc = load(cache.playable(fixture("tone.aifc")));
    check(aifc.samples == src16.samples, "AIFC 'sowt': little-endian inside the big-endian container, bit-exact");

    bool refused = false;
    try { WavReader r(fixture("u8.wav")); } catch (const std::exception&) { refused = true; }
    check(refused, "u8.wav is a WAV the WavReader refuses (the fixture tests what it claims)");
    const auto u8 = load(cache.playable(fixture("u8.wav")));
    bool exact = u8.frames() == 2400 && u8.rate == 48000;
    for (std::size_t i = 0; exact && i < u8.frames(); ++i) {
        // The fixture's byte is the 16-bit source's top byte plus 128. dr_wav
        // 0.14.6+ maps an unsigned byte u to (u - 128) / 128 so silence (128)
        // maps to exact 0.0 without DC bias.
        const auto v16 = static_cast<long>(std::lround(src16.samples[2 * i] * 32768.0f));
        const double u = static_cast<double>(((v16 >> 8) + 128) & 255);
        exact = std::fabs(static_cast<double>(u8.samples[i]) - ((u - 128.0) / 128.0)) <= 1e-6;
    }
    check(exact, "8-bit WAV the reader refuses: decoded to dr_wav's zero-centred u8 mapping");

    long lag = 0;
    const auto mp3 = load(cache.playable(fixture("tone.mp3")));
    const double mp3Snr = snr(src16, mp3, &lag);
    std::printf("  MP3 192 kbps: %.1f dB SNR at lag %ld, %zu frames\n", mp3Snr, lag, mp3.frames());
    check(mp3.rate == 48000 && mp3.channels == 2, "MP3: rate and channels");
    check(mp3Snr >= 25.0, "MP3 decodes above 25 dB SNR");
    check(mp3.frames() == 9600 && lag == 0, "MP3: LAME's gapless header honoured, no encoder delay or padding");
    const auto ogg = load(cache.playable(fixture("tone.ogg")));
    const double oggSnr = snr(src16, ogg, &lag);
    std::printf("  Vorbis q6: %.1f dB SNR at lag %ld, %zu frames\n", oggSnr, lag, ogg.frames());
    check(ogg.rate == 48000 && ogg.channels == 2 && ogg.frames() == 9600, "Vorbis: rate, channels, exact length from the granule position");
    check(oggSnr >= 32.0, "Vorbis decodes above 32 dB SNR");

    // A WAV the reader plays is not copied.
    const auto before = cache.stats();
    check(cache.playable(fixture("src16.wav")) == fixture("src16.wav"), "a WAV the reader plays is used where it is");
    check(cache.stats().passthrough == before.passthrough + 1 && cache.stats().decodes == before.decodes, "... and nothing is decoded");
    check(playableFile(fixture("src16.wav")) == fixture("src16.wav"), "the clip worker's call returns a playable WAV unchanged");
}

// --- refusals -----------------------------------------------------------------------------

void refusals(const fs::path& root) {
    Clock clock;
    const auto folder = root / "refusals";
    DecodeCache cache(folder, unlimited(), clock.hooks());
    std::string why;
    {
        // SC-391: a download cut short plays as far as it goes (it was refused whole as decode.corrupt).
        std::uint64_t played = 0;
        try {
            WavReader cut(cache.playable(fixture("truncated.flac")));
            played = cut.frames();
        } catch (const std::exception& e) {
            why = e.what();
        }
        check(played > 0, "a truncated FLAC plays what it holds: " + std::to_string(played) + " frames " + why);
    }
    {
        // SC-391: a WAV whose size fields a crashed recorder left at zero reads its data to the end of the file.
        const auto zero = root / "crashed-recorder.wav";
        {
            std::vector<unsigned char> b;
            const auto put = [&b](std::uint32_t v, int n) { for (int i = 0; i < n; ++i) b.push_back(static_cast<unsigned char>(v >> (8 * i))); };
            const auto tag = [&b](const char* t) { b.insert(b.end(), t, t + 4); };
            tag("RIFF"); put(0, 4); tag("WAVE");
            tag("fmt "); put(16, 4); put(1, 2); put(1, 2); put(48000, 4); put(96000, 4); put(2, 2); put(16, 2);
            tag("data"); put(0, 4);
            for (int i = 0; i < 4800; ++i) put(static_cast<std::uint32_t>(static_cast<std::int16_t>(1000 * (i % 7))) & 0xffffu, 2);
            std::ofstream out(zero, std::ios::binary);
            out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
        }
        std::uint64_t frames = 0;
        why.clear();
        try {
            WavReader read(cache.playable(zero));
            frames = read.frames();
        } catch (const std::exception& e) {
            why = e.what();
        }
        check(frames == 4800, "a WAV with zeroed size fields plays its 4800 frames: " + std::to_string(frames) + " " + why);
    }
    {
        // SC-391: WavWriter writes a valid empty RIFF header before recording and flushes PCM past it
        // until close(); simulating power loss mid-take must recover every flushed sample, not return 0 frames.
        const auto livePath = root / "live-recording.wav";
        const auto interruptedPath = root / "crashed-wavwriter.wav";
        std::vector<float> written(4800);
        for (std::size_t i = 0; i < written.size(); ++i)
            written[i] = static_cast<float>(static_cast<int>(i % 13) - 6) * 0.125f;
        {
            WavWriter live(livePath, 48000, 1, WavFormat::Float32);
            live.write(written.data(), static_cast<std::uint32_t>(written.size()));
            live.flush();
            std::ifstream in(livePath, std::ios::binary);
            std::ofstream out(interruptedPath, std::ios::binary | std::ios::trunc);
            out << in.rdbuf();
        }
        bool refusedDirect = false;
        try { WavReader direct(interruptedPath); } catch (const std::exception&) { refusedDirect = true; }
        check(refusedDirect, "WavReader refuses an unfinalized WavWriter file with flushed PCM past RIFF end");
        const auto recoveredPath = cache.playable(interruptedPath);
        const auto recovered = load(recoveredPath);
        cache.release(recoveredPath);
        check(recoveredPath != interruptedPath && recovered.frames() == 4800 && recovered.samples == written,
              "crashed WavWriter recording recovers all 4800 flushed samples bit-exact");

        // A finalized zero-frame WAV with no trailing audio remains readable by WavReader.
        const auto emptyFinalized = root / "empty-finalized.wav";
        { WavWriter w(emptyFinalized, 44100, 1, WavFormat::Pcm16); w.close(); }
        check(WavReader(emptyFinalized).frames() == 0, "finalized empty WAV stays valid for WavReader");

        // Out-of-bounds WAVs must not bypass DecodeCache::playable or playableFile as passthrough.
        const auto beforeOver = cache.entries().size();
        const auto overRate = root / "over-rate.wav";
        {
            WavWriter w(overRate, 1000000, 1, WavFormat::Pcm16);
            const std::array<float, 4> four{0.25f, -0.25f, 0.5f, -0.5f};
            w.write(four.data(), 4);
            w.close();
        }
        const auto overChannels = root / "over-channels.wav";
        {
            WavWriter w(overChannels, 48000, 65, WavFormat::Pcm16);
            const std::vector<float> wide(65u * 4u, 0.1f);
            w.write(wide.data(), 4);
            w.close();
        }
        check(problemOf([&] { (void)cache.playable(overRate); }) == DecodeProblem::Unsupported &&
              problemOf([&] { (void)playableFile(overRate); }) == DecodeProblem::Unsupported &&
              problemOf([&] { (void)cache.playable(overChannels); }) == DecodeProblem::Unsupported &&
              problemOf([&] { (void)playableFile(overChannels); }) == DecodeProblem::Unsupported &&
              cache.entries().size() == beforeOver,
              "WAV passthrough refuses rates over 768 kHz and channel counts over 64 as decode.unsupported");
    }
    {
        // SC-391: keep the original MP3 length header, then cut through the fifth audio frame.
        // This 192 kbps, 48 kHz fixture has a 576-byte Info frame and 576-byte audio frames.
        const auto partial = root / "interrupted.mp3";
        fs::copy_file(fixture("tone.mp3"), partial);
        fs::resize_file(partial, 5 * 576 + 423);
        const auto reference = cache.playable(fixture("tone.mp3"));
        const auto full = load(reference);
        cache.release(reference);
        const auto path = cache.playable(partial);
        const auto cut = load(path);
        cache.release(path);
        check(cut.rate == 48000 && cut.channels == 2 && cut.frames() == 4 * 1152 - 1105 &&
                  cut.frames() < full.frames() && std::equal(cut.samples.begin(), cut.samples.end(), full.samples.begin()),
              "SC-391: a truncated MP3 plays all complete frames after the gapless delay, with no padded tail");
        const auto again = cache.playable(partial);
        check(again == path && load(again).samples == cut.samples, "SC-391: the MP3 prefix replays from the cache");
        cache.release(again);
        fs::resize_file(partial, 800);
        check(problemOf([&] { (void)cache.playable(partial); }) == DecodeProblem::Corrupt,
              "SC-391: the header and a partial first audio frame alone have nothing to play");
    }
    // The cut-short files above play (SC-391) and are cached; what follows is refused and adds nothing.
    const auto cached = cache.entries().size();
    check(problemOf([&] { (void)cache.playable(fixture("not_audio.bin")); }) == DecodeProblem::UnknownFormat, "not audio: decode.unknown_format");
    check(problemOf([&] { (void)cache.playable(root / "absent.flac"); }) == DecodeProblem::Unreadable, "a missing file: decode.unreadable");
    const auto damaged = root / "damaged.flac";
    {
        const char bytes[] = "fLaC\x00\x00\x00\x22 nothing in here is a FLAC stream at all";
        std::ofstream out(damaged, std::ios::binary);
        out.write(bytes, static_cast<std::streamsize>(sizeof bytes - 1));
    }
    check(problemOf([&] { (void)cache.playable(damaged); }) == DecodeProblem::Corrupt, "a FLAC with no audio in it is refused as decode.corrupt");
    {
        // dr_wav 0.14.5 negated INT64_MIN (UBSan) when an AIFF COMM chunk carried
        // an 80-bit negative extended sample rate with exponent == 63.
        const auto badAiff = root / "bad-rate.aiff";
        const unsigned char bytes[] = {
            'F','O','R','M', 0,0,0,46, 'A','I','F','F',
            'C','O','M','M', 0,0,0,18, 0,1, 0,0,0,1, 0,16,
            0xC0,0x3E, 0x80,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
            'S','S','N','D', 0,0,0,10, 0,0,0,0, 0,0,0,0, 0,0
        };
        {
            std::ofstream out(badAiff, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(sizeof bytes));
        }
        std::string msg;
        const auto p = problemOf([&] { (void)cache.playable(badAiff); }, &msg);
        check(p == DecodeProblem::Corrupt || p == DecodeProblem::Unsupported,
              "an AIFF with an out-of-range extended sample rate is refused cleanly: " + msg);
    }
    {
        const auto badOgg = root / "damaged.ogg";
        const unsigned char bytes[] = {
            'O','g','g','S', 0, 2, 0,0,0,0,0,0,0,0, 1,0,0,0, 0,0,0,0, 0,0,0,0, 1, 7,
            1,'v','o','r','b','i','s'
        };
        {
            std::ofstream out(badOgg, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(sizeof bytes));
        }
        std::string msg;
        check(problemOf([&] { (void)cache.playable(badOgg); }, &msg) == DecodeProblem::Corrupt,
              "a truncated Ogg Vorbis header is refused as decode.corrupt: " + msg);
    }
    {
        // A finalized zero-frame WAV or AIFF with trailing metadata inside its container must be
        // refused as empty, never decoded as raw PCM noise from ASCII metadata chunks.
        const auto emptyWavMeta = root / "empty-u8-meta.wav";
        {
            std::vector<unsigned char> b;
            const auto putLe = [&b](std::uint32_t v, int n) { for (int i = 0; i < n; ++i) b.push_back(static_cast<unsigned char>(v >> (8 * i))); };
            const auto tag = [&b](const char* t) { b.insert(b.end(), t, t + 4); };
            tag("RIFF"); putLe(88, 4); tag("WAVE");
            tag("fmt "); putLe(16, 4); putLe(1, 2); putLe(1, 2); putLe(48000, 4); putLe(48000, 4); putLe(1, 2); putLe(8, 2);
            tag("data"); putLe(0, 4);
            tag("LIST"); putLe(44, 4); tag("INFO"); tag("IART"); putLe(32, 4);
            const char text[] = "ADI Studio Metadata Description!";
            b.insert(b.end(), text, text + 32);
            std::ofstream out(emptyWavMeta, std::ios::binary);
            out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
        }
        check(problemOf([&] { (void)cache.playable(emptyWavMeta); }) == DecodeProblem::Corrupt,
              "empty 8-bit WAV with trailing LIST/INFO metadata is refused instead of decoding ASCII as PCM");
        const auto emptyAiffMeta = root / "empty-meta.aiff";
        {
            std::vector<unsigned char> b;
            const auto putBe = [&b](std::uint32_t v, int n) { for (int i = n - 1; i >= 0; --i) b.push_back(static_cast<unsigned char>(v >> (8 * i))); };
            const auto tag = [&b](const char* t) { b.insert(b.end(), t, t + 4); };
            tag("FORM"); putBe(86, 4); tag("AIFF");
            tag("COMM"); putBe(18, 4); putBe(1, 2); putBe(0, 4); putBe(16, 2);
            const unsigned char rate48k[10] = {0x40, 0x0E, 0xBB, 0x80, 0, 0, 0, 0, 0, 0};
            b.insert(b.end(), rate48k, rate48k + 10);
            tag("SSND"); putBe(8, 4); putBe(0, 4); putBe(0, 4);
            tag("ANNO"); putBe(32, 4);
            const char text[] = "ADI Studio AIFF Metadata Chunk!!";
            b.insert(b.end(), text, text + 32);
            std::ofstream out(emptyAiffMeta, std::ios::binary);
            out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
        }
        check(problemOf([&] { (void)cache.playable(emptyAiffMeta); }) == DecodeProblem::Corrupt,
              "empty AIFF with trailing ANNO metadata is refused instead of decoding ASCII as PCM");
    }
    check(cache.entries().size() == cached && leftovers(folder) == 0, "a refused decode leaves no file in the cache, not even a partial one");
    check(std::string(toString(DecodeProblem::AudioThread)) == "decode.audio_thread", "problem names");
}

void audioThread(const fs::path& root) {
    Clock clock;
    DecodeCache cache(root / "audio-thread", unlimited(), clock.hooks());
    const auto io = callbackFileIo.load();
    DecodeProblem p{};
    {
        CallbackScope scope;
        p = problemOf([&] { (void)cache.playable(fixture("tone24.flac")); });
    }
    check(p == DecodeProblem::AudioThread, "decoding on the audio thread is refused: decode.audio_thread");
    check(callbackFileIo.load() == io, "... before any file I/O on the callback (the decoder's reads are instrumented)");
    check(cache.stats().decodes == 0 && cache.entries().empty(), "... and nothing is decoded");
    (void)cache.playable(fixture("tone24.flac"));
    check(callbackFileIo.load() == io && cache.stats().decodes == 1, "off the audio thread it decodes, and counts no callback I/O");
}

// --- the cache ----------------------------------------------------------------------------

void keyedByHash(const fs::path& root) {
    Clock clock;
    const auto folder = root / "keyed";
    DecodeCache cache(folder, unlimited(), clock.hooks());
    const auto first = cache.playable(fixture("tone16.flac"));
    const auto second = cache.playable(fixture("tone16.flac"));
    check(first == second && cache.stats().decodes == 1 && cache.stats().hits == 1, "cache hit on the second open");

    // The same bytes under another name in another folder: a second project.
    fs::create_directories(root / "project2");
    const auto copy = root / "project2" / "renamed.flac";
    fs::copy_file(fixture("tone16.flac"), copy);
    check(cache.playable(copy) == first && cache.stats().decodes == 1, "the same file at another path decodes nothing: keyed by BLAKE3, not path");

    // Other bytes at a path the cache has seen: a new decode, the right audio.
    fs::copy_file(fixture("tone24.flac"), copy, fs::copy_options::overwrite_existing);
    const auto other = cache.playable(copy);
    check(other != first && cache.stats().decodes == 2 && load(other).samples == load(fixture("src24.wav")).samples,
          "a changed file at the same path is decoded afresh");

    // Another process, or the next session: the files are found on disk.
    DecodeCache again(folder, unlimited(), clock.hooks());
    check(again.playable(fixture("tone16.flac")) == first && again.stats().decodes == 0 && again.stats().hits == 1,
          "a second cache on the same folder (another application, the next launch) hits");
    check(first.parent_path() == folder && first.filename().string().size() == 64 + 4, "the file is <folder>/<64 hex digits>.wav");
}

std::uint64_t decodedSize(const fs::path& root, const char* name) {
    Clock clock;
    DecodeCache probe(root / (std::string("size-") + name), unlimited(), clock.hooks());
    return fs::file_size(probe.playable(fixture(name)));
}

void eviction(const fs::path& root) {
    const auto a = decodedSize(root, "tone24.flac"), b = decodedSize(root, "rate8k.flac"), c = decodedSize(root, "tone.aiff");
    Clock clock;
    const auto folder = root / "lru";
    // Room for A and C, not for all three.
    DecodeCache cache(folder, {a + b + c - 1, 0}, clock.hooks());
    const auto pa = cache.playable(fixture("tone24.flac")); clock.now += 10;
    const auto pb = cache.playable(fixture("rate8k.flac")); clock.now += 10;
    cache.release(pa); cache.release(pb);
    (void)cache.playable(fixture("tone24.flac")); cache.release(pa); clock.now += 10;   // A used again: B is now the oldest
    const auto pc = cache.playable(fixture("tone.aiff"));
    check(fs::exists(pa) && !fs::exists(pb) && fs::exists(pc), "the least recently used file goes first (B), not the oldest decoded (A)");
    check(cache.stats().evictions == 1 && cache.entries().size() == 2, "exactly one eviction");
    check(cache.totalBytes() <= a + b + c - 1, "the size limit holds");
    const auto order = cache.entries();
    check(order.size() == 2 && fs::path(folder / (order[0].hash + ".wav")) == pa, "entries() lists least recently used first");

    // A limit below everything: all released files go, the size limit holds.
    cache.release(pc);
    cache.setLimits({c, 0});
    cache.trim();
    check(!fs::exists(pa) && fs::exists(pc) && cache.totalBytes() <= c, "trim to a smaller limit: the size limit holds, least recently used first");
}

void pinned(const fs::path& root) {
    const auto a = decodedSize(root, "tone24.flac");
    Clock clock;
    const auto folder = root / "pinned";
    // Each individual estimate must fit, including its 4 KiB allowance. The
    // two actual files together still exceed this cap while A remains pinned.
    DecodeCache cache(folder, {a + 4096, 0}, clock.hooks());
    const auto pa = cache.playable(fixture("tone24.flac")); clock.now += 10;   // in use: never released
    const auto pb = cache.playable(fixture("rate8k.flac"));
    check(fs::exists(pa), "a file a live session is reading is never evicted, even over the size limit");
    check(fs::exists(pb), "the file just decoded is kept to be played");
    const auto problems = cache.problems();
    check(!problems.empty() && problems.back().find("in use") != std::string::npos, "the cache says why it is over its limit");
    cache.release(pa);
    cache.trim();
    check(!fs::exists(pa) && cache.totalBytes() <= a, "released, it is evicted by the next trim");
}

void freeSpace(const fs::path& root) {
    const auto a = decodedSize(root, "tone24.flac");
    Clock clock;
    const auto folder = root / "space";
    // A disk of `capacity` bytes that holds only the cache.
    std::uint64_t capacity = 0;
    auto space = [&](const fs::path&) { const auto used = folderBytes(folder); return capacity > used ? capacity - used : 0; };
    const std::uint64_t minFree = 64 * 1024;
    // The decoder reserves frames * channels * 4 + 4096 bytes before writing.
    // After A, the disk is short of B's reservation by the index file's size:
    // A must go.
    capacity = minFree + a + (1600 * 1 * 4 + 4096);
    DecodeCache cache(folder, {std::uint64_t{1} << 50, minFree}, clock.hooks(space));
    fs::path pa, pb;
    std::string made;
    const auto p = problemOf([&] {
        pa = cache.playable(fixture("tone24.flac")); cache.release(pa); clock.now += 10;
        pb = cache.playable(fixture("rate8k.flac")); cache.release(pb);
    }, &made);
    check(p == static_cast<DecodeProblem>(-2), "room for B is made by evicting A, not refused: " + made);
    check(!pa.empty() && !pb.empty() && !fs::exists(pa) && fs::exists(pb), "the minimum free space evicts the least recently used file");

    capacity = minFree + 1024;   // nothing fits, even after eviction
    std::string why;
    check(problemOf([&] { (void)cache.playable(fixture("tone.aiff")); }, &why) == DecodeProblem::NoSpace, "no room even after eviction: decode.no_space");
    check(leftovers(folder) == 0, "... and no partial file is left");
}

void cleanup(const fs::path& root) {
    namespace media = adi::media;
    namespace library = adi::library;
    const auto cacheRoot = root / "manual-cleanup";
    Clock clock;
    DecodeCache decoded(cacheRoot / "decoded", unlimited(), clock.hooks());
    media::AnalysisCache analysed(cacheRoot / "analysed");
    std::string error;

    struct Sample {
        fs::path pcm, analysis;
        media::AnalysisIdentity identity;
    };
    const media::AnalysisSection marker{1, 0, {std::byte{1}}};
    const auto cacheSample = [&](const char* name) {
        const auto pcm = decoded.playable(fixture(name));
        WavReader reader(pcm);
        const media::AnalysisIdentity id{pcm.stem().string(), reader.sampleRate(), reader.channels(), reader.frames()};
        if (analysed.update(id, "TEST", marker, error) != media::AnalysisCacheProblem::None)
            throw std::runtime_error("seed analysed sample: " + error);
        return Sample{pcm, analysed.folder() / (id.hash + ".adia"), id};
    };
    const auto playing = cacheSample("tone16.flac");
    const auto current = cacheSample("tone24.flac");
    const auto unused = cacheSample("rate8k.flac");
    decoded.release(current.pcm);
    decoded.release(unused.pcm);

    const auto foreignPcm = decoded.folder() / "recording.wav";
    fs::copy_file(fixture("src16.wav"), foreignPcm);
    const auto foreignAnalysis = analysed.folder() / "notes.txt";
    std::ofstream(foreignAnalysis) << "session notes";
    const auto libraryFile = root / "data" / "Shared" / "library.sqlite";
    fs::create_directories(libraryFile.parent_path());
    auto authored = library::Index::open(libraryFile, error, false);
    if (!authored) throw std::runtime_error("open persistent library: " + error);
    library::SampleSettings sampleSettings;
    sampleSettings.sampleRate = unused.identity.sampleRate;
    sampleSettings.channels = unused.identity.channels;
    sampleSettings.frames = sampleSettings.sourceLength = unused.identity.frames;
    sampleSettings.gainDb = -6;
    if (authored->saveSampleSettings(unused.identity.hash, sampleSettings, error) != library::SampleSettingsProblem::None)
        throw std::runtime_error("write persistent sample settings: " + error);
    authored.reset();

    const std::array<std::string, 1> currentHashes{current.identity.hash};
    const auto retainedBytes = fs::file_size(playing.pcm) + fs::file_size(playing.analysis) +
                               fs::file_size(current.pcm) + fs::file_size(current.analysis);
    {
        WavReader playingReader(playing.pcm);
        const auto first = media::cleanupMediaCache(analysed, decoded, currentHashes, error);
        check(first && first.filesRemoved == 2 && first.retainedEntries == 4 && first.bytesAfter == retainedBytes,
              "Cleanup accounts for two removed files and four retained files: " + error);
        check(fs::exists(playing.pcm) && fs::exists(playing.analysis) && fs::exists(current.pcm) &&
                  fs::exists(current.analysis) && !fs::exists(unused.pcm) && !fs::exists(unused.analysis),
              "Cleanup retains the playing and current hashes in both stores and removes the unused pair");
        std::array<float, 2> frame{};
        check(playingReader.read(frame.data(), 1) == 1 && analysed.read(playing.identity),
              "the playing PCM reader and its matching analysis are still usable");
    }

    decoded.release(playing.pcm);
    const auto second = media::cleanupMediaCache(analysed, decoded, {}, error);
    check(second && second.filesRemoved == 4 && second.retainedEntries == 0 && second.bytesAfter == 0 &&
              decoded.entries().empty() && !fs::exists(playing.pcm) && !fs::exists(playing.analysis) &&
              !fs::exists(current.pcm) && !fs::exists(current.analysis),
          "Cleanup removes the remaining pairs after release and leaving the current Set: " + error);
    check(fs::exists(foreignPcm) && fs::exists(foreignAnalysis) && fs::exists(libraryFile),
          "Cleanup preserves unowned files and the persistent library");
    authored = library::Index::open(libraryFile, error, false);
    check(authored && authored->sampleSettings(unused.identity.hash).data == sampleSettings,
          "the evicted sample's authored settings survive both Cleanup passes");

    const auto pcmOnlyRoot = root / "pcm-only-cleanup";
    DecodeCache pcmOnly(pcmOnlyRoot / "decoded", unlimited(), clock.hooks());
    media::AnalysisCache emptyAnalysis(pcmOnlyRoot / "analysed");
    const auto lonePcm = pcmOnly.playable(fixture("tone24.flac"));
    pcmOnly.release(lonePcm);
    const auto cleaned = media::cleanupMediaCache(emptyAnalysis, pcmOnly, {}, error);
    check(cleaned && cleaned.filesRemoved == 1 && cleaned.bytesAfter == 0 && !fs::exists(lonePcm) &&
              !fs::exists(emptyAnalysis.folder()),
          "Cleanup also removes unused PCM before the first analysis has been published: " + error);

    // Externally removed decoded files must be pruned from DecodeCache's accounting and index.
    const auto ghostRoot = root / "ghost-decoded-cleanup";
    DecodeCache ghostDecoded(ghostRoot / "decoded", unlimited(), clock.hooks());
    media::AnalysisCache ghostAnalysis(ghostRoot / "analysed");
    const auto keptPinned = ghostDecoded.playable(fixture("tone16.flac"));
    const auto goneUnpinned = ghostDecoded.playable(fixture("tone24.flac"));
    const auto goneHash = goneUnpinned.stem().string();
    const auto keptBytes = static_cast<std::uint64_t>(fs::file_size(keptPinned));
    ghostDecoded.release(goneUnpinned);
    fs::remove(goneUnpinned);
    const auto pruned = media::cleanupMediaCache(ghostAnalysis, ghostDecoded, {}, error);
    nlohmann::json savedIndex;
    { std::ifstream in(ghostDecoded.folder() / "index.json"); savedIndex = nlohmann::json::parse(in, nullptr, false); }
    check(pruned && ghostDecoded.entries().size() == 1 && ghostDecoded.totalBytes() == keptBytes &&
              savedIndex.is_object() && savedIndex.contains("entries") &&
              !savedIndex["entries"].contains(goneHash),
          "Cleanup prunes externally missing unpinned decoded entries from accounting and index.json: " + error);
    ghostDecoded.release(keptPinned);
    fs::remove(keptPinned);
    const auto prunedAll = media::cleanupMediaCache(ghostAnalysis, ghostDecoded, {}, error);
    check(prunedAll && ghostDecoded.entries().empty() && ghostDecoded.totalBytes() == 0,
          "Cleanup clears remaining missing decoded entries once unpinned: " + error);
}

void settings() {
    const auto d = limitsFromSettings(nlohmann::json::object());
    check(d.maxBytes == kCacheMaxSizeMbDefault << 20 && d.minFreeBytes == kCacheMinFreeMbDefault << 20, "limits: defaults when the settings are absent");
    const auto l = limitsFromSettings({{kCacheMaxSizeKey, 100}, {kCacheMinFreeKey, 7}});
    check(l.maxBytes == std::uint64_t{100} << 20 && l.minFreeBytes == std::uint64_t{7} << 20, "limits: read from the Decoding Cache settings, in MB");
    const auto bad = limitsFromSettings({{kCacheMaxSizeKey, -5}, {kCacheMinFreeKey, "x"}});
    check(bad.maxBytes == d.maxBytes && bad.minFreeBytes == d.minFreeBytes, "limits: an illegal value keeps the default");
}

void applicationBudget(const fs::path& root) {
    namespace media = adi::media;
    const auto selected = root / "application-cache";
    adi::appdata::setCacheFolderPreference(selected);
    media::setDefaultAnalysisCacheLimits({1u << 24, 0});
    auto& decoded = defaultDecodeCache();
    auto& analysed = media::defaultAnalysisCache();
    const auto source = fixture("tone16.flac");
    const auto pcm = decoded.playable(source);
    const auto pcmBytes = fs::file_size(pcm);
    decoded.release(pcm);
    const auto limit = pcmBytes + 4096;
    media::setDefaultAnalysisCacheLimits({limit, 0});

    const media::AnalysisIdentity identity{std::string(64, '9'), 44100, 1, 128};
    const media::AnalysisSection measured{1, 0, std::vector<std::byte>(32u << 10)};
    const auto adia = analysed.folder() / (identity.hash + ".adia");
    std::string error;
    check(analysed.update(identity, "TEST", measured, error) == media::AnalysisCacheProblem::None &&
              decoded.folder() == selected / "decoded" && analysed.folder() == selected / "analysed" &&
              fs::exists(adia) && !fs::exists(pcm),
          "a new analysis and decoded PCM share one budget and evict the older PCM first: " + error);
    const auto adiaBytes = fs::file_size(adia);
    const auto restored = decoded.playable(source);
    check(restored == pcm && fs::exists(restored) && !fs::exists(adia) && decoded.totalBytes() <= limit,
          "a later decode admission evicts the older ADIA before publishing fresh PCM");
    decoded.release(restored);
    std::printf("shared cache: %ju-byte PCM and %ju-byte ADIA under a %ju-byte cap\n",
                pcmBytes, adiaBytes, limit);
}
}  // namespace

int main() {
    try {
        adi::test::TempDirectory tmp("decode", "suite");
        formats(tmp.path());
        refusals(tmp.path());
        audioThread(tmp.path());
        keyedByHash(tmp.path());
        eviction(tmp.path());
        pinned(tmp.path());
        freeSpace(tmp.path());
        cleanup(tmp.path());
        settings();
        applicationBudget(tmp.path());
    } catch (const std::exception& e) {
        check(false, std::string("unexpected exception: ") + e.what());
    }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
