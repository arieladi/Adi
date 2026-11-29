// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/decode.hpp"
#include "adi/audio/pcm_stream.hpp"

#include "adi/appdata.hpp"
#include "adi/media/analysis_cache.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/aac_codec.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/publish_file.hpp"

#define DR_FLAC_NO_STDIO
#include "dr_flac.h"
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"
#define DR_WAV_NO_STDIO
#include "dr_wav.h"
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstdio>
#include <fstream>
#include <memory>
#include <limits>
#include <mutex>
#include <random>
#include <system_error>
#include <thread>
#if defined(_WIN32)
#include <share.h>
#endif

namespace adi::audio {
namespace fs = std::filesystem;

const char* toString(DecodeProblem p) {
    switch (p) {
    case DecodeProblem::AudioThread: return "decode.audio_thread";
    case DecodeProblem::Unreadable: return "decode.unreadable";
    case DecodeProblem::UnknownFormat: return "decode.unknown_format";
    case DecodeProblem::Corrupt: return "decode.corrupt";
    case DecodeProblem::Unsupported: return "decode.unsupported";
    case DecodeProblem::NoSpace: return "decode.no_space";
    case DecodeProblem::CacheWrite: return "decode.cache_write";
    case DecodeProblem::Cancelled: return "decode.cancelled";
    case DecodeProblem::CodecUnavailable: return "decode.codec_unavailable";
    case DecodeProblem::NoAudio: return "decode.no_audio";
    }
    return "decode.unknown";
}

DecodeError::DecodeError(DecodeProblem problem, const std::string& detail)
    : std::runtime_error(std::string(toString(problem)) + ": " + detail), problem_(problem) {}

// DF-E65: stb_vorbis keeps one process-wide CRC table. Every open rewrites it
// (start_decoder calls crc32_init), and finding a page reads it, which only
// stb_vorbis_stream_length_in_samples and the seek functions do here (the push
// API is compiled out). Rewriting it with the same values is still a data race,
// so every stb_vorbis call that can reach the table holds this one lock, and the
// fetched copy stays unpatched. Header parsing and the bounded end-of-stream
// length probe run one at a time; decoding packets never touches the table and
// stays parallel.
std::mutex& stbVorbisTableLock() {
    static std::mutex lock;
    return lock;
}

namespace {
void cancelled(std::stop_token stop) {
    if(stop.stop_requested())throw DecodeError(DecodeProblem::Cancelled,"decoding cancelled");
}

std::uint64_t saturatedAdd(std::uint64_t a,std::uint64_t b) noexcept {
    return b>std::numeric_limits<std::uint64_t>::max()-a?std::numeric_limits<std::uint64_t>::max():a+b;
}
bool fitsSpace(std::uint64_t free,std::uint64_t minimum,std::uint64_t incoming) noexcept {
    return free>=minimum && incoming<=free-minimum;
}
bool fitsSize(std::uint64_t used,std::uint64_t incoming,std::uint64_t maximum) noexcept {
    return incoming<=maximum && used<=maximum-incoming;
}

std::string display(const fs::path& p) {
    const auto u = p.generic_u8string();
    return {reinterpret_cast<const char*>(u.data()), u.size()};
}

// --- the byte source every decoder reads through ---------------------------------------

SourceFormat sniffBytes(std::istream&);

struct Stream {
    std::ifstream pathname;
    std::unique_ptr<std::istream> captured;
    std::istream& in;
    explicit Stream(const fs::path& p) : pathname(p, std::ios::binary), in(pathname) {}
    explicit Stream(std::unique_ptr<std::istream> input) : captured(std::move(input)), in(*captured) {}
};

std::size_t readBytes(void* user, void* out, std::size_t n) {
    auto& s = *static_cast<Stream*>(user);
    fileIoPoint();   // ADR-0151's audit: a read on the audio thread is counted
    s.in.read(static_cast<char*>(out), static_cast<std::streamsize>(n));
    const auto got = s.in.gcount();
    if (!s.in) s.in.clear();   // EOF must not poison a later seek
    return static_cast<std::size_t>(got);
}

// The three libraries' seek origins are distinct enums with the same values:
// 0 set, 1 current, 2 end.
bool seekBytes(void* user, int offset, int origin) {
    auto& s = *static_cast<Stream*>(user);
    const auto dir = origin == 0 ? std::ios::beg : origin == 1 ? std::ios::cur : std::ios::end;
    s.in.seekg(static_cast<std::streamoff>(offset), dir);
    if (!s.in) { s.in.clear(); return false; }
    return true;
}

bool tellBytes(void* user, std::int64_t* at) {
    auto& s = *static_cast<Stream*>(user);
    const auto pos = s.in.tellg();
    if (pos < 0) return false;
    *at = static_cast<std::int64_t>(pos);
    return true;
}

// --- one decoder interface over four libraries ------------------------------------------

class Decoder {
public:
    virtual ~Decoder() = default;
    std::uint32_t channels = 0;
    std::uint32_t rate = 0;
    std::uint64_t frames = 0;   // 0 when the format does not say
    /// Interleaved float frames; fewer than asked only at the end.
    virtual std::uint64_t read(float* out, std::uint64_t n) = 0;
};

class FlacDecoder final : public Decoder {
public:
    explicit FlacDecoder(const fs::path& p) : stream_(p) { initialize(p); }
    FlacDecoder(const fs::path& p, std::unique_ptr<std::istream> capture) : stream_(std::move(capture)) { initialize(p); }
    ~FlacDecoder() override { drflac_close(flac_); }
    std::uint64_t read(float* out, std::uint64_t n) override { return drflac_read_pcm_frames_f32(flac_, n, out); }
private:
    void initialize(const fs::path& p) {
        // Inspect this opened byte source, not a second lookup of its pathname.
        fileIoPoint();stream_.in.seekg(0,std::ios::end);
        const auto end=stream_.in.tellg();stream_.in.seekg(0,std::ios::beg);
        if(end<0 || !stream_.in)throw DecodeError(DecodeProblem::Unreadable,display(p)+": cannot read FLAC byte length");
        const auto bytes=static_cast<std::uint64_t>(end);
        std::unique_ptr<drflac,decltype(&drflac_close)> opened(drflac_open(
            [](void* u, void* o, std::size_t n) { return readBytes(u, o, n); },
            [](void* u, int off, drflac_seek_origin org) -> drflac_bool32 { return seekBytes(u, off, static_cast<int>(org)) ? DRFLAC_TRUE : DRFLAC_FALSE; },
            [](void* u, drflac_int64* at) -> drflac_bool32 { std::int64_t v = 0; if (!tellBytes(u, &v)) return DRFLAC_FALSE; *at = v; return DRFLAC_TRUE; },
            &stream_, nullptr),drflac_close);
        if (!opened) throw DecodeError(DecodeProblem::Corrupt, display(p) + ": not a readable FLAC stream");
        channels = opened->channels; rate = opened->sampleRate; frames = opened->totalPCMFrameCount;
        // RFC 9639 sections 4.1/8.2: at most 65535 samples per frame. Every
        // encoded frame takes at least one byte; including all metadata and
        // Ogg overhead makes this deliberately loose, even for constant audio.
        const auto minimumFrames=frames/65535+(frames%65535!=0?1U:0U);
        if(minimumFrames>bytes)throw DecodeError(DecodeProblem::Corrupt,display(p)+
            ": declared FLAC frames cannot fit encoded byte length");
        flac_=opened.release();
    }
    Stream stream_;
    drflac* flac_ = nullptr;
};

class WavDecoder final : public Decoder {   // AIFF, AIFC, and the WAVs WavReader refuses
public:
    explicit WavDecoder(const fs::path& p) : stream_(p) { initialize(p); }
    WavDecoder(const fs::path& p, std::unique_ptr<std::istream> capture) : stream_(std::move(capture)) { initialize(p); }
    ~WavDecoder() override { if (open_) drwav_uninit(&wav_); }
    std::uint64_t read(float* out, std::uint64_t n) override { return drwav_read_pcm_frames_f32(&wav_, n, out); }
private:
    void initialize(const fs::path& p) {
        const bool ok = drwav_init(&wav_,
            [](void* u, void* o, std::size_t n) { return readBytes(u, o, n); },
            [](void* u, int off, drwav_seek_origin org) -> drwav_bool32 { return seekBytes(u, off, static_cast<int>(org)) ? DRWAV_TRUE : DRWAV_FALSE; },
            [](void* u, drwav_int64* at) -> drwav_bool32 { std::int64_t v = 0; if (!tellBytes(u, &v)) return DRWAV_FALSE; *at = v; return DRWAV_TRUE; },
            &stream_, nullptr) == DRWAV_TRUE;
        if (!ok) throw DecodeError(DecodeProblem::Corrupt, display(p) + ": not a readable WAV or AIFF file");
        open_ = true;
        channels = wav_.channels; rate = wav_.sampleRate; frames = wav_.totalPCMFrameCount;
        // SC-391: a recorder that crashed leaves its size fields at zero (or at the streaming maximum): the
        // data runs to the end of the file, whole frames of it, as a cut-short download's does.
        if ((frames == 0 || wav_.dataChunkDataSize == 0xFFFFFFFFu) && wav_.fmt.blockAlign > 0) {
            const auto cursor = stream_.in.tellg();
            if (cursor < 0) return;
            stream_.in.seekg(0, std::ios::end);
            const auto end = stream_.in.tellg();
            stream_.in.clear();
            stream_.in.seekg(cursor);
            if (end >= 0 && stream_.in && static_cast<std::uint64_t>(end) > wav_.dataChunkDataPos) {
                auto bytes = static_cast<std::uint64_t>(end) - wav_.dataChunkDataPos;
                bytes -= bytes % wav_.fmt.blockAlign;
                wav_.dataChunkDataSize = bytes;
                wav_.bytesRemaining = bytes;
                wav_.totalPCMFrameCount = bytes / wav_.fmt.blockAlign;
                frames = wav_.totalPCMFrameCount;
            }
        }
    }
    Stream stream_;
    drwav wav_{};
    bool open_ = false;
};

class Mp3Decoder final : public Decoder {
public:
    explicit Mp3Decoder(const fs::path& p,bool scan=true) : stream_(p) { initialize(p, scan); }
    Mp3Decoder(const fs::path& p, std::unique_ptr<std::istream> capture) : stream_(std::move(capture)) {
        initialize(p, false);
    }
    ~Mp3Decoder() override { if (open_) drmp3_uninit(&mp3_); }
    std::uint64_t read(float* out, std::uint64_t n) override { return drmp3_read_pcm_frames_f32(&mp3_, n, out); }
private:
    void initialize(const fs::path& p, bool scan) {
        const bool ok = drmp3_init(&mp3_,
            [](void* u, void* o, std::size_t n) { return readBytes(u, o, n); },
            [](void* u, int off, drmp3_seek_origin org) -> drmp3_bool32 { return seekBytes(u, off, static_cast<int>(org)) ? DRMP3_TRUE : DRMP3_FALSE; },
            [](void* u, drmp3_int64* at) -> drmp3_bool32 { std::int64_t v = 0; if (!tellBytes(u, &v)) return DRMP3_FALSE; *at = v; return DRMP3_TRUE; },
            nullptr, &stream_, nullptr) == DRMP3_TRUE;
        if (!ok) throw DecodeError(DecodeProblem::Corrupt, display(p) + ": no MPEG audio frame decodes");
        open_ = true;
        channels = mp3_.channels; rate = mp3_.sampleRate;
        // The cache's legacy exact-length mode may scan. A pull stream keeps
        // an unknown length unknown and starts decoding immediately.
        if(scan || mp3_.totalPCMFrameCount!=DRMP3_UINT64_MAX)
            frames = drmp3_get_pcm_frame_count(&mp3_);
    }
    Stream stream_;
    drmp3 mp3_{};
    bool open_ = false;
};

class VorbisDecoder final : public Decoder {
public:
    // stb owns the cursor, this wrapper owns the native file. No whole-file
    // compressed allocation; its existing 2 GiB seek bound remains explicit.
    explicit VorbisDecoder(const fs::path& p) {
        std::error_code ec;
        const auto size = fs::file_size(p, ec);
        if (ec) throw DecodeError(DecodeProblem::Unreadable, display(p) + ": " + ec.message());
        checkSize(p,size);
        std::FILE* native=nullptr;
        fileIoPoint();
#if defined(_WIN32)
        // Not _wfopen_s: its secure mode denies every other writer while this
        // stream is open, a lock POSIX fopen and the ifstream FLAC/MP3/WAV
        // readers never take. Share as they do; the cache and progressive jobs
        // re-hash the source after decoding and refuse one that changed.
        native=_wfsopen(p.c_str(),L"rb",_SH_DENYNO);
#else
        native=std::fopen(p.c_str(),"rb");
#endif
        file_.reset(native);
        initialize(p,size);
    }
    VorbisDecoder(const fs::path& p, media::detail::NativeReadFile capture, std::uint64_t size)
        : file_(std::move(capture)) {
        checkSize(p,size);
        initialize(p,size);
    }
    ~VorbisDecoder() override { stb_vorbis_close(vorbis_); }
    // Decoding packets never reads the CRC table. A future stb_vorbis_seek or
    // stb_vorbis_seek_frame call, or another stream-length call, must hold
    // stbVorbisTableLock(), as must any further open.
    std::uint64_t read(float* out, std::uint64_t n) override {
        fileIoPoint();
        std::uint64_t done = 0;
        while (done < n) {
            const auto want = static_cast<int>(std::min<std::uint64_t>(n - done, 4096) * channels);
            const int got = stb_vorbis_get_samples_float_interleaved(vorbis_, static_cast<int>(channels), out + static_cast<std::size_t>(done) * channels, want);
            if (got <= 0) break;
            done += static_cast<std::uint64_t>(got);
        }
        return done;
    }
private:
    static void checkSize(const fs::path& path, std::uintmax_t bytes) {
        if (bytes > static_cast<std::uintmax_t>(INT_MAX))
            throw DecodeError(DecodeProblem::Unsupported, display(path) + ": an Ogg file over 2 GiB");
    }
    void initialize(const fs::path& p, std::uintmax_t size) {
        if(!file_)throw DecodeError(DecodeProblem::Unreadable,display(p)+": cannot open Ogg");
        int error = 0;
        stb_vorbis_info info{};
        unsigned int length = 0;
        {
            const std::lock_guard<std::mutex> lock(stbVorbisTableLock());
            vorbis_ = stb_vorbis_open_file_section(file_.get(),0,&error,nullptr,static_cast<unsigned int>(size));
            if (vorbis_) {
                info = stb_vorbis_get_info(vorbis_);
                length = stb_vorbis_stream_length_in_samples(vorbis_);
            }
        }
        if (!vorbis_) throw DecodeError(DecodeProblem::Corrupt, display(p) + ": not a readable Ogg Vorbis stream (stb_vorbis error " + std::to_string(error) + ")");
        channels = static_cast<std::uint32_t>(info.channels); rate = info.sample_rate;
        frames = length;
    }
    media::detail::NativeReadFile file_;
    stb_vorbis* vorbis_ = nullptr;
};

/// Ogg holds Vorbis or FLAC; the first packet says which.
bool oggIsFlac(std::istream& input) {
    std::array<char, 34> header{};
    input.read(header.data(), static_cast<std::streamsize>(header.size()));
    return input.gcount() == static_cast<std::streamsize>(header.size()) &&
        std::string_view(header.data() + 28, 5) == "\x7F" "FLAC";
}
bool oggIsFlac(const fs::path& p) {
    std::ifstream input(p, std::ios::binary);
    return oggIsFlac(input);
}

std::unique_ptr<Decoder> openDecoder(const fs::path& p, SourceFormat f,bool scan=true) {
    switch (f) {
    case SourceFormat::Flac: return std::make_unique<FlacDecoder>(p);
    case SourceFormat::Riff:
    case SourceFormat::Aiff: return std::make_unique<WavDecoder>(p);
    case SourceFormat::Mp3: return std::make_unique<Mp3Decoder>(p,scan);
    case SourceFormat::Ogg:
        if (oggIsFlac(p)) return std::make_unique<FlacDecoder>(p);
        return std::make_unique<VorbisDecoder>(p);
    case SourceFormat::Mp4:
    case SourceFormat::Adts:
    case SourceFormat::Unknown: break;
    }
    throw DecodeError(DecodeProblem::UnknownFormat, display(p));
}

/// Decodes `source` to a float WAV at `out`. `reserve` is told the size
/// before a byte is written, and may refuse.
void decodeTo(const fs::path& source, SourceFormat format, const fs::path& out,
              const std::function<void(std::uint64_t)>& reserve,std::stop_token stop,
              const std::function<void()>& checkpoint) {
    const auto service=[&]{cancelled(stop);if(checkpoint)checkpoint();cancelled(stop);};
    service();
    if(format==SourceFormat::Mp4 || format==SourceFormat::Adts) {
        try {
            AacTrack track;
            if(format==SourceFormat::Adts)track=readAdts(source);
            else {auto movie=readAacAudioMovie(source);track=std::move(movie.tracks.front());}
            const auto info=aacConfig(track.config);
            if(track.frames>(std::numeric_limits<std::uint64_t>::max()-4096)/(info.channels*4U))
                throw DecodeError(DecodeProblem::Unsupported,"AAC decoded size overflow");
            reserve(track.frames*info.channels*4+4096);cancelled(stop);
            if(!aacCodecAvailable())throw DecodeError(DecodeProblem::CodecUnavailable,display(source)+": native AAC codec unavailable on this system ("+aacUnavailableReason()+")");
            decodeAac(track,out,service);service();return;
        } catch(const DecodeError&){throw;}
        catch(const AacTransportError& error) {
            const auto kind=error.problem()==AacTransportProblem::NoAudio?DecodeProblem::NoAudio:
                error.problem()==AacTransportProblem::Unsupported?DecodeProblem::Unsupported:DecodeProblem::Corrupt;
            throw DecodeError(kind,display(source)+": "+error.what());
        } catch(const fs::filesystem_error& error){throw DecodeError(DecodeProblem::Unreadable,error.what());}
        catch(const std::exception& error){throw DecodeError(DecodeProblem::Corrupt,error.what());}
    }
    auto d = openDecoder(source, format);
    if (d->channels == 0 || d->channels > kMaxDecodeChannels)
        throw DecodeError(DecodeProblem::Unsupported, display(source) + ": " + std::to_string(d->channels) + " channels");
    if (d->rate == 0 || d->rate > kMaxDecodeRate)
        throw DecodeError(DecodeProblem::Unsupported, display(source) + ": " + std::to_string(d->rate) + " Hz, over 768 kHz");
    if(d->frames>(std::numeric_limits<std::uint64_t>::max()-4096)/(d->channels*4U))
        throw DecodeError(DecodeProblem::Unsupported,"decoded audio size overflow");
    reserve(d->frames * d->channels * 4 + 4096);cancelled(stop);

    constexpr std::uint32_t block = 4096;
    std::vector<float> buffer(static_cast<std::size_t>(block) * d->channels);
    std::uint64_t done = 0;
    try {
        WavWriter w(out, d->rate, static_cast<std::uint16_t>(d->channels), WavFormat::Float32);
        for (;;) {
            service();
            std::uint64_t got = 0;
            try {
                got = d->read(buffer.data(), block);
            } catch (const DecodeError &failure) {
                // SC-391: a download cut short plays as far as it goes: damage after some audio ends it there.
                if (failure.problem() != DecodeProblem::Corrupt || done == 0)
                    throw;
                break;
            }
            if (got == 0) break;
            w.write(buffer.data(), static_cast<std::uint32_t>(got));
            done += got;
        }
        w.close();
    } catch (const DecodeError&) {
        throw;
    } catch (const std::exception& e) {
        throw DecodeError(DecodeProblem::CacheWrite, display(out) + ": " + e.what());
    }
    if (done == 0) throw DecodeError(DecodeProblem::Corrupt, display(source) + ": no audio decodes");
    // SC-391: fewer frames than the header declares is a file cut short: it plays as far as it goes. More
    // than it declares is a damaged one.
    if (d->frames != 0 && done > d->frames)
        throw DecodeError(DecodeProblem::Corrupt, display(source) + ": decoded " + std::to_string(done) +
                                                      " of " + std::to_string(d->frames) + " frames; the file is damaged");
}

bool isHash(const std::string& s) {
    return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string uniqueSuffix() {
    std::random_device rd;
    std::uniform_int_distribution<std::uint64_t> pick;
    const auto v = pick(rd) ^ static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    std::array<char, 17> hex{};
    for (std::size_t i = 0; i < 16; ++i) hex[i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15U];
    return std::string(hex.data(), 16);
}

class CapturedAacDecoder final : public Decoder {
public:
    CapturedAacDecoder(const fs::path& path, const media::FileRevision& revision,
                       SourceFormat format, std::istream& source, std::stop_token stop) {
        const auto checkpoint = [&] {
            cancelled(stop);
            std::error_code error;
            if (media::readFileRevision(path, error) != revision)
                throw DecodeError(DecodeProblem::Unreadable, "captured AAC source changed");
        };
        checkpoint();
        if (!aacCodecAvailable())
            throw DecodeError(DecodeProblem::CodecUnavailable, aacUnavailableReason());
        const auto prefix = detail::readAacPrefix(source, revision.size, format == SourceFormat::Adts, checkpoint);
        const auto folder = fs::temp_directory_path() / ("adi-aac-" + uniqueSuffix());
        if (!fs::create_directory(folder)) throw DecodeError(DecodeProblem::CacheWrite, "cannot reserve AAC preview");
        struct Cleanup {
            const fs::path& path;
            ~Cleanup() {
                std::error_code error;
                fs::remove_all(path, error);
            }
        } cleanup{folder};
#if !defined(_WIN32)
        fs::permissions(folder, fs::perms::owner_all);
#endif
        const auto staged = folder / "input.m4a";
        detail::writeAacPrefixMovie(staged, prefix, source, checkpoint);
        std::error_code error;
        const auto stageRevision = media::readFileRevision(staged, error);
        if (!stageRevision) throw DecodeError(DecodeProblem::CacheWrite, "cannot read staged AAC preview");
        const auto stagedTrack = readAacAudioMovie(staged).tracks.front();
        if (stagedTrack.frames != prefix.frames || stagedTrack.priming != prefix.priming ||
            stagedTrack.config != prefix.config || stagedTrack.packets.size() != prefix.packets.size())
            throw DecodeError(DecodeProblem::Corrupt, "AAC preview rewrap changed timing");
        channels = aacConfig(prefix.config).channels;
        rate = prefix.sampleRate;
        frames = prefix.frames;
        const auto total = static_cast<std::size_t>(frames) * channels;
        samples_.reserve(total);
        decodeAacPcm(stagedTrack, folder / "native", [&](std::span<const float> block) {
            checkpoint();
            if (block.empty() || block.size() % channels || block.size() > total - samples_.size())
                throw DecodeError(DecodeProblem::Corrupt, "AAC preview exceeded its PCM extent");
            samples_.insert(samples_.end(), block.begin(), block.end());
        }, checkpoint);
        checkpoint();
        if (samples_.size() != total || media::readFileRevision(staged, error) != stageRevision)
            throw DecodeError(DecodeProblem::Corrupt, "staged AAC preview changed or ended early");
    }

    std::uint64_t read(float* output, std::uint64_t requested) override {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(
            requested, (samples_.size() - cursor_) / channels)) * channels;
        std::copy_n(samples_.data() + cursor_, count, output);
        cursor_ += count;
        return count / channels;
    }

private:
    std::vector<float> samples_;
    std::size_t cursor_ = 0;
};

}  // namespace

struct PcmStream::Impl {
    std::unique_ptr<Decoder> decoder;
    PcmStreamInfo info;
    const std::thread::id owner=std::this_thread::get_id();
    std::uint64_t produced=0;
    bool ended=false,failed=false;
    std::optional<DecodeProblem> problem;
    std::string error;
    struct CapturedSource {
        fs::path path;
        media::FileRevision revision;
        std::vector<float> block;
        void requireCurrent() const {
            std::error_code failure;
            if (media::readFileRevision(path, failure) != revision)
                throw DecodeError(DecodeProblem::Unreadable,"captured PCM source changed");
        }
    };
    std::optional<CapturedSource> captured;
};
PcmStream::PcmStream(std::unique_ptr<Impl> impl):impl_(std::move(impl)){}
PcmStream::~PcmStream()=default;
const PcmStreamInfo& PcmStream::info()const noexcept{return impl_->info;}
std::uint64_t PcmStream::framesRead()const noexcept{return impl_->produced;}
std::optional<DecodeProblem> PcmStream::problem()const noexcept{return impl_->problem;}
const std::string& PcmStream::error()const noexcept{return impl_->error;}
PcmReadResult PcmStream::read(std::span<float> output,std::stop_token stop) {
    if(onAudioThread)return {PcmReadStatus::AudioThread,0};
    if(std::this_thread::get_id()!=impl_->owner)return {PcmReadStatus::WrongOwner,0};
    const auto channels=impl_->info.channels;
    if(output.empty() || output.size()%channels!=0 || output.size()/channels>65536)
        return {PcmReadStatus::InvalidBuffer,0};
    if(stop.stop_requested())return {PcmReadStatus::Cancelled,0};
    if(impl_->failed)return {PcmReadStatus::Failed,0};
    if(impl_->ended)return {PcmReadStatus::End,0};
    try {
        fileIoPoint();
        const auto requested=output.size()/channels;
        auto target=output;
        if (impl_->captured) {
            impl_->captured->requireCurrent();
            impl_->captured->block.resize(output.size());
            target=impl_->captured->block;
        }
        const auto got=impl_->decoder->read(target.data(),requested);
        if (impl_->captured) impl_->captured->requireCurrent();
        if(got>requested || got>std::numeric_limits<std::uint64_t>::max()-impl_->produced)
            throw DecodeError(DecodeProblem::Corrupt,"PCM decoder exceeded its requested span/counter");
        if(impl_->info.frames && (impl_->produced>*impl_->info.frames || got>*impl_->info.frames-impl_->produced))
            throw DecodeError(DecodeProblem::Corrupt,"PCM decoder exceeded its declared frame count");
        if(got==0) {
            if(impl_->info.frames && impl_->produced!=*impl_->info.frames)
                throw DecodeError(DecodeProblem::Corrupt,"PCM source ended before its declared frame count");
            impl_->ended=true;return {PcmReadStatus::End,0};
        }
        if (impl_->captured) std::copy_n(target.data(),static_cast<std::size_t>(got)*channels,output.data());
        impl_->produced+=got;return {PcmReadStatus::Frames,static_cast<std::uint32_t>(got)};
    } catch(const DecodeError& failure){impl_->problem=failure.problem();impl_->error=failure.what();}
    catch(const std::bad_alloc&){impl_->problem.reset();impl_->error="out of memory";}
    catch(const std::exception& failure){impl_->problem=DecodeProblem::Corrupt;impl_->error=failure.what();}
    impl_->failed=true;return {PcmReadStatus::Failed,0};
}
PcmOpenResult openPcmStream(const fs::path& source,std::stop_token stop) {
    PcmOpenResult result;
    if(onAudioThread){result.status=PcmOpenStatus::AudioThread;return result;}
    if(stop.stop_requested()){result.status=PcmOpenStatus::Cancelled;return result;}
    try {
        fileIoPoint();std::error_code error;
        if(!fs::is_regular_file(source,error))throw DecodeError(DecodeProblem::Unreadable,display(source)+": not a readable regular file");
        const auto format=sniff(source);auto decoder=openDecoder(source,format,false);
        if(decoder->channels==0 || decoder->channels>kMaxDecodeChannels || decoder->rate==0 || decoder->rate>kMaxDecodeRate)
            throw DecodeError(DecodeProblem::Unsupported,display(source)+": unsupported PCM rate/channel count");
        if(stop.stop_requested()){result.status=PcmOpenStatus::Cancelled;return result;}
        auto impl=std::make_unique<PcmStream::Impl>();
        impl->info={format,decoder->rate,decoder->channels,{}};
        if(decoder->frames!=0 || format==SourceFormat::Riff || format==SourceFormat::Aiff)impl->info.frames=decoder->frames;
        impl->decoder=std::move(decoder);
        result.stream=std::unique_ptr<PcmStream>(new PcmStream(std::move(impl)));result.status=PcmOpenStatus::Ready;
    } catch(const DecodeError& failure){result.problem=failure.problem();result.error=failure.what();}
    catch(const std::bad_alloc&){result.error="out of memory";}
    catch(const std::exception& failure){result.problem=DecodeProblem::Unreadable;result.error=failure.what();}
    return result;
}

PcmOpenResult openCapturedPcmStream(const fs::path& path, const media::FileRevision& revision, std::stop_token stop) {
    PcmOpenResult result;
    if (onAudioThread) {result.status=PcmOpenStatus::AudioThread;return result;}
    if (stop.stop_requested()) {result.status=PcmOpenStatus::Cancelled;return result;}
    try {
        if (!path.is_absolute()) throw DecodeError(DecodeProblem::Unreadable,"captured PCM path must be absolute");
        std::error_code error;
        auto input=media::openReadStreamAtRevision(path,revision,error);
        if (!input) throw DecodeError(DecodeProblem::Unreadable,"cannot open the captured PCM revision: "+error.message());
        const auto format=sniffBytes(*input);
        input->clear();
        input->seekg(0);
        if (!*input) throw DecodeError(DecodeProblem::Unreadable,"cannot seek the captured PCM source");
        const bool oggFlac=format==SourceFormat::Ogg && oggIsFlac(*input);
        if (oggFlac) {
            input->clear();
            input->seekg(0);
            if (!*input) throw DecodeError(DecodeProblem::Unreadable,"cannot seek the captured Ogg FLAC source");
        }
        std::unique_ptr<Decoder> decoder;
        switch (format) {
        case SourceFormat::Flac: decoder=std::make_unique<FlacDecoder>(path,std::move(input)); break;
        case SourceFormat::Aiff: decoder=std::make_unique<WavDecoder>(path,std::move(input)); break;
        case SourceFormat::Mp3: decoder=std::make_unique<Mp3Decoder>(path,std::move(input)); break;
        case SourceFormat::Ogg:
            if (oggFlac) decoder=std::make_unique<FlacDecoder>(path,std::move(input));
            else {
                auto file=media::detail::takeNativeReadFile(input,error);
                if (!file) throw DecodeError(DecodeProblem::Unreadable,display(path)+": "+error.message());
                decoder=std::make_unique<VorbisDecoder>(path,std::move(file),revision.size);
            }
            break;
        case SourceFormat::Mp4:
        case SourceFormat::Adts:
            decoder=std::make_unique<CapturedAacDecoder>(path,revision,format,*input,stop);
            break;
        default: throw DecodeError(DecodeProblem::UnknownFormat,"captured source does not have a supported native reader");
        }
        if (!decoder->channels || decoder->channels>kMaxDecodeChannels || !decoder->rate || decoder->rate>kMaxDecodeRate)
            throw DecodeError(DecodeProblem::Unsupported,"captured source has unsupported PCM dimensions");
        if (stop.stop_requested()) {result.status=PcmOpenStatus::Cancelled;return result;}
        auto impl=std::make_unique<PcmStream::Impl>();
        impl->captured.emplace(PcmStream::Impl::CapturedSource{path,revision,{}});
        impl->captured->requireCurrent();
        impl->info={format,decoder->rate,decoder->channels,{}};
        if (decoder->frames) impl->info.frames=decoder->frames;
        impl->decoder=std::move(decoder);
        result.stream=std::unique_ptr<PcmStream>(new PcmStream(std::move(impl)));
        result.status=PcmOpenStatus::Ready;
    } catch (const DecodeError& failure) {
        if (failure.problem() == DecodeProblem::Cancelled) result.status = PcmOpenStatus::Cancelled;
        result.problem=failure.problem();result.error=failure.what();
    } catch (const AacTransportError& failure) {
        result.problem=failure.problem()==AacTransportProblem::Unsupported ? DecodeProblem::Unsupported :
            (failure.problem()==AacTransportProblem::NoAudio ? DecodeProblem::NoAudio : DecodeProblem::Corrupt);
        result.error=failure.what();
    }
    catch (const std::bad_alloc&) {result.error="out of memory";}
    catch (const std::exception& failure) {result.problem=DecodeProblem::Unreadable;result.error=failure.what();}
    return result;
}

namespace {
SourceFormat sniffBytes(std::istream& in) {
    std::array<unsigned char, 12> b{};
    in.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()));
    const auto n = static_cast<std::size_t>(in.gcount());
    auto is = [&](std::size_t at, const char* tag) {
        const auto len = std::char_traits<char>::length(tag);
        return n >= at + len && std::equal(tag, tag + len, b.begin() + static_cast<std::ptrdiff_t>(at),
                                           [](char a, unsigned char c) { return static_cast<unsigned char>(a) == c; });
    };
    if (is(0, "RIFF") || is(0, "RIFX") || is(0, "RF64") || is(0, "BW64") || is(0, "riff")) return SourceFormat::Riff;
    if (is(0, "FORM") && (is(8, "AIFF") || is(8, "AIFC"))) return SourceFormat::Aiff;
    if (is(0, "fLaC")) return SourceFormat::Flac;
    if (is(0, "OggS")) return SourceFormat::Ogg;
    if (is(4,"ftyp")) return SourceFormat::Mp4;
    if (n>=2 && b[0]==0xff && (b[1]&0xf6)==0xf0) return SourceFormat::Adts;
    if (is(0, "ID3")) return SourceFormat::Mp3;
    if (n >= 2 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0 && (b[1] & 0x06) != 0) return SourceFormat::Mp3;
    return SourceFormat::Unknown;
}
} // namespace

SourceFormat sniff(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw DecodeError(DecodeProblem::Unreadable, display(p) + ": cannot be opened");
    return sniffBytes(in);
}

DecodeCacheLimits limitsFromSettings(const nlohmann::json& values) {
    DecodeCacheLimits l;
    auto mb = [&](const char* key, std::uint64_t& out) {
        if (!values.is_object()) return;
        const auto it = values.find(key);
        if (it == values.end() || !it->is_number()) return;
        const double v = it->get<double>();
        if (v >= 0 && v < 1e12) out = static_cast<std::uint64_t>(v) << 20;
    };
    mb(kCacheMaxSizeKey, l.maxBytes);
    mb(kCacheMinFreeKey, l.minFreeBytes);
    return l;
}

// --- the cache --------------------------------------------------------------------------

DecodeCache::DecodeCache(fs::path folder, DecodeCacheLimits limits, DecodeCacheHooks hooks)
    : folder_(std::move(folder)), limits_(limits), hooks_(std::move(hooks)) {
    if (!hooks_.clock)
        hooks_.clock = [] {
            return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        };
    if (!hooks_.freeSpace)
        hooks_.freeSpace = [](const fs::path& p) -> std::uint64_t {
            std::error_code ec;
            const auto s = fs::space(p, ec);
            return ec ? UINT64_MAX : static_cast<std::uint64_t>(s.available);
        };
    if (folder_.empty()) return;
    std::error_code ec;
    const auto status = fs::symlink_status(folder_, ec);
    if ((!ec && fs::is_symlink(status)) || (ec && ec != std::errc::no_such_file_or_directory)) {
        folder_.clear();
        return;
    }
    ec.clear();
    fs::create_directories(folder_, ec);
    loadIndex();
}

fs::path DecodeCache::fileFor(const std::string& hash) const { return folder_.empty() ? fs::path{} : folder_ / (hash + ".wav"); }

std::int64_t DecodeCache::stamp() {
    // A representable but extreme index hint must not overflow on the next use.
    const auto next = lastStamp_ == std::numeric_limits<std::int64_t>::max() ? lastStamp_ : lastStamp_ + 1;
    lastStamp_ = std::max(hooks_.clock(), next);
    return lastStamp_;
}

std::uint64_t DecodeCache::freeBytes() const { return hooks_.freeSpace(folder_); }

void DecodeCache::loadIndex() {
    // The index is a hint (sizes and last use); the files are the truth.
    std::ifstream in(folder_ / "index.json", std::ios::binary);
    if (in) {
        const auto index = nlohmann::json::parse(in, nullptr, false);
        if (index.is_object() && index.contains("entries") && index["entries"].is_object()) {
            const auto& entries = index["entries"];
            for (const auto& [hash, e] : entries.items()) {
                if (!isHash(hash) || !e.is_object()) continue;
                Item item;
                if (const auto use = e.find("lastUse"); use != e.end()) {
                    if (!use->is_number_integer()) continue;
                    if (use->is_number_unsigned()) {
                        const auto value = use->get<std::uint64_t>();
                        if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) continue;
                        item.lastUse = static_cast<std::int64_t>(value);
                    } else item.lastUse = use->get<std::int64_t>();
                }
                items_[hash] = item;
            }
        }
    }
    std::error_code ec;
    std::map<std::string, Item> present;
    for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& p = it->path();
        const auto stem = display(p.stem());   // never .string(): a stray non-ASCII name throws on Windows
        if (p.extension() != ".wav" || !isHash(stem)) continue;
        std::error_code sizeError;
        const auto bytes = fs::file_size(p, sizeError);
        if (sizeError) continue;
        auto item = items_.count(stem) ? items_[stem] : Item{};
        item.bytes = static_cast<std::uint64_t>(bytes);
        present[stem] = item;
        lastStamp_ = std::max(lastStamp_, item.lastUse);
    }
    items_ = std::move(present);
}

void DecodeCache::saveIndex() const {
    if (folder_.empty()) return;
    nlohmann::json entries = nlohmann::json::object();
    for (const auto& [hash, item] : items_) entries[hash] = {{"bytes", item.bytes}, {"lastUse", item.lastUse}};
    const nlohmann::json index = {{"schema", 1}, {"entries", entries}};
    const auto tmp = folder_ / ("index.json.tmp-" + uniqueSuffix());
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << index.dump(1);
        if (!out) { std::error_code ec; fs::remove(tmp, ec); return; }
    }
    std::error_code ec;
    fs::rename(tmp, folder_ / "index.json", ec);
    if (ec) fs::remove(tmp, ec);
}

std::uint64_t DecodeCache::totalBytes() const {
    std::lock_guard lock(mutex_);
    std::uint64_t total = 0;
    for (const auto& [hash, item] : items_) total = saturatedAdd(total,item.bytes);
    return total;
}

void DecodeCache::admitSpace(std::uint64_t incoming,const std::string& keep) {
    // Called with mutex_ held. This is an estimated refusal preflight, not a disk-space
    // reservation: a later writer or undeletable file still needs the final check.
    if(folder_.empty())throw DecodeError(DecodeProblem::CacheWrite,"application cache folder is unavailable");
    if (usesApplicationBudget_) {
        const auto limits = media::defaultAnalysisCacheLimits();
        limits_ = {limits.maximumBytes, limits.minimumFreeBytes};
    }
    if(incoming>limits_.maxBytes)throw DecodeError(DecodeProblem::NoSpace,
        "estimated decoded size "+std::to_string(incoming)+" bytes exceeds cache maximum "+std::to_string(limits_.maxBytes));
    if (usesApplicationBudget_) {
        media::defaultAnalysisCache().maintainForDecoder(*this, incoming, keep, true);
        const auto available = freeBytes();
        if (!fitsSpace(available, limits_.minFreeBytes, incoming))
            throw DecodeError(DecodeProblem::NoSpace,"decoded output cannot keep the media cache's minimum free space");
        return;
    }
    const auto free=freeBytes();
    if(!fitsSpace(free,limits_.minFreeBytes,incoming)) {
        std::uint64_t reclaimable=0;
        for(const auto& [hash,item]:items_) {
            if(item.pins>0 || hash==keep)continue;
            // Missing/stale index entries cannot free bytes; inaccessible and
            // non-regular entries are not an admissible source of headroom.
            const auto file=fileFor(hash);std::error_code error;
            if(!fs::is_regular_file(fs::symlink_status(file,error)) || error)continue;
            const auto bytes=fs::file_size(file,error);
            if(!error)reclaimable=saturatedAdd(reclaimable,static_cast<std::uint64_t>(bytes));
        }
        const auto reachable=saturatedAdd(free,reclaimable);
        if(!fitsSpace(reachable,limits_.minFreeBytes,incoming)) {
            const auto headroom=reachable>=limits_.minFreeBytes?reachable-limits_.minFreeBytes:0;
            throw DecodeError(DecodeProblem::NoSpace,"estimated decoded size "+std::to_string(incoming)+
                " bytes exceeds estimated reachable disk headroom "+std::to_string(headroom)+" bytes after minimum free space");
        }
    }
    evict(incoming,keep);
    const auto after=freeBytes();
    if(!fitsSpace(after,limits_.minFreeBytes,incoming)) {
        const auto headroom=after>=limits_.minFreeBytes?after-limits_.minFreeBytes:0;
        throw DecodeError(DecodeProblem::NoSpace,"estimated decoded size "+std::to_string(incoming)+
            " bytes exceeds available disk headroom "+std::to_string(headroom)+" bytes after eviction");
    }
}

void DecodeCache::evict(std::uint64_t incoming, const std::string& keep) {
    // Called with the lock held.
    if (usesApplicationBudget_ && !folder_.empty()) {
        media::defaultAnalysisCache().maintainForDecoder(*this, incoming, keep, false);
        return;
    }
    auto total = [&] {
        std::uint64_t t = 0;
        for (const auto& [hash, item] : items_) t = saturatedAdd(t,item.bytes);
        return t;
    };
    auto over = [&] {
        return !fitsSize(total(),incoming,limits_.maxBytes) || !fitsSpace(freeBytes(),limits_.minFreeBytes,incoming);
    };
    std::vector<std::string> busy;
    while (over()) {
        const std::string* oldest = nullptr;
        std::int64_t when = 0;
        for (const auto& [hash, item] : items_) {
            if (item.pins > 0 || hash == keep || std::find(busy.begin(), busy.end(), hash) != busy.end()) continue;
            if (!oldest || item.lastUse < when) { oldest = &hash; when = item.lastUse; }
        }
        if (!oldest) {
            problems_.push_back(!fitsSize(total(),incoming,limits_.maxBytes)
                ? "decode cache over its maximum size: every file left in it is in use"
                : "decode cache below its minimum free space: every file left in it is in use");
            return;
        }
        const auto hash = *oldest;
        std::error_code ec;
        fs::remove(fileFor(hash), ec);
        // Another process may hold it open (Windows refuses the delete): skip
        // it, never fail a decode over it.
        if (ec) { busy.push_back(hash); continue; }
        items_.erase(hash);
        ++stats_.evictions;
    }
}

fs::path DecodeCache::playable(const fs::path& source){return playable(source,{});}
fs::path DecodeCache::playable(const fs::path& source,std::stop_token stop) {
    if (onAudioThread)
        throw DecodeError(DecodeProblem::AudioThread, display(source) + ": decoding is never done on the audio thread");
    cancelled(stop);
    const auto format = sniff(source);
    if (format == SourceFormat::Riff) {
        try {
            WavReader probe(source);
            std::lock_guard lock(mutex_);
            ++stats_.passthrough;
            return source;
        } catch (const std::exception&) {
            // A WAV the reader refuses: decoded like any other format.
        }
    }
    if (format == SourceFormat::Unknown)
        throw DecodeError(DecodeProblem::UnknownFormat, display(source) + ": not WAV, AIFF, FLAC, MP3, Ogg Vorbis or AAC");
    if (folder_.empty()) throw DecodeError(DecodeProblem::CacheWrite, "application cache folder is unavailable");
    const auto hash = media::blake3File(source,stop);cancelled(stop);
    if (!hash) throw DecodeError(DecodeProblem::Unreadable, display(source) + ": cannot be hashed");
    const auto target = fileFor(hash.hex);

    {
        std::lock_guard lock(mutex_);
        std::error_code ec;
        if (fs::exists(target, ec)) {   // decoded before, by this process or another
            try {
                if(!fs::is_regular_file(fs::symlink_status(target)))throw std::runtime_error("not a real regular file");
                WavReader probe(target);
                if(!probe.frames() || !probe.channels() || probe.channels()>kMaxDecodeChannels || !probe.sampleRate() || probe.sampleRate()>kMaxDecodeRate)
                    throw std::runtime_error("unsupported cached audio dimensions");
            } catch(const std::exception& error) {throw DecodeError(DecodeProblem::CacheWrite,display(target)+": incomplete/invalid cache target: "+error.what());}
            auto& item = items_[hash.hex];
            item.bytes = static_cast<std::uint64_t>(fs::file_size(target, ec));
            item.lastUse = stamp();
            ++item.pins;
            ++stats_.hits;
            saveIndex();
            return target;
        }
    }

    std::error_code ec;
    fs::create_directories(folder_, ec);
    if (!fs::is_directory(folder_, ec))
        throw DecodeError(DecodeProblem::CacheWrite, display(folder_) + ": the cache folder cannot be made");
    const auto partial = folder_ / (hash.hex + ".wav.partial-" + uniqueSuffix());
    try {
        decodeTo(source, format, partial, [&](std::uint64_t estimate) {
            std::lock_guard lock(mutex_);
            admitSpace(estimate,hash.hex);
        },stop,hooks_.checkpoint);
        cancelled(stop);const auto after=media::blake3File(source,stop);cancelled(stop);
        if(!after || after.hex!=hash.hex)throw DecodeError(DecodeProblem::Unreadable,"source changed during decoding");
        const auto published = media::publishFile(partial, target, {},
                                                  media::PublishPolicy::VerifiedCopyFallback);
        if(published.status==media::PublishStatus::exists) {
            if(!fs::is_regular_file(fs::symlink_status(target)))throw DecodeError(DecodeProblem::CacheWrite,"cache target is not a real regular file");
            {
                WavReader expected(partial),actual(target);
                if(expected.frames()!=actual.frames() || expected.sampleRate()!=actual.sampleRate() || expected.channels()!=actual.channels())
                    throw DecodeError(DecodeProblem::CacheWrite,"concurrent cache target has different audio dimensions");
            }
            fs::remove(partial);
        } else if(published.status!=media::PublishStatus::published)throw DecodeError(DecodeProblem::CacheWrite,published.error);
        if(hooks_.afterPublish)hooks_.afterPublish();
    } catch (...) {
        fs::remove(partial, ec);
        throw;
    }

    std::lock_guard lock(mutex_);
    auto& item = items_[hash.hex];
    item.bytes = static_cast<std::uint64_t>(fs::file_size(target, ec));
    item.lastUse = stamp();
    ++stats_.decodes;
    evict(0, hash.hex);
    saveIndex();
    // Publication is complete: cancellation leaves useful, counted PCM, but
    // must not acquire a lease for a path the caller will never receive.
    cancelled(stop);
    ++item.pins;
    return target;
}

void DecodeCache::release(const fs::path& cached) {
    std::lock_guard lock(mutex_);
    const auto it = items_.find(display(cached.stem()));
    if (it != items_.end() && it->second.pins > 0 && cached.parent_path() == folder_) --it->second.pins;
}

void DecodeCache::setLimits(DecodeCacheLimits l) {
    std::lock_guard lock(mutex_);
    limits_ = l;
    if (usesApplicationBudget_) media::setDefaultAnalysisCacheLimits({l.maxBytes, l.minFreeBytes});
}

DecodeCacheLimits DecodeCache::limits() const {
    std::lock_guard lock(mutex_);
    if (usesApplicationBudget_) {
        const auto limits = media::defaultAnalysisCacheLimits();
        return {limits.maximumBytes, limits.minimumFreeBytes};
    }
    return limits_;
}

void DecodeCache::trim() {
    std::lock_guard lock(mutex_);
    evict(0, {});
    saveIndex();
}

std::vector<DecodeCache::Entry> DecodeCache::entries() const {
    std::lock_guard lock(mutex_);
    std::vector<Entry> out;
    for (const auto& [hash, item] : items_) out.push_back({hash, item.bytes, item.lastUse, item.pins});
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return a.lastUse < b.lastUse; });
    return out;
}

DecodeCache::Stats DecodeCache::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

std::vector<std::string> DecodeCache::problems() const {
    std::lock_guard lock(mutex_);
    return problems_;
}

DecodeCache& defaultDecodeCache() {
    const auto& root = appdata::processCacheRoot();
    static DecodeCache cache(root.empty() ? fs::path{} : root / "decoded");
    static const bool paired = (cache.usesApplicationBudget_ = true);
    (void)paired;
    return cache;
}

fs::path playableFile(const fs::path& source) {
    // A WAV the reader plays never touches the cache, so a session of plain
    // WAVs creates no cache folder at all.
    if (!onAudioThread && sniff(source) == SourceFormat::Riff) {
        try {
            WavReader probe(source);
            return source;
        } catch (const std::exception&) {
            // refused: the cache decodes it
        }
    }
    return defaultDecodeCache().playable(source);
}

}  // namespace adi::audio
