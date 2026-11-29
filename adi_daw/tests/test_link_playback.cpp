// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/link_playback.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/warp_clip_player.hpp"
#include "adi/engine/link_first_slice.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/streaming_warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/digest.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"
#include "juce/device_core.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <numbers>
#include <optional>
#include <semaphore>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#ifdef ADI_TEST_LINK_WRAP_LOCKS
#include <pthread.h>
#endif

namespace adi::engine {
struct TimedSceneOverlayTestAccess {
    static const GraphTransportState* adoptedTiming(const Session& session) noexcept {
        return session.graph_.adoptedTransportState();
    }
    static std::shared_ptr<const LaunchAudioProject> adoptedBank(const Session& session) {
        const auto* timing = dynamic_cast<const Session::TimingView*>(session.graph_.adoptedTransportState());
        return timing && timing->launchAudio ? timing->launchAudio->mediaAt(session.transport_.position()) : nullptr;
    }
    static std::shared_ptr<const ClipProject> adoptedLaunchSource(const Session& session) {
        const auto* timing = dynamic_cast<const Session::TimingView*>(session.graph_.adoptedTransportState());
        return timing ? timing->launchSource : nullptr;
    }
    static const LaunchAudioClip* adoptedClip(const Session& session,std::int64_t clip) noexcept {
        const auto* timing = dynamic_cast<const Session::TimingView*>(session.graph_.adoptedTransportState());
        if (!timing || !timing->launchAudio) return nullptr;
        const auto& bank = timing->launchAudio->mediaAt(session.transport_.position());
        return bank ? bank->clip(clip) : nullptr;
    }
};

struct LinkPlaybackTestAccess {
    static void setRetryProbe(LinkPlayback& link, const ClipPlayback::RequestSnapshotProbeForTest* probe) {
        link.retryProbeForTest_ = probe;
    }
    static const LinkFirstSlice* submitted(const LinkPlayback& link) {
        return link.submitted_.get();
    }
    static ClipPlayback* privateSource(const LinkPlayback& link) {
        return link.retrySource_.clips.get();
    }
};
}

namespace { std::atomic<unsigned> allocations{0}, frees{0}, locks{0}; }
#ifdef ADI_TEST_LINK_WRAP_LOCKS
extern "C" int __real_pthread_mutex_lock(pthread_mutex_t*);
extern "C" int __real_pthread_mutex_trylock(pthread_mutex_t*);
extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t* mutex) {
    if (adi::audio::onAudioThread) ++locks;
    return __real_pthread_mutex_lock(mutex);
}
extern "C" int __wrap_pthread_mutex_trylock(pthread_mutex_t* mutex) {
    if (adi::audio::onAudioThread) ++locks;
    return __real_pthread_mutex_trylock(mutex);
}
#endif
void* operator new(std::size_t n) {
    if (adi::audio::onAudioThread) ++allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept {
    if (p && adi::audio::onAudioThread) ++frees;
    std::free(p);
}
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { operator delete(p); }
// Nothrow allocations use the same counted malloc/free pair under sanitizers.
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try { return ::operator new(n); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    try { return ::operator new[](n); } catch (...) { return nullptr; }
}
void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete[](p); }

namespace {
using namespace adi;
using namespace adi::engine;
constexpr auto ppq = textproj::kPPQ;
constexpr double rate = 48000;
constexpr std::int32_t blockSize = 64;
constexpr std::int32_t stopGraphDelay = 37;
int checks = 0, failures = 0;
void check(bool good, const char* message) {
    ++checks;
    if (!good) { ++failures; std::printf("FAIL: %s\n", message); }
}

struct Audit {
    unsigned allocationsBefore = allocations.load(), freesBefore = frees.load();
    unsigned ioBefore = audio::callbackFileIo.load(), locksBefore = locks.load();
    bool clean() const {
        return allocationsBefore == allocations.load() && freesBefore == frees.load() &&
               ioBefore == audio::callbackFileIo.load() && locksBefore == locks.load();
    }
};

// The right channel is a real MIDI instrument; the left is a real streamed,
// warped audio clip. Checking both catches a clock update that moves only one.
struct Instrument final : device::DeviceInstance {
    device::DeviceIdentity identity_;
    std::array<Event, 256> events{};
    std::size_t count = 0;
    std::uint64_t active = 0;
    TransportInfo last{};
    DeviceTransport exact{};
    bool positionDevice = false;
    unsigned stateLoads = 0, prepares = 0;
    std::int32_t delayFrames = 0;
    std::int64_t pulseSample = -1;
    unsigned pulseCount = 0;
    std::uint64_t reportedLatencyEpoch = 0;
    std::array<double, 256> delay{};
    std::size_t delayAt = 0;
    const device::DeviceIdentity& identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    bool wantsDeviceTransport() const noexcept override { return positionDevice; }
    bool processesDouble() const noexcept override { return true; }
    EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
    std::int64_t tailSamples() const noexcept override { return kInfiniteTail; }
    std::int32_t latencySamples() const noexcept override { return delayFrames; }
    std::uint64_t latencyEpoch() const noexcept override { return reportedLatencyEpoch; }
    void reportLatency(std::int32_t frames) {
        delayFrames = frames;
        ++reportedLatencyEpoch;
    }
    void prepare(double,std::int32_t) override { ++prepares; }
    bool loadState(const std::string&, const std::vector<std::uint8_t>&) override {
        ++stateLoads; return true;
    }
    void process(const NodeIo& io) noexcept override {
        if (io.transport) last = *io.transport;
        if (io.deviceTransport) exact = *io.deviceTransport;
        for (const auto& event : io.events)
            if ((event.type == EventType::NoteOn || event.type == EventType::NoteOff) && count < events.size())
                events[count++] = event;
        const auto* next = io.events.begin();
        for (std::int32_t frame = 0; frame < io.frames; ++frame) {
            const auto at = io.blockOffset + frame;
            while (next != io.events.end() && next->frame <= at) {
                const auto event = *next++;
                if (event.type == EventType::NoteOn) active = event.noteId;
                if (event.type == EventType::NoteOff && event.noteId == active) active = 0;
            }
            const bool pulse = active && pulseSample >= 0 && io.transport &&
                               io.transport->timelineSample+at == pulseSample;
            pulseCount += pulse;
            const double input = !active ? 0 : pulse ? -.5 : .125;
            delay[delayAt] = input;
            const auto read = (delayAt + delay.size() - static_cast<std::size_t>(delayFrames)) % delay.size();
            const double delayed = delay[read];
            delayAt = (delayAt + 1) % delay.size();
            for (std::int32_t channel = 0; channel < io.channels; ++channel) {
                const double value = channel == 1 ? delayed : 0;
                if (io.wide()) io.out64[channel][at] = value;
                else io.out[channel][at] = static_cast<float>(value);
            }
        }
    }
    std::size_t ons() const {
        return static_cast<std::size_t>(std::count_if(events.begin(), events.begin() + static_cast<std::ptrdiff_t>(count),
            [](const Event& event) { return event.type == EventType::NoteOn; }));
    }
    std::size_t offs() const {
        return static_cast<std::size_t>(std::count_if(events.begin(), events.begin() + static_cast<std::ptrdiff_t>(count),
            [](const Event& event) { return event.type == EventType::NoteOff; }));
    }
};

struct LaunchClockGapGate {
    std::atomic<bool> entered{false}, release{false}, expired{false};
    void park() noexcept {
        if (entered.exchange(true,std::memory_order_acq_rel)) return;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!release.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now()>=until) {
                expired.store(true,std::memory_order_release);
                return;
            }
            std::this_thread::yield();
        }
    }
};

// Tap the real track-chain input before the mix, leaving the saved routing
// and the driver's compensation unchanged.
struct HeldLinkTrackProbe final : device::DeviceInstance {
    device::DeviceIdentity identity_;
    std::array<std::array<double,blockSize>,2> pcm{};
    LaunchClockGapGate* launchClockGap = nullptr;
    const device::DeviceIdentity& identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    bool processesDouble() const noexcept override { return true; }
    void prepare(double,std::int32_t) override {}
    bool loadState(const std::string&,const std::vector<std::uint8_t>&) override { return true; }
    void process(const NodeIo& io) noexcept override {
        if (launchClockGap) launchClockGap->park();
        for (std::int32_t channel=0; channel<io.channels; ++channel) {
            for (std::int32_t frame=io.blockOffset; frame<io.blockOffset+io.frames; ++frame) {
                const double value=io.wide() ? (io.in64 ? io.in64[channel][frame] : 0.) :
                                              (io.in ? static_cast<double>(io.in[channel][frame]) : 0.);
                if (io.wide()) io.out64[channel][frame]=value;
                else io.out[channel][frame]=static_cast<float>(value);
                if (channel<2 && frame<blockSize)
                    pcm[static_cast<std::size_t>(channel)][static_cast<std::size_t>(frame)]=value;
            }
        }
    }
};

constexpr std::size_t heldRawFrames=28800;
constexpr float heldLinkRawSample(std::size_t frame,std::size_t channel) {
    // Exactly representable, different channel sequences. A restart or an
    // age shifted by even one frame cannot match a physical block.
    return channel==0 ? -.515625f-static_cast<float>((frame*29)%251)/2048.f :
                        .546875f+static_cast<float>((frame*43)%257)/2048.f;
}

constexpr float heldLinkPeerSample(std::size_t frame,std::size_t channel) {
    return channel==0 ? .1328125f+static_cast<float>((frame*47+3)%137)/4096.f :
                       -.1171875f-static_cast<float>((frame*31+9)%197)/4096.f;
}

struct Content {
    std::int64_t clipStart = 0;
    bool ramp = false;
    std::optional<std::pair<std::int64_t, std::int64_t>> loop;
    bool warpLandmarks = false;
    std::string_view warpMode = "re-pitch";
    bool fractional = false;
    std::optional<int> interiorCurve = {};
    bool transportStopSlot = false;
    bool stopFadedPair = false;
    std::optional<LaunchQuantization> stopTriggerGrid{};
    bool signedRetrySource = false;
    bool mixedRawSlot = false;
    bool mixedRawPair = false;
    bool mixedRawPaged = false;
    bool mixedRawDecoded = false;
    bool mixedHeldRePitch = false;
    std::size_t mixedHeldRawFrames = 0, mixedHeldPeerFrames = 0;
    std::int64_t mixedHeldRawStart = 0;
};

void addLandmark(std::vector<float>& pcm, std::size_t channel, std::size_t position) {
    constexpr int radius = 24;
    for (int i = -radius; i <= radius; ++i) {
        const auto frame = static_cast<std::size_t>(static_cast<std::int64_t>(position) + i);
        pcm[frame * 2 + channel] = static_cast<float>(0.45 + 0.45 * std::cos(std::numbers::pi * i / radius));
    }
}

void writeConvertedRaw(const std::filesystem::path& path, bool reversed) {
    // 48 kHz stereo unsigned 8-bit PCM takes ClipPlayback's decode path.
    constexpr std::array<unsigned char,44> header{
        'R','I','F','F',0xa4,0x25,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,
        1,0,2,0,0x80,0xbb,0,0,0,0x77,1,0,2,0,8,0,'d','a','t','a',0x80,0x25,0,0};
    const unsigned char left = reversed ? 224 : 32;
    const unsigned char right = reversed ? 32 : 224;
    std::array<unsigned char,9600> pcm{};
    for (std::size_t frame=0; frame<4800; ++frame) {
        pcm[frame*2]=left;
        pcm[frame*2+1]=right;
    }
    std::ofstream out(path,std::ios::binary|std::ios::trunc);
    out.exceptions(std::ios::failbit|std::ios::badbit);
    out.write(reinterpret_cast<const char*>(header.data()),static_cast<std::streamsize>(header.size()));
    out.write(reinterpret_cast<const char*>(pcm.data()),static_cast<std::streamsize>(pcm.size()));
    out.close();
}

std::vector<float> signedRetrySamples(bool changed = false) {
    std::vector<float> pcm(96000);
    const auto difference = changed ? .23 : 0.;
    for (std::size_t i = 0; i < 48000; ++i) {
        const auto frame = static_cast<double>(i);
        pcm[i * 2] = static_cast<float>(.36 + difference + .04 * std::sin(frame * .031));
        pcm[i * 2 + 1] = static_cast<float>(-.39 - difference + .04 * std::cos(frame * .019));
    }
    return pcm;
}

struct Project {
    test::TempDirectory directory{"link_playback", "project"};
    std::unique_ptr<Store> store;
    Session session;
    Instrument* instrument = nullptr;
    HeldLinkTrackProbe* rawProbe = nullptr;
    HeldLinkTrackProbe* warpProbe = nullptr;
    HeldLinkTrackProbe* rawPeerProbe = nullptr;
    unsigned instances = 0, sqlOnCallback = 0;
    std::string originalDigest;
    int originalChanges = 0;
    explicit Project(Precision precision, std::optional<double> external = 120, Content content = {}) {
        StoreError error{};
        store = Store::createEmpty(directory.path() / "song.adi", error);
        if (!store) throw std::runtime_error("create Link playback project");
        std::vector<float> samples(96000, 0);
        if (content.warpLandmarks) {
            addLandmark(samples, 0, 6000);
            addLandmark(samples, 0, 18000);
        } else if (content.signedRetrySource || content.transportStopSlot) {
            samples = signedRetrySamples();
        } else {
            for (std::size_t i = 0; i < 48000; ++i)
                samples[i * 2] = content.ramp ? .125f + static_cast<float>(i) / 192000.f : .25f;
        }
        {
            audio::WavWriter writer(directory.path() / "source.wav", 48000, 2, audio::WavFormat::Float32);
            writer.write(samples.data(), 48000); writer.close();
        }
        if (content.stopFadedPair) {
            auto peer=signedRetrySamples();
            for (auto& sample : peer) sample *= -.5f;
            audio::WavWriter writer(directory.path()/"peer.wav",48000,2,audio::WavFormat::Float32);
            writer.write(peer.data(),48000);
            writer.close();
        }
        auto& db = store->db();
        db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                "(1,'audio','Warp',0),(2,'midi','Notes',1),(9,'master','Main',2);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                "(1,'vst3','test.link-playback','Native instrument','instrument');"
                "INSERT INTO device_chains(id,track_id) VALUES(1,2);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Native instrument');"
                "DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES"
                "(1,'fixture','source.wav','wav',48000,2,48000);"
                "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES"
                "(7,1,'audio',0,0,11531520),(8,2,'midi',0,0,11531520);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode) VALUES"
                "(7,1,48000,1,'re-pitch');"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(7,0,1000000000)");
        if (content.fractional)
            db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) "
                    "VALUES(0,127,2,1),(23063040,167,0,0);"
                    "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(5765760,3,8)");
        if (content.interiorCurve) {
            db.exec("UPDATE audio_clips SET warp_enabled=0 WHERE clip_id=7");
            SQLite::Statement event(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(?,?,?,?)");
            const auto add = [&](std::int64_t tick, double bpm, int curve, double tension) {
                event.bind(1,tick);event.bind(2,bpm);event.bind(3,curve);event.bind(4,tension);
                event.exec();event.reset();
            };
            add(ppq/8,.005,*content.interiorCurve,1);
            add(ppq/8+1,.025,0,0);
            add(ppq/8+2,120,0,0);
        }
        if (content.warpLandmarks) {
            std::vector<float> dry(96000, 0);
            for (const auto at : {10000u, 22000u, 34000u}) addLandmark(dry, 1, at);
            audio::WavWriter writer(directory.path() / "dry.wav", 48000, 2, audio::WavFormat::Float32);
            writer.write(dry.data(), 48000); writer.close();
            db.exec("UPDATE clips SET muted=1 WHERE id=8;"
                    "UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,"
                    "length_ticks=23063040 WHERE id=7;"
                    "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(3,'audio','Dry',2);"
                    "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES"
                    "(2,'link-warp-dry','dry.wav','wav',48000,2,48000);"
                    "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(10,3,'audio',0,23063040);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(10,2,48000)");
        }
        if (content.warpLandmarks || content.signedRetrySource) {
            SQLite::Statement warpMode(db, "UPDATE audio_clips SET warp_mode=? WHERE clip_id=7");
            warpMode.bind(1, std::string(content.warpMode));
            warpMode.exec();
        }
        if (content.clipStart != 0) {
            SQLite::Statement position(db, "UPDATE clips SET pos_ticks=?");
            position.bind(1, content.clipStart); position.exec();
        }
        if (content.loop) {
            SQLite::Statement loop(db, "INSERT INTO session_state(key,value) VALUES('transport.loop',?)");
            loop.bind(1, Payload{{"on", true}, {"start", content.loop->first}, {"end", content.loop->second}}.dump());
            loop.exec();
        }
        {
            const auto hash = media::blake3File(directory.path() / "source.wav");
            if (!hash) throw std::runtime_error("hash Link playback fixture");
            SQLite::Statement setHash(db, "UPDATE media_files SET hash_blake3=? WHERE id=1");
            setHash.bind(1, hash.hex); setHash.exec();
            const auto warp = audio::writeWarpMap(std::array{WarpMarker{0, 0}, WarpMarker{48000, 2 * ppq}}, 48000);
            SQLite::Statement setWarp(db, "UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");
            setWarp.bind(1, warp.bytes.data(), static_cast<int>(warp.bytes.size())); setWarp.exec();
        }
        NoteRecord note{};
        note.start_ticks = content.fractional ? ppq : 0; note.dur_ticks = content.fractional ? ppq/1000 : ppq; note.note_id = 42;
        note.key = 60; note.channel = 1; note.vel_on = 100; note.vel_off = 40; note.probability = 10000;
        if (!store->putEventStream(8, "notes", writeStream<NoteRecord>(FourCC::Notes, std::array{note})))
            throw std::runtime_error("write Link playback notes");
        if (content.transportStopSlot) {
            test::applySessionSchema(db);
            db.exec("INSERT INTO scenes(id,ord,name,tempo_bpm,tempo_enabled) VALUES"
                    "(10,0,'Native stop test',120,0),(20,1,'Dormant tempo',140,1);"
                    "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(17,1,'audio',0,11531520);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                    "SELECT 17,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers FROM audio_clips WHERE clip_id=7;"
                    "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,10,17);"
                    "INSERT INTO clip_launch(clip_id,ram_mode,launch_quant) VALUES(17,0,1)");
            {
                SQLite::Statement saved(db,"INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.launchQuantization',?)");
                saved.bind(1,std::to_string(static_cast<int>(LaunchQuantization::Quarter)));
                saved.exec();
            }
            if (content.stopFadedPair) {
                db.exec("UPDATE clips SET muted=1 WHERE id=8;"
                        "UPDATE clip_launch SET clip_fade=1 WHERE clip_id=17;"
                        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(3,'audio','Independent native peer',3);"
                        "INSERT INTO scenes(id,ord,name) VALUES(12,3,'Saved stop cells');"
                        "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                        "VALUES(3,'peer','peer.wav','wav',48000,2,48000);"
                        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(19,3,'audio',0,11531520);"
                        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                        "SELECT 19,3,src_len_frames,warp_enabled,warp_mode,warp_markers FROM audio_clips WHERE clip_id=17;"
                        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(3,10,19);"
                        "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(1,12,NULL,1),(3,12,NULL,1);"
                        "INSERT INTO clip_launch(clip_id,ram_mode,launch_quant,clip_fade) VALUES(19,0,1,1)");
                const auto peerHash=media::blake3File(directory.path()/"peer.wav");
                if (!peerHash) throw std::runtime_error("hash the independent native peer");
                SQLite::Statement savedPeer(db,"UPDATE media_files SET hash_blake3=? WHERE id=3");
                savedPeer.bind(1,peerHash.hex);
                savedPeer.exec();
            }
            if (content.stopTriggerGrid) {
                db.exec("UPDATE clips SET muted=1 WHERE id=8;"
                        "INSERT INTO scenes(id,ord,name) VALUES(11,2,'Replacement Trigger');"
                        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,gain_db) "
                        "VALUES(18,1,'audio',0,11531520,-6.020599913279624);"
                        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                        "SELECT 18,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers FROM audio_clips WHERE clip_id=17;"
                        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,11,18)");
                SQLite::Statement replacement(db,"INSERT INTO clip_launch(clip_id,ram_mode,launch_quant) VALUES(18,0,?)");
                replacement.bind(1,*content.stopTriggerGrid==LaunchQuantization::None ? 1 : 0);
                replacement.exec();
            }
            store.reset();
            store=Store::open(directory.path()/"song.adi",error);
            if (!store) throw std::runtime_error("reopen the saved native stop fixture");
        }
        if (content.mixedRawSlot) {
            test::applySessionSchema(db);
            const auto rawFrames=content.mixedHeldRawFrames ? content.mixedHeldRawFrames : std::size_t{4800};
            std::vector<float> raw(rawFrames*2);
            for (std::size_t frame=0; frame<rawFrames; ++frame) {
                raw[frame*2]=content.mixedHeldRawFrames ? heldLinkRawSample(frame,0) : -.75f;
                raw[frame*2+1]=content.mixedHeldRawFrames ? heldLinkRawSample(frame,1) : (content.mixedRawPair ? 0.f : .75f);
            }
            const auto rawPath=directory.path()/"slot.wav";
            if (content.mixedRawDecoded) {
                writeConvertedRaw(rawPath,false);
            } else {
                audio::WavWriter writer(rawPath,48000,2,audio::WavFormat::Float32);
                writer.write(raw.data(),static_cast<std::uint32_t>(rawFrames));
                writer.close();
            }
            const auto rawHash=media::blake3File(rawPath);
            if (!rawHash) throw std::runtime_error("hash the saved mixed raw slot");
            db.exec("INSERT INTO scenes(id,ord,name) VALUES(10,0,'Dormant raw Trigger');"
                    "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                    "VALUES(17,'raw','slot.wav','wav',48000,2,4800);"
                    "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(17,1,'audio',1,0,100000000);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(17,17,4800);"
                    "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(17,0,100000000);"
                    "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,10,17);"
                    "INSERT INTO clip_launch(clip_id,ram_mode,launch_quant) VALUES(17,1,8)");
            {
                SQLite::Statement hash(db,"UPDATE media_files SET hash_blake3=? WHERE id=17");
                hash.bind(1,rawHash.hex);
                hash.exec();
            }
            if (content.mixedRawPaged) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=17");
            if (content.mixedHeldRawFrames) {
                db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(3,'audio','Independent raw Trigger',3);"
                        "DELETE FROM clip_slots WHERE clip_id=17;"
                        "UPDATE clips SET track_id=3 WHERE id=17;"
                        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(3,10,17);"
                        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                        "(2,'vst3','test.link-track-probe','Track PCM probe','effect');"
                        "INSERT INTO device_chains(id,track_id) VALUES(2,3),(3,1);"
                        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
                        "(2,2,0,2,'Raw PCM probe'),(3,3,0,2,'Warp PCM probe');");
                const auto count=static_cast<std::int64_t>(rawFrames);
                const auto lengthNs=count*1'000'000'000/48'000;
                SQLite::Statement placement(db,"UPDATE clips SET length_ns=? WHERE id=17");
                placement.bind(1,lengthNs);
                placement.exec();
                SQLite::Statement backing(db,"UPDATE media_files SET frames=? WHERE id=17");
                backing.bind(1,count);
                backing.exec();
                SQLite::Statement source(db,"UPDATE audio_clips SET src_len_frames=? WHERE clip_id=17");
                source.bind(1,count);
                source.exec();
                SQLite::Statement end(db,"UPDATE clip_playback_details SET source_end_ns=?,content_offset_ns=? WHERE clip_id=17");
                end.bind(1,lengthNs);
                end.bind(2,content.mixedHeldRawStart*1'000'000'000/48'000);
                end.exec();
                // Relocating the saved cell cascades its old settings.
                SQLite::Statement slot(db,"INSERT OR REPLACE INTO clip_launch(clip_id,ram_mode,launch_quant) VALUES(17,?,1)");
                slot.bind(1,content.mixedRawPaged ? 0 : 1);
                slot.exec();
                SQLite::Statement grid(db,"INSERT OR REPLACE INTO session_state(key,value) "
                                          "VALUES('transport.launchQuantization',?)");
                grid.bind(1,std::to_string(static_cast<int>(LaunchQuantization::Quarter)));
                grid.exec();
            }
            if (content.mixedHeldPeerFrames) {
                const auto peerFrames=content.mixedHeldPeerFrames;
                const auto peerPath=directory.path()/"slot-peer.wav";
                std::vector<float> pcm(peerFrames*2);
                for (std::size_t frame=0; frame<peerFrames; ++frame)
                    for (std::size_t channel=0; channel<2; ++channel)
                        pcm[frame*2+channel]=heldLinkPeerSample(frame,channel);
                audio::WavWriter writer(peerPath,48000,2,audio::WavFormat::Float32);
                writer.write(pcm.data(),static_cast<std::uint32_t>(peerFrames));
                writer.close();
                const auto hash=media::blake3File(peerPath);
                if (!hash) throw std::runtime_error("hash the second saved resident Trigger");
                db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(4,'audio','Second held Trigger',4);"
                        "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                        "VALUES(18,'peer','slot-peer.wav','wav',48000,2,1);"
                        "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(18,4,'audio',1,0,1);"
                        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(18,18,1);"
                        "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(18,0,1);"
                        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(4,10,18);"
                        "INSERT INTO clip_launch(clip_id,ram_mode,launch_quant) VALUES(18,1,1);"
                        "INSERT INTO device_chains(id,track_id) VALUES(4,4);"
                        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(4,4,0,2,'Second raw PCM probe');");
                const auto frames=static_cast<std::int64_t>(peerFrames);
                const auto ns=frames*1'000'000'000/48'000;
                SQLite::Statement media(db,"UPDATE media_files SET hash_blake3=?,frames=? WHERE id=18");
                media.bind(1,hash.hex);
                media.bind(2,frames);
                media.exec();
                const auto update=[&](const char* sql,std::int64_t value) {
                    SQLite::Statement statement(db,sql);
                    statement.bind(1,value);
                    statement.exec();
                };
                update("UPDATE clips SET length_ns=? WHERE id=18",ns);
                update("UPDATE audio_clips SET src_len_frames=? WHERE clip_id=18",frames);
                update("UPDATE clip_playback_details SET source_end_ns=? WHERE clip_id=18",ns);
            }
            if (content.mixedHeldRePitch) {
                // Exact unity in the authored 120 BPM clock with a native reader.
                const auto endTick=static_cast<std::int64_t>(rawFrames)*ppq/24000;
                const auto map=audio::writeWarpMap(std::array{WarpMarker{0,0},WarpMarker{static_cast<std::int64_t>(rawFrames),endTick}},rawFrames);
                if (!map) throw std::runtime_error("encode the saved two-marker native Re-Pitch slot");
                db.exec("DELETE FROM clip_playback_details WHERE clip_id=17");
                SQLite::Statement slot(db,"UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=0,"
                                          "length_ticks=? WHERE id=17");
                slot.bind(1,endTick);
                slot.exec();
                SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=? "
                                          "WHERE clip_id=17");
                warp.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));
                warp.exec();
            }
            if (content.mixedRawPair) {
                const auto secondPath = directory.path()/"slot-right.wav";
                for (std::size_t frame=0; frame<4800; ++frame) {
                    raw[frame*2]=0.f;
                    raw[frame*2+1]=.75f;
                }
                {
                    audio::WavWriter writer(secondPath,48000,2,audio::WavFormat::Float32);
                    writer.write(raw.data(),4800);
                    writer.close();
                }
                const auto secondHash = media::blake3File(secondPath);
                if (!secondHash) throw std::runtime_error("hash saved right-channel Trigger");
                db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(3,'audio','Right Trigger',3);"
                        "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                        "VALUES(18,'raw-right','slot-right.wav','wav',48000,2,4800);"
                        "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(18,3,'audio',1,0,100000000);"
                        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(18,18,4800);"
                        "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(18,0,100000000);"
                        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(3,10,18);"
                        "INSERT INTO clip_launch(clip_id,ram_mode,launch_quant) VALUES(18,1,8)");
                SQLite::Statement hash(db,"UPDATE media_files SET hash_blake3=? WHERE id=18");
                hash.bind(1,secondHash.hex);
                hash.exec();
                SQLite::Statement grid(db,"INSERT OR REPLACE INTO session_state(key,value) "
                                          "VALUES('transport.launchQuantization',?)");
                grid.bind(1,std::to_string(static_cast<int>(LaunchQuantization::Quarter)));
                grid.exec();
            }
            store.reset();
            store=Store::open(directory.path()/"song.adi",error);
            if (!store) throw std::runtime_error("reopen saved mixed Link fixture");
        }
        auto& activeDb=store->db();
        session.graph().setFadeFrames(0);
        session.graph().setLatencyHeadroom(0);
        SessionSpec spec{2, rate, blockSize}; spec.precision = precision; spec.externalTempoBpm = external;
        if (!session.load(*store, [this, position=content.fractional || content.interiorCurve.has_value(),
                                   delayFrames=content.transportStopSlot ? stopGraphDelay : 0](const DeviceRequest& request, std::string&) -> std::unique_ptr<device::DeviceInstance> {
            if (request.device && (request.device->id==2 || request.device->id==3 || request.device->id==4)) {
                auto probe=std::make_unique<HeldLinkTrackProbe>();
                if (request.device->id==2) rawProbe=probe.get();
                else if (request.device->id==3) warpProbe=probe.get();
                else rawPeerProbe=probe.get();
                return probe;
            }
            auto value = std::make_unique<Instrument>();
            value->positionDevice=position;
            value->delayFrames=delayFrames;
            instrument = value.get(); ++instances; return value;
        }, spec)) throw std::runtime_error(session.error());
        if (!session.problems().empty()) throw std::runtime_error(session.problems().front());
        prime();
        originalDigest = digestProject(*store).text;
        originalChanges = sqlite3_total_changes(activeDb.getHandle());
        sqlite3_trace_v2(activeDb.getHandle(), SQLITE_TRACE_STMT,
            [](unsigned, void* opaque, void*, void*) {
                if (audio::onAudioThread) ++*static_cast<unsigned*>(opaque);
                return 0;
            }, &sqlOnCallback);
    }
    ~Project() { sqlite3_trace_v2(store->db().getHandle(), 0, nullptr, nullptr); }
    void prime() {
        // The live transport must stay stopped until Link's selected sample.
        // A stopped prime() requests no pages, so prepare its audible launch
        // position through an immutable playing snapshot on this owner thread.
        auto target = session.transport();
        target.play();
        if (!session.clips()->primeAt(target, std::chrono::seconds(10)))
            throw std::runtime_error("prime Link playback PCM");
    }
    bool unchanged() const {
        return originalDigest == digestProject(*store).text &&
               originalChanges == sqlite3_total_changes(store->db().getHandle()) &&
               store->db().execAndGet("SELECT count(*) FROM ops").getInt() == 0;
    }
};

struct Buffer {
    std::array<float, blockSize * 2> narrow{};
    std::array<double, blockSize * 2> wide{};
    float* output[2]{narrow.data(), narrow.data() + blockSize};
    double* output64[2]{wide.data(), wide.data() + blockSize};
    AudioIo io;
    explicit Buffer(Precision precision) {
        io.frames = blockSize; io.numOut = 2;
        if (precision == Precision::Float64) io.out64 = output64; else io.out = output;
    }
    double sample(int channel, int frame) const {
        const auto index = static_cast<std::size_t>(channel * blockSize + frame);
        return io.out64 ? wide[index] : narrow[index];
    }
    bool silent(int first, int end) const {
        for (int c = 0; c < 2; ++c) for (int i = first; i < end; ++i)
            if (sample(c, i) != 0) return false;
        return true;
    }
    bool sounds(int first, int end) const {
        for (int c = 0; c < 2; ++c) for (int i = first; i < end; ++i)
            if (std::abs(sample(c, i)) < .01) return false;
        return true;
    }
};

std::int64_t microsForFrames(std::int64_t frames) {
    return static_cast<std::int64_t>(std::llround(static_cast<double>(frames) * 1000000 / rate));
}
LinkFrame captured(std::int64_t audible, bool playing = true, double tempo = 120) {
    LinkFrame frame;
    frame.valid = true; frame.enabled = true; frame.startStopSync = true;
    frame.requestedPlaying = playing; frame.tempo = tempo;
    frame.audibleMicros = audible; frame.transportChangeMicros = audible;
    frame.hasLaunchTime = true; frame.launchMicros = audible;
    return frame;
}
std::unique_ptr<LinkSession> participant(double tempo = 120) {
    std::string error;
    auto result = LinkSession::create(tempo, error);
    if (!result) throw std::runtime_error(error);
    return result;
}
LinkPlayback::Result render(LinkPlayback& playback, Buffer& buffer, const LinkFrame& frame,
                            const LinkCommand& command = {}) {
    audio::CallbackScope callback;
    return playback.processCaptured(buffer.io, frame, 4, command);
}
struct BoundaryStopCapture {
    std::array<std::array<double,blockSize>,2> resumed{};
    std::int64_t heldClip = -1, heldSample = -1, queuedClip = -1, dueTick = -1, resumeClip = -1, resumeStart = -1;
    std::uint64_t heldRun = 0, resumeRun = 0;
    LaunchQueuedAction heldAction = LaunchQueuedAction::None;
};

enum class BoundaryStopTiming { FutureQuarter, DueQuarter, AlreadyHeld, TriggerAtCut, ImmediateTrigger, LaterTrigger };

BoundaryStopCapture boundaryStop(Precision width, bool split, std::optional<LaunchRequestKind> slotGesture, bool local,
                                 BoundaryStopTiming timing = BoundaryStopTiming::FutureQuarter) {
    constexpr std::int64_t hardwareDelay = 23;
    const bool trigger = slotGesture==LaunchRequestKind::SlotPress;
    const bool quarterTrigger = timing==BoundaryStopTiming::TriggerAtCut;
    const bool laterTrigger = timing==BoundaryStopTiming::LaterTrigger;
    const std::int64_t stopAt = timing==BoundaryStopTiming::DueQuarter || quarterTrigger ? 24000 : 23983;
    const auto startAt = stopAt-2*blockSize;
    constexpr std::int64_t anchor = 12000000;
    const auto startTick = (startAt * ppq + 12000) / 24000;
    Content content;
    content.transportStopSlot=true;
    if (trigger) content.stopTriggerGrid=quarterTrigger ? LaunchQuantization::Quarter : LaunchQuantization::None;
    Project fixture(width,120,content);
    auto link = participant();
    LinkPlayback playback(fixture.session,*link);
    Buffer buffer(width);
    check(playback.setLaunchTick(startTick),"choose an exact musical start just before the authored Quarter");
    const auto incarnation = fixture.session.launchIncarnation();
    const auto* graph = fixture.session.graph().currentGraph();
    check(incarnation && graph && graph->latencySamples()==stopGraphDelay,
          "reopened Session publishes a stored native slot on the actual compensated graph");
    check(fixture.session.postLaunchGesture(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,17,incarnation}}),
          "queue the actual saved slot");
    std::int64_t stream = 0;
    const auto frameAt = [&](std::int64_t position, bool playing) {
        auto frame = captured(anchor+microsForFrames(stream+hardwareDelay+stopGraphDelay),playing);
        frame.beat = static_cast<double>(position)/24000.0;
        return frame;
    };
    const auto renderLink = [&](std::int32_t count, const LinkFrame& frame, const LinkCommand& command = {}) {
        buffer.io.frames = count;
        buffer.io.streamTimeSamples = stream;
        const auto result = render(playback,buffer,frame,command);
        stream += count;
        return result;
    };
    const auto launch = renderLink(blockSize,frameAt(startAt,true));
    check(launch.valid && launch.started && fixture.session.transport().position()==startAt+blockSize,
          "the actual peer launch opens the saved native run and advances an exact callback");
    const auto* native = TimedSceneOverlayTestAccess::adoptedClip(fixture.session,17);
    check(native && native->warpPageReader(),"the active Session bank opens the saved Re-Pitch pager");
    if (trigger) {
        const auto* replacement = TimedSceneOverlayTestAccess::adoptedClip(fixture.session,18);
        check(native && replacement && replacement->warpPageReader() && replacement->warpPageReader()!=native->warpPageReader(),
              "the saved replacement has its own native reader");
    }
    auto frame = frameAt(startAt+blockSize,true);
    const auto rolling = renderLink(split ? blockSize-1 : blockSize,frame);
    std::array<LaunchTrackStatus,4> rows{};
    LaunchStatusHeader header{};
    check(rolling.valid && !rolling.waiting && fixture.session.readLaunchStatus(rows,header) &&
          rows[0].track==1 && rows[0].clip==17 && rows[0].run!=0,
          "the ordinary saved native slot really plays before either Stop");
    const auto activeRun = rows[0].run;
    BoundaryStopCapture capture;
    const auto last = split ? blockSize-2 : blockSize-1;
    check(buffer.sample(0,last)>.20 && buffer.sample(1,last)<-.20,
          "the real compensated rolling native slot contributes signed stereo");
    const auto enqueueGesture = [&] {
        const std::optional<std::int64_t> track = slotGesture==LaunchRequestKind::StopAll
            ? std::nullopt : std::optional<std::int64_t>{1};
        const std::optional<std::int64_t> scene = trigger ? std::optional<std::int64_t>{11} : std::nullopt;
        const std::optional<std::int64_t> clip = trigger ? std::optional<std::int64_t>{18} : std::nullopt;
        check(fixture.session.postLaunchGesture(std::array{LaunchRequest{*slotGesture,track,scene,clip,incarnation}}),
              "enqueue the persisted clip gesture");
    };
    if (slotGesture && timing!=BoundaryStopTiming::AlreadyHeld && !laterTrigger) enqueueGesture();
    frame=frameAt(stopAt-(split ? 1 : 0),false);
    frame.transportChangeMicros=anchor+microsForFrames(stopAt-startAt+hardwareDelay+stopGraphDelay);
    LinkCommand command;
    if (local) command.transport=LinkTransport::Stop;
    Audit audit;
    const auto stopped=renderLink(split ? blockSize : blockSize-1,frame,command);
    capture.heldSample = fixture.session.transport().position();
    check(stopped.valid && stopped.stopped && stopped.stopOffset==(split ? 1 : 0) &&
          !fixture.session.transport().playing() && capture.heldSample==stopAt,
          "actual global Stop holds the identical logical playhead in both physical partitions");
    check(fixture.session.readLaunchStatus(rows,header),"read launch status after the actual transport stops");
    if (timing==BoundaryStopTiming::AlreadyHeld) {
        check(rows[0].clip==17 && rows[0].run==activeRun,
              "the previous real global Stop leaves the native slot held");
        enqueueGesture();
        buffer.io.frames=1;
        buffer.io.streamTimeSamples=stream++;
        { audio::CallbackScope callback; fixture.session.process(buffer.io); }
        check(!fixture.session.transport().playing() && fixture.session.transport().position()==stopAt &&
              fixture.session.readLaunchStatus(rows,header),"a later slot Stop can settle while already held");
    }
    capture.heldClip=rows[0].clip;
    capture.heldRun=rows[0].run;
    capture.heldAction=rows[0].queued.action;
    capture.queuedClip=rows[0].queued.clip;
    capture.dueTick=capture.heldAction!=LaunchQueuedAction::None ? rows[0].queued.tick : -1;
    if (!slotGesture)
        check(capture.heldClip==17 && capture.heldRun==activeRun && capture.heldAction==LaunchQueuedAction::None,
              "the global transport Stop alone holds the same native slot run");
    if (trigger) {
        buffer.io.frames=8;
        buffer.io.streamTimeSamples=stream;
        { audio::CallbackScope callback; fixture.session.process(buffer.io); }
        stream+=buffer.io.frames;
        check(!fixture.session.transport().playing() && fixture.session.transport().position()==stopAt &&
              buffer.silent(0,buffer.io.frames) && fixture.session.readLaunchStatus(rows,header) &&
              rows[0].run==capture.heldRun && rows[0].queued.action==capture.heldAction,
              "the held callback stays silent and keeps the original receipt and run");
        if (capture.heldAction==LaunchQueuedAction::Start)
            check(rows[0].queued.clip==capture.queuedClip && rows[0].queued.tick==capture.dueTick,
                  "an unheard Trigger keeps its saved target and due tick while transport is held");
    }
    if (laterTrigger) enqueueGesture();
    else fixture.session.transport().play();
    buffer.io.frames=blockSize;
    buffer.io.streamTimeSamples=stream;
    {
        audio::CallbackScope callback;
        auto block=fixture.session.beginRender();
        block.observeLaunchTransitions(&capture,[](void* context,const LaunchTransition& edge,std::int64_t) noexcept {
            if (edge.track==1 && edge.newClip==18)
                static_cast<BoundaryStopCapture*>(context)->resumeStart=edge.sample;
        });
        (void)block.process(buffer.io);
    }
    check(fixture.session.readLaunchStatus(rows,header) && fixture.session.transport().playing() &&
          fixture.session.transport().position()==stopAt+blockSize,
          "ordinary resumed graph processes the same physical interval");
    capture.resumeClip=rows[0].clip;
    capture.resumeRun=rows[0].run;
    for (std::size_t channel=0; channel<capture.resumed.size(); ++channel)
        for (std::size_t index=0; index<capture.resumed[channel].size(); ++index)
            capture.resumed[channel][index]=buffer.sample(static_cast<int>(channel),static_cast<int>(index));
    check(audit.clean() && fixture.sqlOnCallback==0 && fixture.unchanged(),
          "Stop and subsequent motion keep callback work and authored state bounded");
    return capture;
}

void transportStopPriority() {
    const std::array<std::optional<LaunchRequestKind>,3> commands{{
        std::nullopt,LaunchRequestKind::StopTrack,LaunchRequestKind::StopAll}};
    for (const auto width : {Precision::Float32,Precision::Float64}) {
        for (const auto local : {false,true}) {
            for (const auto kind : commands) {
                const auto zero=boundaryStop(width,false,kind,local);
                const auto split=boundaryStop(width,true,kind,local);
                check(zero.heldClip==split.heldClip && zero.heldRun==split.heldRun && zero.heldAction==split.heldAction &&
                      zero.dueTick==split.dueTick && zero.resumeClip==split.resumeClip && zero.resumed==split.resumed,
                      "the same transport Stop cannot change the stored native run or signed PCM with the callback boundary");
                if (kind)
                    check(zero.heldClip==17 && zero.heldRun!=0 && zero.heldAction==LaunchQueuedAction::Stop &&
                          zero.dueTick==ppq && zero.resumeClip==0 && zero.resumed[0][stopGraphDelay+4]>.20 &&
                          zero.resumed[1][stopGraphDelay+4]<-.20 && zero.resumed[0][stopGraphDelay+17]==0,
                          "the future Quarter remains queued, plays its 17-frame signed prefix and stops through compensation");
            }
        }
        for (const auto kind : {LaunchRequestKind::StopTrack,LaunchRequestKind::StopAll}) {
            for (const auto timing : {BoundaryStopTiming::DueQuarter,BoundaryStopTiming::AlreadyHeld}) {
                const auto control=boundaryStop(width,false,kind,true,timing);
                check(control.heldClip==0 && control.heldRun==0 && control.heldAction==LaunchQueuedAction::None &&
                      control.resumeClip==0 && control.resumed[0][stopGraphDelay+4]==0,
                      "due-now and later held requests still settle without restarting the native run");
            }
        }
    }
}


void transportStopKeepsUnheardTrigger() {
    constexpr auto trigger = LaunchRequestKind::SlotPress;
    const auto retained = [](const BoundaryStopCapture& result) {
        return result.heldClip==17 && result.heldRun!=0 && result.heldAction==LaunchQueuedAction::Start &&
            result.queuedClip==18 && result.resumeClip==18 && result.resumeRun!=result.heldRun;
    };
    for (const auto width : {Precision::Float32,Precision::Float64}) {
        for (const auto local : {false,true}) {
            const auto zero=boundaryStop(width,false,trigger,local,BoundaryStopTiming::TriggerAtCut);
            const auto split=boundaryStop(width,true,trigger,local,BoundaryStopTiming::TriggerAtCut);
            check(retained(zero) && retained(split) && zero.dueTick==ppq && split.dueTick==ppq &&
                  zero.heldRun==split.heldRun && zero.resumeStart==24000 && split.resumeStart==24000 && zero.resumed==split.resumed,
                  "an exact Quarter Trigger stays parked at either global Stop cut and resumes the same signed stereo");
            check(zero.resumed[0][stopGraphDelay-1]==0 && zero.resumed[1][stopGraphDelay-1]==0 &&
                  zero.resumed[0][stopGraphDelay+4]>.12 && zero.resumed[0][stopGraphDelay+4]<.22 &&
                  zero.resumed[1][stopGraphDelay+4]<-.12,
                  "the distinct Trigger produces its own signed stereo at the real compensated resume offset");
        }
        const auto immediate=boundaryStop(width,false,trigger,true,BoundaryStopTiming::ImmediateTrigger);
        check(retained(immediate) && immediate.resumeStart==23983,"the immediate same-cut Trigger also waits for explicit Play");
        const auto prefix=boundaryStop(width,true,trigger,true,BoundaryStopTiming::ImmediateTrigger);
        check(prefix.heldClip==18 && prefix.heldRun!=0 && prefix.heldAction==LaunchQueuedAction::None &&
              prefix.resumeClip==18 && prefix.resumeRun==prefix.heldRun && prefix.resumeStart==-1,
              "a Trigger that has already played inside the rolling prefix stays on the actual new run");
        const auto later=boundaryStop(width,false,trigger,true,BoundaryStopTiming::LaterTrigger);
        check(later.heldClip==17 && later.heldRun!=0 && later.heldAction==LaunchQueuedAction::None &&
              later.resumeClip==18 && later.resumeRun!=later.heldRun && later.resumeStart==23983 && later.resumed==immediate.resumed,
              "a genuinely later Trigger while held can still start transport on its own");
    }
}

constexpr std::size_t fadeWindow = 5*blockSize;
constexpr std::int64_t dueSample = 24000, startSample = dueSample-8*blockSize;

enum class CutCase { Zero, Interior, Rolling, Relocated };
struct CutTrace {
    std::array<LaunchTrackStatus,2> held{};
    std::array<LaunchTransition,2> stops{};
    std::array<std::array<double,fadeWindow>,2> pcm{};
    std::size_t stopCount=0;
};

CutTrace dueStopFade(Precision width,CutCase cut,LaunchRequestKind kind,bool local) {
    Content config;
    config.transportStopSlot=true;
    config.stopFadedPair=true;
    Project fixture(width,120,config);
    auto link=participant();
    LinkPlayback playback(fixture.session,*link);
    Buffer buffer(width);
    const auto incarnation=fixture.session.launchIncarnation();
    check(incarnation && fixture.session.graph().currentGraph()->latencySamples()==stopGraphDelay,
          "the persisted native pair renders through the actual compensated graph");
    const std::array starts{LaunchRequest{LaunchRequestKind::SlotPress,1,10,17,incarnation},
                            LaunchRequest{LaunchRequestKind::SlotPress,3,10,19,incarnation}};
    check(playback.setLaunchTick((startSample*ppq+12000)/24000) && fixture.session.postLaunchGesture(starts),
          "queue both saved native Fades on the shared clock");
    constexpr std::int64_t timestamp=12000000, physicalDelay=23;
    std::int64_t stream=0;
    const auto frameAt = [&](bool plays) {
        auto frame=captured(timestamp+microsForFrames(stream+stopGraphDelay+physicalDelay),plays);
        frame.beat=static_cast<double>(startSample+stream)/24000.0;
        return frame;
    };
    const auto linkRender = [&](std::int32_t frames,const LinkFrame& frame,const LinkCommand& command = {}) {
        buffer.io.frames=frames;
        buffer.io.streamTimeSamples=stream;
        const auto result=render(playback,buffer,frame,command);
        stream+=frames;
        return result;
    };
    bool blocksReady=true;
    const bool split=cut==CutCase::Interior || cut==CutCase::Relocated;
    for (int settled=0; settled<8; ++settled) {
        const auto count=split && settled==7 ? blockSize-1 : blockSize;
        const auto previous=stream;
        const auto result=linkRender(count,frameAt(true));
        blocksReady=blocksReady && result.valid && (settled!=0 || result.started) && !result.waiting &&
            fixture.session.transport().position()==startSample+previous+count;
    }
    check(blocksReady && buffer.sample(0,blockSize-2)>.12 && buffer.sample(1,blockSize-2)<-.12,
          "both signed sources contribute stable compensated PCM before the quarter cut");
    const auto* first=TimedSceneOverlayTestAccess::adoptedClip(fixture.session,17);
    const auto* second=TimedSceneOverlayTestAccess::adoptedClip(fixture.session,19);
    check(first && second && first->warpPageReader() && second->warpPageReader() &&
          first->warpPageReader()!=second->warpPageReader(),"both saved native sources have independent actual page readers");
    const auto status = [&] {
        std::array<LaunchTrackStatus,8> available{};
        std::array<LaunchTrackStatus,2> result{};
        LaunchStatusHeader header{};
        check(fixture.session.readLaunchStatus(available,header),"read actual adopted run status and queue");
        for (std::size_t index=0; index<result.size(); ++index) {
            const auto id=starts[index].track;
            const auto found=std::ranges::find(available,id.value(),&LaunchTrackStatus::track);
            if (found!=available.end()) result[index]=*found;
        }
        return result;
    };
    const auto before=status();
    check(before[0].clip==17 && before[1].clip==19 && before[0].run && before[1].run &&
          before[0].run!=before[1].run,"two independent actual native runs have matured past Fade In");
    const auto track=kind==LaunchRequestKind::StopTrack ? std::optional<std::int64_t>{1} : std::nullopt;
    const auto scene=kind==LaunchRequestKind::ScenePress ? std::optional<std::int64_t>{12} : std::nullopt;
    check(fixture.session.postLaunchGesture(std::array{LaunchRequest{kind,track,scene,{},incarnation}}),
          "queue the saved Quarter clip Stop");
    Audit audit;
    CutTrace trace;
    if (cut==CutCase::Relocated) {
        const auto prior=linkRender(1,frameAt(true));
        check(prior.valid && !prior.stopped && fixture.session.transport().position()==dueSample,
              "the rolling prefix admits the request without rendering its due sample");
        fixture.session.transport().play(false);
        fixture.session.transport().locate(dueSample);
        buffer.io.frames=blockSize-1;
        buffer.io.streamTimeSamples=stream;
        { audio::CallbackScope callback; fixture.session.process(buffer.io); }
        stream+=buffer.io.frames;
        trace.held=status();
        fixture.session.transport().play();
    } else if (cut!=CutCase::Rolling) {
        auto frame=frameAt(false);
        frame.transportChangeMicros=timestamp+microsForFrames(dueSample-startSample+stopGraphDelay+physicalDelay);
        LinkCommand command;
        if (local) command.transport=LinkTransport::Stop;
        const auto received=linkRender(cut==CutCase::Interior ? blockSize : blockSize-1,frame,command);
        check(received.valid && received.stopped && received.stopOffset==(cut==CutCase::Interior ? 1 : 0) &&
              fixture.session.transport().position()==dueSample && !fixture.session.transport().playing(),
              "both physical partitions really hold the same due sample");
        trace.held=status();
        fixture.session.transport().play();
    }
    for (std::size_t at=0; at<fadeWindow; at+=blockSize) {
        buffer.io.frames=blockSize;
        buffer.io.streamTimeSamples=stream;
        {
            audio::CallbackScope callback;
            auto rendered=fixture.session.beginRender();
            rendered.observeLaunchTransitions(&trace,[](void* context,const LaunchTransition& event,std::int64_t) noexcept {
                auto& result=*static_cast<CutTrace*>(context);
                if (event.newClip==0 && event.oldClip && result.stopCount<result.stops.size())
                    result.stops[result.stopCount++]=event;
            });
            (void)rendered.process(buffer.io);
        }
        stream+=blockSize;
        for (int channel=0; channel<2; ++channel)
            for (int frame=0; frame<blockSize; ++frame)
                trace.pcm[static_cast<std::size_t>(channel)][at+static_cast<std::size_t>(frame)]=buffer.sample(channel,frame);
    }
    const bool all=kind!=LaunchRequestKind::StopTrack;
    const auto final=status();
    check(fixture.session.transport().position()==dueSample+static_cast<std::int64_t>(fadeWindow) && final[0].clip==0 &&
          final[1].clip==(all ? 0 : 19) && (all || final[1].run==before[1].run),
          "the explicit motion never resurrects a stopped run and preserves the continuing peer");
    check(audit.clean() && fixture.sqlOnCallback==0 && fixture.unchanged(),
          "Stop and explicit motion preserve the realtime budget and saved records");
    return trace;
}

void transportStopSettlesDueQuarterFade() {
    constexpr std::size_t fadeFrames=192, first=stopGraphDelay, last=first+fadeFrames;
    for (const auto width : {Precision::Float32,Precision::Float64}) {
        for (const auto kind : {LaunchRequestKind::StopTrack,LaunchRequestKind::StopAll}) {
            const bool all=kind==LaunchRequestKind::StopAll;
            const auto rolling=dueStopFade(width,CutCase::Rolling,kind,true);
            check(rolling.stopCount==(all ? 2u : 1u) && rolling.pcm[0][first]>.12 && rolling.pcm[1][first]<-.12,
                  "an ordinary rolling manual Stop emits the actual signed Fade after compensation");
            for (std::size_t index=0; index<rolling.stopCount; ++index)
                check(rolling.stops[index].oldFade && rolling.stops[index].oldRun!=0 && rolling.stops[index].sample==dueSample,
                      "the running Fade belongs to the original clip and exact Quarter sample");
            for (const auto local : {false,true}) {
                const auto zero=dueStopFade(width,CutCase::Zero,kind,local);
                const auto prefix=dueStopFade(width,CutCase::Interior,kind,local);
                for (const auto* held : {&zero,&prefix}) {
                    check(held->held[0].clip==0 && held->held[0].run==0 &&
                          held->held[1].clip==(all ? 0 : 19) && (held->held[1].run==0)==all &&
                          held->held[0].queued.action==LaunchQueuedAction::None &&
                          held->held[1].queued.action==LaunchQueuedAction::None && held->stopCount==0,
                          "the caused due Stop settles on the hold and cannot start another Fade on explicit Play");
                }
                check(zero.held[1].run==prefix.held[1].run && zero.pcm==prefix.pcm,
                      "identical physical hold and resume give identical signed compensated PCM across the cut");
                const auto differs = [&](std::size_t frame) {
                    return zero.pcm[0][frame]!=rolling.pcm[0][frame] || zero.pcm[1][frame]!=rolling.pcm[1][frame];
                };
                bool fadeMatchesWidth=true;
                for (std::size_t frame=first; frame<fadeWindow; ++frame)
                    fadeMatchesWidth=fadeMatchesWidth && differs(frame)==(frame<last);
                check(fadeMatchesWidth,"only the running reference produces the complete 192-frame outgoing Fade");
                if (all) {
                    const auto silent=[](double value) { return value==0; };
                    check(std::ranges::all_of(std::span(zero.pcm[0]).subspan(first),silent) &&
                          std::ranges::all_of(std::span(zero.pcm[1]).subspan(first),silent),
                          "Stop All resumes silence after compensation");
                } else {
                    check(zero.pcm[0][first]<-.12 && zero.pcm[1][first]>.12,
                          "Stop Track leaves only the independently signed continuing peer");
                }
            }
        }
    }
    const auto relocated=dueStopFade(Precision::Float64,CutCase::Relocated,LaunchRequestKind::StopAll,true);
    const auto scene=dueStopFade(Precision::Float64,CutCase::Interior,LaunchRequestKind::ScenePress,true);
    for (const auto* control : {&relocated,&scene}) {
        check(control->held[0].clip==17 && control->held[1].clip==19 &&
              control->held[0].queued.action==LaunchQueuedAction::Stop && control->held[0].queued.tick==ppq &&
              control->held[1].queued.action==LaunchQueuedAction::Stop && control->held[1].queued.tick==ppq &&
              control->stopCount==2 && control->stops[0].sample==dueSample && control->stops[1].sample==dueSample,
              "a same-coordinate locate and saved Scene Stop retain their existing resume authority");
    }
}

void launchStop() {
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Project project(width);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(width);
        const auto* instance = project.instrument;
        const auto beforeLoads = instance->stateLoads;
        constexpr std::int64_t origin = 1000000;
        auto frame = captured(origin);
        frame.launchMicros = origin + microsForFrames(17);
        Audit audit;
        const auto start = render(playback, buffer, frame);
        check(start.valid && start.started && start.startOffset == 17 && !start.waiting,
              "captured peer launch starts the real Session at physical frame 17");
        check(buffer.silent(0, 17) && buffer.sounds(17, 64),
              "native Warp audio and MIDI instrument both start at frame 17 in either precision");
        check(project.session.transport().position() == 47 && project.instrument->ons() == 1,
              "only the played physical slice advances the native clock and starts one note");
        const auto noteId = project.instrument->active;
        frame = captured(origin + microsForFrames(64), false);
        frame.transportChangeMicros = frame.audibleMicros + microsForFrames(23);
        frame.beat = 64 * 120. / (60 * rate);
        const auto stop = render(playback, buffer, frame);
        check(stop.valid && stop.stopped && stop.stopOffset == 23 && !project.session.transport().playing(),
              "captured peer stop lands at physical frame 23 of the following callback");
        check(buffer.sounds(0, 23) && buffer.silent(23, 64),
              "actual PCM from both native paths stops at the selected interior sample");
        check(project.session.transport().position() == 70 && project.instrument->offs() == 1 &&
              project.instrument->active == 0 && project.instrument->events[1].noteId == noteId,
              "stop advances exactly 23 frames and releases the original held note identity");
        check(audit.clean() && project.sqlOnCallback == 0,
              "native launch and stop callbacks perform no allocation, free, file I/O, SQL or linked mutex calls");
        check(project.instrument == instance && project.instances == 1 && instance->stateLoads == beforeLoads,
              "start and stop keep the actual loaded device instance and its state");
        check(project.unchanged(), "Link performance writes no project rows, changes or history");
    }
}

void preparation() {
    Project project(Precision::Float32, std::nullopt);
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float32);
    auto frame = captured(2000000, false, 90);
    auto first = render(playback, buffer, frame);
    check(first.valid && first.waiting && static_cast<bool>(first.preparation),
          "an unprepared external tempo returns an owned preparation packet");
    Audit audit;
    bool callbackAccepted = false;
    { audio::CallbackScope callback; callbackAccepted = playback.prepare(*project.store, first.preparation, frame.audibleMicros); }
    check(!callbackAccepted && audit.clean() && project.sqlOnCallback == 0,
          "owner preparation rejects callback use before touching SQL or allocating");
    check(!playback.prepare(*project.store, first.preparation, frame.audibleMicros + 2000001),
          "owner refuses a tempo packet more than two seconds old");
    frame.audibleMicros += 1000; frame.tempo = 100;
    const auto replacement = render(playback, buffer, frame);
    check(static_cast<bool>(replacement.preparation) &&
          replacement.preparation.serial != first.preparation.serial &&
          !playback.prepare(*project.store, first.preparation, frame.audibleMicros),
          "a later tempo request supersedes an earlier owner's packet");
    const auto* instance = project.instrument;
    check(playback.prepare(*project.store, replacement.preparation, frame.audibleMicros),
          "serialized owner prepares the requested native performance generation");
    check(!playback.prepare(*project.store, replacement.preparation, frame.audibleMicros),
          "an already consumed preparation packet cannot be applied twice");
    project.prime();
    frame = captured(frame.audibleMicros + 1000, true, 100);
    const auto started = render(playback, buffer, frame);
    check(started.valid && started.started && !started.waiting && buffer.sounds(0, 64),
          "newly prepared tempo drives real native PCM and MIDI on the next launch");
    check(project.instrument == instance && project.instances == 1 && project.instrument->last.bpm == 100,
          "owner clock preparation keeps the instance while its actual TransportInfo changes");
    check(project.unchanged(), "preparation, stale rejection and performance leave authored tempo and history unchanged");
}

void latencyBoundary() {
    Project project(Precision::Float64);
    project.instrument->delayFrames = 37;
    check(project.session.rebuild() && project.session.graph().currentGraph()->latencySamples() == 37,
          "actual delayed instrument makes a nonzero compensated native graph");
    project.prime();
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float64);
    const LinkBuffer timing{link->clockMicros(), 4000, 4};
    LinkCommand play; play.transport = LinkTransport::Play;
    Audit audit;
    LinkPlayback::Result result;
    { audio::CallbackScope callback; result = playback.process(buffer.io, timing, play); }
    check(result.valid && result.frame.audibleMicros == timing.callbackMicros + 4000 + microsForFrames(37),
          "actual SDK capture adds physical latency and the pinned graph compensation exactly once");
    check(buffer.silent(0, 37) && buffer.sounds(37, 64),
          "real instrument delay and compensation align MIDI and Warp PCM at the same sample");
    check(audit.clean() && project.sqlOnCallback == 0,
          "actual SDK-to-native callback with nonzero graph latency remains realtime clean");
}

void continuity() {
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Project project(width);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(width);
        auto frame = captured(3000000);
        (void)render(playback, buffer, frame);
        const auto held = project.instrument->active;
        check(held != 0 && project.instrument->ons() == 1, "native MIDI note is held before external tempo change");
        const auto initialPosition = project.session.transport().position();
        frame.audibleMicros += microsForFrames(64);
        frame.beat = static_cast<double>(initialPosition) * 120 / (60 * rate);
        frame.tempo = 240;
        const auto request = render(playback, buffer, frame);
        check(static_cast<bool>(request.preparation), "live peer tempo change asks the owner for a performed boundary");
        const auto before = project.session.transport().position();
        check(playback.prepare(*project.store, request.preparation, frame.audibleMicros),
              "live tempo change prepares the private musical clock off callback");
        project.prime();
        frame.audibleMicros += microsForFrames(64);
        frame.beat += 64 * 240. / (60 * rate);
        Audit audit;
        const auto next = render(playback, buffer, frame);
        check(next.valid && project.session.transport().position() == before + 64 && buffer.sounds(0, 64),
              "performed tempo change preserves elapsed samples and continuous native audio");
        check(project.instrument->active == held && project.instrument->ons() == 1 && project.instrument->offs() == 0,
              "clock-only generation preserves the held authored note without off/retrigger");
        check(audit.clean() && project.sqlOnCallback == 0, "clock generation handoff has a clean realtime callback");
        frame.enabled = false;
        const auto disable = render(playback, buffer, frame);
        check(static_cast<bool>(disable.preparation) && !disable.preparation.tempo,
              "disabling Link requests restoration of the authored project tempo");
        check(playback.prepare(*project.store, disable.preparation, frame.audibleMicros),
              "owner restores the authored clock after Link is disabled");
        project.prime();
        const auto restored = render(playback, buffer, frame);
        check(restored.valid && !project.session.spec().externalTempoBpm && project.instrument->last.bpm == 120,
              "disabled consumer actually renders with authored tempo again");
        check(project.instances == 1 && project.unchanged(),
              "tempo change and disable restoration retain one device and the complete authored project");
    }
}

void warpedLoopFollowsPeerTempo(std::string_view mode) {
    constexpr int change = 188 * blockSize;
    constexpr int length = 48'000;
    static_assert(length % blockSize == 0);
    constexpr double initial = 120, target = 140;
    Project project(Precision::Float64, initial, {.loop = std::nullopt, .warpLandmarks = true, .warpMode = mode});
    const auto latency = project.session.graph().currentGraph()->latencySamples();
    const bool r3 = mode == "complex";
    check(r3 ? latency > 0 : latency == 0, "the Link project reports its Warp mode's graph latency");
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float64);
    constexpr std::int64_t origin = 28000000;
    auto frame = captured(origin, true, initial);
    std::array<std::vector<double>, 2> pcm{std::vector<double>(length), std::vector<double>(length)};
    bool valid = true, clean = true;
    double prepareMs = 0;
    for (int offset = 0; offset < length; offset += blockSize) {
        if (offset != change + blockSize) project.prime();
        frame.audibleMicros = origin + microsForFrames(offset);
        frame.tempo = offset < change ? initial : target;
        frame.beat = (std::min(offset, change) * initial + std::max(0, offset - change) * target) / (60 * rate);
        Audit audit;
        const auto result = render(playback, buffer, frame);
        clean = clean && audit.clean();
        valid = valid && result.valid && project.session.transport().position() == offset + blockSize;
        if (offset == change) {
            check(static_cast<bool>(result.preparation) && result.preparation.tempo == target,
                  "peer tempo change requests an exact performed boundary");
            const auto start = std::chrono::steady_clock::now();
            const auto* previousGraph = project.session.graph().currentGraph();
            const auto* previousClips = project.session.clips();
            const auto previousTempo = project.session.spec().externalTempoBpm;
            bool prepared = playback.prepare(*project.store, result.preparation, frame.audibleMicros);
            // The synthetic driver stays at this boundary while the owner runs.
            // A busy page worker can miss its wall-clock deadline. Retry only a
            // readiness timeout, with the same packet and captured clock.
            for (unsigned attempt = 0; !prepared && attempt < 2 &&
                 project.session.error() == "external tempo source pages could not catch the current driver position";
                 ++attempt) {
                const bool keptPlayback = project.session.graph().currentGraph() == previousGraph &&
                    project.session.clips() == previousClips &&
                    project.session.spec().externalTempoBpm == previousTempo &&
                    project.session.transport().position() == offset + blockSize;
                check(keptPlayback, "a readiness timeout keeps the running graph, PCM and tempo");
                if (!keptPlayback) break;
                prepared = playback.prepare(*project.store, result.preparation, frame.audibleMicros);
            }
            check(prepared, "peer change publishes already requested streaming source pages");
            prepareMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        } else {
            valid = valid && !result.preparation;
        }
        for (int channel = 0; channel < 2; ++channel)
            for (int i = 0; i < blockSize; ++i)
                pcm[static_cast<std::size_t>(channel)][static_cast<std::size_t>(offset + i)] = buffer.sample(channel, i);
    }
    check(valid, "Link Warp playback advances without an extra locate or tempo preparation");
    check(clean && project.sqlOnCallback == 0 && project.session.clips()->underrunSamples() == 0,
          "peer tempo and Warp loop transitions are clean in the callback");

    const auto peak = [&](std::size_t channel, int expected) {
        const auto& audio = pcm[channel];
        constexpr int window = 5000;
        const auto best = std::max_element(audio.begin() + expected - window, audio.begin() + expected + window + 1);
        return std::pair{static_cast<int>(std::abs((best - audio.begin()) - expected)), *best};
    };
    int warpError = 0, dryError = 0;
    double minWarpPeak = 1, minDryPeak = 1;
    for (const auto source : {6000, 18000, 30000, 42000}) {
        const auto expected = source < change ? source :
            static_cast<int>(std::lround(change + (source - change) * initial / target));
        const auto [error, level] = peak(0, expected + latency);
        warpError = std::max(warpError, error);
        minWarpPeak = std::min(minWarpPeak, level);
    }
    for (const auto expected : {10000, 22000, 34000}) {
        const auto [error, level] = peak(1, expected + latency);
        dryError = std::max(dryError, error);
        minDryPeak = std::min(minDryPeak, level);
    }
    std::printf("Link %.*s 120→140 BPM at frame %d: Warp loop peak error %d samples, dry peak error %d samples, "
                "minimum Warp peak %.3f FS, owner %.2f ms\n",
                static_cast<int>(mode.size()), mode.data(), change, warpError, dryError, minWarpPeak, prepareMs);
    check(minWarpPeak >= (r3 ? 0.4 : 0.6) && minDryPeak >= 0.6, "warped and dry landmarks retain audible peaks");
    check(warpError <= (r3 ? 160 : 1), "warped repeats follow the new peer tempo within method tolerance");
    check(dryError == 0, "unwarped PCM retains its physical source clock through a peer tempo change");
    check(project.unchanged(), "a realtime Warp peer tempo change leaves the project and history untouched");
}


void delayedPageAtLinkBoundary() {
    constexpr int after = 8192;
    constexpr int change = after-blockSize;
    constexpr std::int64_t stamp = 72000000;
    struct Take {
        std::array<double, blockSize * 2> pcm{};
        std::uint64_t underruns = 0;
        bool clean = false;
    };
    const auto run = [&](bool warmActual) {
        // Keep a genuinely missing old page unavailable during this callback,
        // regardless of how soon the worker sees the callback's new request.
        std::atomic<bool> rendered = false;
        ClipPlayback::RequestSnapshotProbeForTest guard{
            &rendered,nullptr,nullptr,
            [](void* opaque,std::int64_t,std::int64_t page) noexcept {
                if (page!=0) return;
                const auto& finished = *static_cast<const std::atomic<bool>*>(opaque);
                while (!finished.load(std::memory_order_acquire))
                    std::this_thread::yield();
            },nullptr};
        Project project(Precision::Float64,120,{.loop=std::nullopt,.warpLandmarks=true,.warpMode="complex"});
        auto link = participant();
        LinkPlayback playback(project.session,*link);
        Buffer buffer(Precision::Float64);
        LinkPlayback::Result cut;
        auto frame = captured(stamp);
        if (project.session.graph().currentGraph()->latencySamples()!=2048)
            throw std::runtime_error("expected the real compensated R3 track");
        for (int offset=0;offset<=change;offset+=blockSize) {
            project.prime();
            frame.audibleMicros = stamp + microsForFrames(offset);
            frame.beat = static_cast<double>(offset)*120/(60*rate);
            frame.tempo = offset<change ? 120 : 140;
            cut=render(playback,buffer,frame);
        }
        const auto& held = project.session.transport();
        if (!cut.preparation || cut.preparation.tempo!=140 || held.position()!=after ||
            held.delayedSample(0,2048)!=after-2048 || held.streamedFrames()!=after)
            throw std::runtime_error("expected the captured tempo packet at the live compensated page edge");
        bool ready=false;
        for (unsigned attempt=0;attempt<3 && !ready;++attempt)
            ready=playback.prepare(*project.store,cut.preparation,frame.audibleMicros);
        if (!ready) throw std::runtime_error(project.session.error());
        auto& candidate=*project.session.clips();
        if (warmActual && !candidate.primeAt(held,std::chrono::seconds(10)))
            throw std::runtime_error("could not warm the actual compensated playhead");
        candidate.setRequestSnapshotProbeForTest(&guard);
        const auto before=candidate.underrunSamples();
        frame.audibleMicros=stamp+microsForFrames(after);
        frame.beat=(static_cast<double>(change)*120+blockSize*140)/(60*rate);
        Audit audit;
        const auto result=render(playback,buffer,frame);
        rendered.store(true,std::memory_order_release);
        candidate.setRequestSnapshotProbeForTest(nullptr);
        // Join any in-flight test probe before its stack capture goes away.
        auto wanted=held;
        if (!candidate.primeAt(wanted,std::chrono::seconds(10)))
            throw std::runtime_error("compensated source failed after releasing the held page");
        if (!result.valid || held.position()!=after+blockSize)
            throw std::runtime_error("the performed callback did not advance once");
        return Take{buffer.wide,candidate.underrunSamples()-before,
                    audit.clean() && project.sqlOnCallback==0 && project.unchanged()};
    };
    const auto actual = run(false);
    const auto reference = run(true);
    check(actual.underruns==0 && reference.underruns==0,
          "Link owner primes the exact currently heard compensated R3 page before swapping graphs");
    const auto nonzero = std::ranges::count_if(reference.pcm,[](double sample){return sample!=0;});
    check(nonzero>0 && actual.pcm==reference.pcm && actual.clean && reference.clean,
          "performed callback matches independent fully warm stereo and stays realtime clean");
    std::printf("delayed page: %llu missing, reference nonzero %lld, max delta %.12f\n",
                static_cast<unsigned long long>(actual.underruns),static_cast<long long>(nonzero),
                std::abs(actual.pcm[0]-reference.pcm[0]));
}

enum class RetryAuthority { Same, Expired, Superseded, Store, Format, Rewrite, Replace, LateSerial, LateStore, WithdrawUnsubmitted, WithdrawCold, OfferPlays, OfferExpires, OfferWithdraws, OfferRefresh, OfferSameRoute, OfferChangedRoute, FreshOversized, FreshSuperseded, FreshUnsupported };

struct ColdRetryPage {
    std::binary_semaphore entered{0}, resume{0}, finished{0};
    std::atomic<unsigned> firstPageClaims{0};
    std::atomic<bool> parked{false}, timeLimit{false}, signalFinish{false};
    ClipPlayback::RequestSnapshotProbeForTest probe{
        this, nullptr,
        [](void* context) noexcept {
            auto& page = *static_cast<ColdRetryPage*>(context);
            if (page.signalFinish.exchange(false)) page.finished.release();
        },
        [](void* context, std::int64_t, std::int64_t requested) noexcept {
            auto& page = *static_cast<ColdRetryPage*>(context);
            if (requested != 2 || page.parked.exchange(true)) return;
            page.entered.release();
            if (!page.resume.try_acquire_for(std::chrono::seconds(10))) page.timeLimit.store(true);
            page.signalFinish.store(true);
        },
        [](void* context, std::int64_t, std::int64_t requested, bool claimed) noexcept {
            auto& page = *static_cast<ColdRetryPage*>(context);
            if (requested == 1 && claimed) ++page.firstPageClaims;
        }
    };
};

std::weak_ptr<void> retrySourceLifetime(ClipPlayback* clips) {
    if (!clips) return {};
    const auto sources = clips->sourcesFor(1);
    return sources.size() == 1 ? sources.front()->sourceLifetime() : std::weak_ptr<void>{};
}

bool sameRetrySource(const std::weak_ptr<void>& a, const std::weak_ptr<void>& b) {
    return !a.owner_before(b) && !b.owner_before(a);
}

bool reviseLinkFixtureWav(const Project& project, const std::filesystem::path& path,
                          std::span<const float> pcm, bool replaceFile) {
    std::error_code error;
    const auto before = media::readFileRevision(path, error);
    if (!before) return false;
    const auto modified = std::filesystem::last_write_time(path);
    const auto target = replaceFile ? project.directory.path() / "replacement.wav" : path;
    audio::WavWriter writer(target, 48000, 2, audio::WavFormat::Float32);
    writer.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()/2));
    writer.close();
    std::filesystem::last_write_time(target, modified);
    if (replaceFile) std::filesystem::rename(target, path);
    const auto after = media::readFileRevision(path, error);
    return after && before->size == after->size && before->modified == after->modified &&
           (before->identity != after->identity) == replaceFile && *before != *after && project.unchanged();
}

bool changeRetryWav(const Project& project, bool replaceFile) {
    const auto pcm = signedRetrySamples(true);
    return reviseLinkFixtureWav(project,project.directory.path()/"source.wav",pcm,replaceFile);
}

bool renameRetryTrack(Project& project) {
    OpRequest op;
    op.opType = "track.rename";
    op.payload = {{"id", 1}, {"name", "Current authored Warp"}};
    return OpJournal(*project.store).commit(op).ok && project.session.refresh(*project.store);
}

void privateLinkSourceRetry(RetryAuthority authority) {
    ColdRetryPage cold;
    const bool repitch = authority == RetryAuthority::FreshUnsupported;
    const Content content{.loop=std::nullopt,.warpMode=repitch ? "re-pitch" : "complex",.signedRetrySource=true};
    Project project(Precision::Float64,120,content), reference(Precision::Float64,120,content);
    auto link = participant(), referenceLink = participant();
    LinkPlayback playback(project.session,*link), referencePlayback(reference.session,*referenceLink);
    Buffer buffer(Precision::Float64), expected(Precision::Float64);
    const auto sameStereo = [&] {
        return std::memcmp(buffer.wide.data(),expected.wide.data(),sizeof(buffer.wide)) == 0 &&
               buffer.sample(0,0) > .2 && buffer.sample(1,0) < -.2;
    };
    device::DeviceCore driver, referenceDriver;
    if (authority == RetryAuthority::Format &&
        (!driver.open(project.session,rate,blockSize,blockSize).opened ||
         !referenceDriver.open(reference.session,rate,blockSize,blockSize).opened))
        throw std::runtime_error("initial real Link device grant");
    constexpr auto change = 188 * blockSize;
    constexpr auto physicalCut = change+blockSize;
    constexpr auto latencyDelta = 128;
    const bool routeOffer = authority == RetryAuthority::OfferSameRoute || authority == RetryAuthority::OfferChangedRoute;
    if (routeOffer) project.instrument->pulseSample = reference.instrument->pulseSample = physicalCut-(2048-latencyDelta);
    constexpr auto start = std::int64_t{28000000};
    LinkPlayback::Result result, referenceResult;
    for (int offset = 0; offset <= change; offset += blockSize) {
        project.prime();
        reference.prime();
        auto frame = captured(start+microsForFrames(offset),true,offset < change ? 120 : 140);
        frame.beat = static_cast<double>(offset)*120/(60*rate);
        result = render(playback,buffer,frame);
        referenceResult = render(referencePlayback,expected,frame);
    }
    const auto packet = result.preparation;
    if (!packet || packet.tempo != 140 || !referenceResult.preparation)
        throw std::runtime_error("capture a real performed Link retry packet");
    const auto* graph = project.session.graph().currentGraph();
    auto* clips = project.session.clips();
    auto* instrument = project.instrument;
    const auto held = project.session.transport().position();
    const auto heldNote = instrument->active;
    const auto heldMidi = [&] {
        return heldNote && project.instrument == instrument && project.instances == 1 &&
               instrument->active == heldNote && instrument->ons() == 1 && instrument->offs() == 0;
    };
    const auto media = clips->externalSources();
    Session::DriverClock before{}, after{};
    check(graph->latencySamples() == (repitch ? 0 : 2048) && media.size() == 1 && media.front().clipId == 7 &&
          media.front().path == project.directory.path()/"source.wav" && sameStereo() && heldMidi() &&
          project.session.readDriverClock(before) && before.sample == held && before.playing,
          "Link retry starts from real compensated forward Complex WAV stereo and a held note");

    const auto withdrawToHeardTempo = [&](const std::weak_ptr<void>& abandoned) {
        const auto oldPublished = project.session.graph().stats().published;
        const auto oldSwaps = project.session.graph().stats().swaps;
        const auto hadPrivateWorker = !abandoned.expired();
        const auto capture120 = [&](std::int64_t sample) {
            auto frame = captured(start+microsForFrames(sample),true,120);
            frame.beat = static_cast<double>(sample)*120/(60*rate);
            return frame;
        };
        project.prime();
        reference.prime();
        const auto returnedFrame = capture120(held);
        Audit audit;
        const auto returned = render(playback,buffer,returnedFrame);
        const auto control = render(referencePlayback,expected,returnedFrame);
        check(returned.valid && control.valid && !returned.preparation && !returned.waiting &&
              sameStereo() && heldMidi() && instrument->last.bpm == 120 && audit.clean() &&
              project.session.transport().position() == held+blockSize &&
              project.session.transport().revision() == before.revision,
              "return to the already heard 120 needs no packet and renders exact old stereo and MIDI");
        check(!hadPrivateWorker || !abandoned.expired(),
              "driver cancellation leaves destruction of the parked source to the owner");

        const auto accepted = playback.prepare(*project.store,packet,returnedFrame.audibleMicros);
        LinkPlaybackTestAccess::setRetryProbe(playback,nullptr);
        check(!accepted && abandoned.expired() && project.session.spec().externalTempoBpm == 120 &&
              project.session.graph().currentGraph() == graph && project.session.clips() == clips &&
              project.session.graph().stats().published == oldPublished && project.unchanged(),
              "owner refuses the withdrawn 140 packet, disposes its draft and keeps the installed graph");

        bool exactPcm = true, exactClockAndNote = true;
        const auto end = held+2048+2*blockSize;
        for (auto sample = held+blockSize; sample < end; sample += blockSize) {
            project.prime();
            reference.prime();
            const auto frame = capture120(sample);
            const auto actual = render(playback,buffer,frame);
            const auto oldReference = render(referencePlayback,expected,frame);
            exactPcm = exactPcm && sameStereo();
            exactClockAndNote = exactClockAndNote && actual.valid && oldReference.valid &&
                !actual.preparation && instrument->last.bpm == 120 && heldMidi() &&
                project.session.graph().stats().swaps == oldSwaps;
        }
        check(exactPcm && exactClockAndNote && project.session.transport().position() == end,
              "after owner refusal the old stereo and held MIDI stay exact past the compensation aperture");
        std::printf("return to heard 120, %s 140 serial %llu, stale exchange %s, old stereo %d\n",
                    hadPrivateWorker ? "cold retained" : "unsubmitted",
                    static_cast<unsigned long long>(packet.serial),accepted ? "accepted" : "refused",exactPcm);
    };
    if (authority == RetryAuthority::WithdrawUnsubmitted) {
        withdrawToHeardTempo({});
        return;
    }

    if (authority == RetryAuthority::FreshUnsupported) {
        cold.parked.store(true);
        LinkPlaybackTestAccess::setRetryProbe(playback,&cold.probe);
        const bool accepted = playback.prepare(*project.store,packet,result.frame.audibleMicros);
        LinkPlaybackTestAccess::setRetryProbe(playback,nullptr);
        check(accepted && cold.firstPageClaims.load()==1 && !LinkPlaybackTestAccess::submitted(playback) &&
              project.session.spec().externalTempoBpm==140 && project.session.clips()!=clips,
              "fresh Re-Pitch keeps ordinary publication and completes real page one once");
        if (!reference.session.setExternalTempoAt(*reference.store,140,referenceResult.preparation.boundaryTick))
            throw std::runtime_error("prepare independent Re-Pitch control through the ordinary owner");
        auto frame = captured(start+microsForFrames(held),true,140);
        frame.beat=static_cast<double>(held)*120/(60*rate);
        const auto heard=render(playback,buffer,frame);
        const auto control=render(referencePlayback,expected,frame);
        check(heard.valid && control.valid && sameStereo() && heldMidi() && instrument->last.bpm==140,
              "unsupported staging shape keeps ordinary Re-Pitch signed stereo and uninterrupted MIDI");
        return;
    }

    if (authority == RetryAuthority::FreshOversized || authority == RetryAuthority::FreshSuperseded) {
        const auto oldStats=project.session.graph().stats();
        // This arm measures page-one claims without withholding any page.
        cold.parked.store(true);
        LinkPlaybackTestAccess::setRetryProbe(playback,&cold.probe);
        check(!LinkPlaybackTestAccess::privateSource(playback) &&
              playback.prepare(*project.store,packet,result.frame.audibleMicros) &&
              cold.firstPageClaims.load()==1,
              "the very first owner preparation succeeds and completes real page one once");
        LinkPlaybackTestAccess::setRetryProbe(playback,nullptr);
        const auto* receipt=LinkPlaybackTestAccess::submitted(playback);
        check(receipt && receipt->state()==LinkFirstSlice::State::Waiting &&
              project.session.spec().externalTempoBpm==120 && project.session.clips()==clips &&
              project.session.graph().stats().swaps==oldStats.swaps,
              "successful first preparation nominates privately and leaves the installed 120 owner image");
        auto frame=captured(start+microsForFrames(held),true,140);
        frame.beat=static_cast<double>(held)*120/(60*rate);
        if (authority == RetryAuthority::FreshOversized) {
            constexpr auto tooMany=blockSize+1;
            std::array<double,2*tooMany> oversized{};
            oversized.fill(.875);
            double* output[]{oversized.data(),oversized.data()+tooMany};
            AudioIo invalid;
            invalid.frames=tooMany;invalid.numOut=2;invalid.out64=output;
            const auto rejected=playback.processCaptured(invalid,frame);
            const auto afterInvalid=project.session.graph().stats();
            check(!rejected.valid && std::ranges::all_of(oversized,[](double v){return v==0;}) &&
                  (!receipt || receipt->state()==LinkFirstSlice::State::Waiting) &&
                  afterInvalid.swaps==oldStats.swaps && afterInvalid.historyCarried==oldStats.historyCarried &&
                  project.session.transport().position()==held && heldMidi(),
                  "the oversized first callback transfers no history or MIDI and keeps the held sample");
            if (!reference.session.setExternalTempoAt(*reference.store,140,referenceResult.preparation.boundaryTick))
                throw std::runtime_error("prepare the independent warm 140 control");
            const auto heard=render(playback,buffer,frame);
            const auto control=render(referencePlayback,expected,frame);
            check(heard.valid && control.valid && sameStereo() && heldMidi() && instrument->last.bpm==140 &&
                  project.session.graph().stats().swaps==oldStats.swaps+1 &&
                  (!receipt || receipt->state()==LinkFirstSlice::State::Rendered),
                  "the first valid fresh 140 slice matches signed stereo and transfers the held voice once");
            (void)playback.prepare(*project.store,packet,frame.audibleMicros);
            check(project.session.spec().externalTempoBpm==140,
                  "the owner can settle the exactly rendered 140 clock");
            return;
        }

        frame.tempo=160;
        project.prime();
        reference.prime();
        const auto newer=render(playback,buffer,frame);
        const auto newControl=render(referencePlayback,expected,frame);
        const auto afterNew=project.session.graph().stats();
        check(newer.valid && newControl.valid && newer.preparation && newControl.preparation &&
              newer.preparation.serial!=packet.serial && newer.preparation.generation==packet.generation &&
              newer.preparation.tempo==160 && sameStereo() && heldMidi() && instrument->last.bpm==120 &&
              afterNew.swaps==oldStats.swaps && afterNew.historyCarried==oldStats.historyCarried &&
              receipt && receipt->state()==LinkFirstSlice::State::Rejected,
              "genuine newer 160 before any valid 140 slice preserves the old signed stereo and held note");
        if (!newer.preparation || !newControl.preparation) return;
        if (!playback.prepare(*project.store,newer.preparation,frame.audibleMicros) ||
            !reference.session.setExternalTempoAt(*reference.store,160,newControl.preparation.boundaryTick))
            throw std::runtime_error("prepare the real newer packet against both projects");
        auto next=captured(start+microsForFrames(held+blockSize),true,160);
        next.beat=(static_cast<double>(held)*120+static_cast<double>(blockSize)*160)/(60*rate);
        const auto heard=render(playback,buffer,next);
        const auto control=render(referencePlayback,expected,next);
        check(heard.valid && control.valid && heldMidi() && sameStereo() && instrument->last.bpm==160,
              "the first valid newer slice matches independent signed 160 stereo and held MIDI");
        {
            auto clock=project.session.beginRender();
            const auto freshCut=newer.preparation.boundaryTick;
            check(clock.valid() && clock.bpmAtTick(packet.boundaryTick)==120 &&
                  clock.bpmAtTick(freshCut-1)==120 && clock.bpmAtTick(freshCut)==160 &&
                  clock.sampleAtTick(freshCut)==held,
                  "the newer cut retains the actual physical sample and excludes the unheard 140 edit");
            std::printf("fresh owner, stale cut BPM %.9g, real next cut %lld (expected %lld)\n",
                        clock.bpmAtTick(packet.boundaryTick),static_cast<long long>(clock.sampleAtTick(freshCut)),
                        static_cast<long long>(held));
        }
        return;
    }

    // The real worker finishes page one before reaching this gate on the
    // lookahead page. Every normal owner wait sees the same cold aperture.
    LinkPlaybackTestAccess::setRetryProbe(playback,&cold.probe);
    const auto stamp = result.frame.audibleMicros;
    const bool ready = playback.prepare(*project.store,packet,stamp);
    const auto privateWorker = retrySourceLifetime(LinkPlaybackTestAccess::privateSource(playback));
    const bool retained = !ready && !privateWorker.expired();
    // A busy host can return from the owner timeout before the retained
    // disk worker reaches the test gate. Keep the same candidate parked.
    const bool entered = retained && cold.entered.try_acquire_for(std::chrono::seconds(10));
    cold.resume.release();
    const bool completed = entered && cold.finished.try_acquire_for(std::chrono::seconds(10)) &&
                           !cold.timeLimit.load() && cold.firstPageClaims.load() == 1;
    check(retained && completed,
          "cold owner retains the private worker, which completes page one before the gate on page two");
    if (!retained || !completed) return;
    check(project.session.readDriverClock(after) && before.sample == after.sample &&
          before.revision == after.revision && before.streamedFrames == after.streamedFrames &&
          project.session.graph().currentGraph() == graph && project.session.clips() == clips &&
          project.session.spec().externalTempoBpm == 120 && heldMidi() && project.unchanged(),
          "a cold retry keeps the installed source, position, performed tempo, MIDI and authored Store");

    if (authority == RetryAuthority::WithdrawCold) {
        withdrawToHeardTempo(privateWorker);
        return;
    }
    if (routeOffer) {
        const bool moved = authority == RetryAuthority::OfferChangedRoute;
        const auto beforeOffer = project.session.graph().stats();
        const auto routeTap = [](const RealizedGraph& realized) {
            const auto& edges = realized.planEdges();
            const auto route = std::ranges::find_if(edges,[](const auto& edge) {
                return edge.key.fromTrack == 2 && edge.key.toTrack == 9 && edge.bus == Bus::Main;
            });
            if (route == edges.end()) throw std::runtime_error("find the instrument-to-Main compensation route");
            return realized.graph().compensationFor(route->from,route->to,route->bus);
        };
        const auto oldTap = routeTap(*project.session.graph().current());
        const auto prepares = instrument->prepares;
        const auto retaps = project.session.devices().coalescer().stats().retaps;
        std::error_code mediaError;
        const auto file = media::readFileRevision(project.directory.path()/"source.wav",mediaError);
        check(held == physicalCut && oldTap == 2048 && graph->latencySamples() == 2048 &&
              instrument->pulseCount == 1 && reference.instrument->pulseCount == 1 && heldMidi(),
              "one signed landmark is already buffered on the settled instrument-to-Main route");

        if (moved) {
            instrument->reportLatency(latencyDelta);
            reference.instrument->reportLatency(latencyDelta);
        }
        check(playback.prepare(*project.store,packet,stamp),
              "the already authorized warm Complex worker nominates its actual graph");
        const auto* receipt = LinkPlaybackTestAccess::submitted(playback);
        if (!receipt) throw std::runtime_error("PDC test needs an actual deferred driver receipt");
        const auto* prepared = project.session.graph().currentGraph();
        if (!prepared || prepared == graph) throw std::runtime_error("PDC test needs two physical delay plans");
        const auto newTap = routeTap(*project.session.graph().current());
        check(graph->latencySamples() == 2048 && prepared->latencySamples() == 2048 &&
              newTap == oldTap-(moved ? latencyDelta : 0) &&
              receipt->state() == LinkFirstSlice::State::Waiting &&
              beforeOffer.swaps == project.session.graph().stats().swaps && instrument->prepares == prepares &&
              project.session.devices().coalescer().stats().retaps == retaps && project.unchanged(),
              "the owner keeps equal total PDC and borrowed preparation while constructing the decisive route taps");
        if (!moved && !referencePlayback.prepare(*reference.store,referenceResult.preparation,stamp))
            throw std::runtime_error("prepare the independent same-route tempo control");

        auto actualPulse = std::int64_t{-1}, controlPulse = std::int64_t{-1};
        unsigned actualPulses = 0, controlPulses = 0;
        bool exact = true, firstAccepted = false, audited = true;
        for (auto sample = held; sample <= held+latencyDelta; sample += blockSize) {
            project.prime();
            reference.prime();
            auto frame = captured(start+microsForFrames(sample),true,140);
            frame.beat = static_cast<double>(sample)*120/(60*rate);
            buffer.io.streamTimeSamples = expected.io.streamTimeSamples = sample;
            Audit audit;
            const auto actual = render(playback,buffer,frame);
            const auto control = render(referencePlayback,expected,frame);
            audited = audited && audit.clean();
            exact = exact && actual.valid && control.valid &&
                    std::memcmp(buffer.wide.data(),expected.wide.data(),sizeof(buffer.wide)) == 0;
            if (sample == held)
                firstAccepted = receipt->state() == LinkFirstSlice::State::Rendered;
            for (auto offset = 0; offset < blockSize; ++offset) {
                if (buffer.sample(1,offset) < -.65) {
                    actualPulse = sample+offset;
                    ++actualPulses;
                }
                if (expected.sample(1,offset) < -.65) {
                    controlPulse = sample+offset;
                    ++controlPulses;
                }
            }
        }
        const auto afterOffer = project.session.graph().stats();
        std::printf("Link PDC %s route, total 2048/2048, tap %d/%d, signed pulse %lld/%lld, receipt %d, swaps %lld\n",
                    moved ? "changed" : "same",oldTap,newTap,static_cast<long long>(actualPulse),
                    static_cast<long long>(controlPulse),static_cast<int>(receipt->state()),
                    static_cast<long long>(afterOffer.swaps-beforeOffer.swaps));
        check(controlPulse == held+latencyDelta && controlPulses == 1 && heldMidi() &&
              reference.instrument->ons() == 1 && reference.instrument->offs() == 0 && audited &&
              project.sqlOnCallback == 0 && reference.sqlOnCallback == 0 && project.unchanged() &&
              reference.unchanged() && file && file == media::readFileRevision(project.directory.path()/"source.wav",mediaError),
              "the independent old route delivers one signed pulse on time while both actual notes and the source remain intact");
        check(exact && actualPulses == 1 && actualPulse == controlPulse &&
              firstAccepted == !moved && afterOffer.swaps == beforeOffer.swaps+(moved ? 0 : 1) &&
              (!moved || afterOffer.historyCarried == beforeOffer.historyCarried) && instrument->prepares == prepares,
              moved ? "physical Link refuses changed route timing at equal total PDC and preserves exact old history"
                    : "physical Link elects a matching route once and preserves its exact signed history");
        return;
    }
    if (authority == RetryAuthority::OfferPlays || authority == RetryAuthority::OfferExpires ||
        authority == RetryAuthority::OfferWithdraws || authority == RetryAuthority::OfferRefresh) {
        const auto beforeSwap = project.session.graph().stats();
        check(packet.serial == referenceResult.preparation.serial && packet.adapter != referenceResult.preparation.adapter &&
              !referencePlayback.prepare(*reference.store,packet,stamp),
              "the same numerical serial cannot replay another adapter's packet");
        check(playback.prepare(*project.store,packet,stamp),
              "the actual same-packet retry nominates its warm retained worker");
        const auto* receipt = LinkPlaybackTestAccess::submitted(playback);
        if (!receipt) throw std::runtime_error("the real owner did not nominate the retained worker");
        const auto submitted = project.session.graph().stats();
        check(receipt->state() == LinkFirstSlice::State::Waiting && !privateWorker.expired() &&
              submitted.published == beforeSwap.published+1 && submitted.swaps == beforeSwap.swaps &&
              project.session.clips() == clips && project.session.spec().externalTempoBpm == 120,
              "nomination keeps the old owner image and performs no MIDI/PDC handoff");
        check(!playback.prepare(*project.store,packet,stamp) &&
              project.session.graph().stats().published == submitted.published,
              "repeating the same submitted packet does not publish another graph");
        {
            auto generic = project.session.beginRender();
            check(generic.valid() && generic.generation() == packet.generation &&
                  generic.externalTempoBpm() == 120 && receipt->state() == LinkFirstSlice::State::Waiting,
                  "generic acquisition without a Link offer borrows only the old timing");
        }
        auto frame = captured(start+microsForFrames(held),true,140);
        frame.beat = static_cast<double>(held)*120/(60*rate);
        if (authority == RetryAuthority::OfferRefresh) {
            check(renameRetryTrack(project) && renameRetryTrack(reference) &&
                  receipt->state() == LinkFirstSlice::State::Rejected &&
                  !playback.prepare(*project.store,packet,stamp),
                  "ordinary owner refresh withdraws before the driver sees its receipt");
            project.prime();
            reference.prime();
            const auto actual = render(playback,buffer,frame);
            const auto control = render(referencePlayback,expected,frame);
            check(actual.valid && control.valid && sameStereo() && heldMidi() &&
                  instrument->last.bpm == 120 && actual.preparation && actual.preparation.serial != packet.serial &&
                  actual.preparation.tempo == packet.tempo,
                  "the next same-intent capture reoffers immediately on the refreshed audible base");
            (void)project.session.graph().collect();
            check(privateWorker.expired(),"a newer physical announcement permits the retired worker to be collected");
            return;
        }
        if (authority == RetryAuthority::OfferPlays) {
            constexpr auto limit = blockSize+1;
            std::array<double,2*limit> oversized{};
            oversized.fill(.875);
            double* outputs[]{oversized.data(),oversized.data()+limit};
            AudioIo wrong;
            wrong.frames=limit;wrong.numOut=2;wrong.out64=outputs;
            const auto refused = playback.processCaptured(wrong,frame);
            check(!refused.valid && std::ranges::all_of(oversized,[](double v){return v==0;}) &&
                  receipt->state() == LinkFirstSlice::State::Waiting &&
                  project.session.graph().stats().swaps == beforeSwap.swaps &&
                  project.session.transport().position() == held && heldMidi(),
                  "a real over-grant callback keeps the nomination waiting and the held note exact");
            frame.capturedMicros = packet.capturedMicros+maximumLinkPreparationAge;
            if (!referencePlayback.prepare(*reference.store,referenceResult.preparation,stamp))
                throw std::runtime_error("warm independent 140 control");
            Audit audit;
            const auto accepted = render(playback,buffer,frame);
            const auto control = render(referencePlayback,expected,frame);
            check(accepted.valid && control.valid && !accepted.preparation && sameStereo() &&
                  instrument->last.bpm == 140 && heldMidi() && audit.clean() &&
                  receipt->state() == LinkFirstSlice::State::Rendered &&
                  project.session.graph().stats().swaps == beforeSwap.swaps+1,
                  "at the exact expiry limit a valid first physical slice elects and acknowledges once");
            check(project.session.spec().externalTempoBpm == 120 &&
                  !playback.prepare(*project.store,packet,frame.capturedMicros.value()) &&
                  project.session.spec().externalTempoBpm == 140 &&
                  sameRetrySource(privateWorker,retrySourceLifetime(project.session.clips())),
                  "owner reconciliation finally promotes the exact rendered source and refuses replay");
            return;
        }
        if (authority == RetryAuthority::OfferExpires)
            frame.capturedMicros = packet.capturedMicros+maximumLinkPreparationAge+1;
        else frame.tempo = 120;
        project.prime();
        reference.prime();
        Audit audit;
        const auto actual = render(playback,buffer,frame);
        const auto control = render(referencePlayback,expected,frame);
        const auto afterSelection = project.session.graph().stats();
        check(actual.valid && control.valid && sameStereo() && heldMidi() && audit.clean() &&
              instrument->last.bpm == 120 && afterSelection.swaps == beforeSwap.swaps &&
              afterSelection.historyCarried == beforeSwap.historyCarried &&
              receipt->state() == LinkFirstSlice::State::Rejected,
              "rejected capture renders exact 120 stereo and MIDI with no graph or PDC handoff");
        if (authority == RetryAuthority::OfferWithdraws)
            check(!actual.preparation,"return to the heard tempo revokes the nomination without a new packet");
        else
            check(actual.preparation && actual.preparation.serial != packet.serial &&
                  actual.preparation.generation == packet.generation && actual.preparation.tempo == 140,
                  "one microsecond beyond age issues a fresh request from the old audible generation");
        check(!playback.prepare(*project.store,packet,frame.capturedMicros.value_or(frame.audibleMicros)) &&
              project.session.spec().externalTempoBpm == 120 && project.session.graph().currentGraph() == graph,
              "the owner restores the exact old publication without replaying or promoting the candidate");
        return;
    }

    if (authority == RetryAuthority::LateSerial) {
        const auto oldPublished = project.session.graph().stats().published;
        const auto oldSwaps = project.session.graph().stats().swaps;
        const auto oldPrepares = instrument->prepares;
        const auto& initialBinding = project.session.devices().rebuildSpec();
        const auto* oldTiming = initialBinding.transportState.get();
        const auto oldAudio = initialBinding.sourcesFor(1);
        const auto oldMidi = initialBinding.sourcesFor(2);
        const auto peerAt = [&](std::int64_t position) {
            auto frame = captured(start+microsForFrames(position),true,160);
            frame.beat = (static_cast<double>(held)*120+static_cast<double>(position-held)*160)/(60*rate);
            return frame;
        };
        project.prime();
        reference.prime();

        bool visited = false, oldGraphStillSelected = false;
        LinkPlayback::Result newest, newestReference;
        project.session.setSourcesFor([&](std::int64_t track) -> std::vector<Node*> {
            if (track != 1 || visited) return {};
            visited = true;
            oldGraphStillSelected = project.session.graph().currentGraph() == graph &&
                project.session.graph().stats().published == oldPublished && !privateWorker.expired() &&
                project.session.transport().position() == held;
            // Normal realization asks for the source after the retained worker's prime.
            std::thread driverCallback([&] {
                const auto frame = peerAt(held);
                newest = render(playback,buffer,frame);
                newestReference = render(referencePlayback,expected,frame);
            });
            driverCallback.join();
            return {};
        });
        const bool submitted = playback.prepare(*project.store,packet,stamp);
        const auto rejection = project.session.error();
        project.session.setSourcesFor({});
        LinkPlaybackTestAccess::setRetryProbe(playback,nullptr);
        check(visited && oldGraphStillSelected && cold.firstPageClaims.load() == 1,
              "the warm retained worker reaches normal candidate realization under the old 120 graph");
        const auto now = held+blockSize;
        check(newest.valid && newestReference.valid && packet.serial == 3 && newest.preparation.serial == 4 &&
              newest.preparation.tempo == 160 && newestReference.preparation.tempo == 160 &&
              sameStereo() && heldMidi() && project.session.transport().position() == now &&
              project.session.transport().revision() == before.revision,
              "actual capture produces serial four while old signed stereo and held MIDI still play");
        check(!submitted && rejection == "external tempo preparation became stale",
              "the late superseded retained candidate refuses before exchange");
        const auto& activeBinding = project.session.devices().rebuildSpec();
        check(project.session.spec().externalTempoBpm == 120 && project.session.graph().currentGraph() == graph &&
              project.session.graph().stats().published == oldPublished && project.session.clips() == clips &&
              activeBinding.transportState.get() == oldTiming && activeBinding.sourcesFor(1) == oldAudio &&
              activeBinding.sourcesFor(2) == oldMidi && instrument->prepares == oldPrepares &&
              privateWorker.expired() && project.unchanged(),
              "late refusal preserves audio and MIDI sources, graph, Store and prepared instrument");
        if (!newest.preparation || !newestReference.preparation) return;

        bool oldAudible = true;
        const auto auditionEnd = held+2048+2*blockSize;
        for (auto sample = now; sample < auditionEnd; sample += blockSize) {
            project.prime();
            reference.prime();
            const auto frame = peerAt(sample);
            const auto actual = render(playback,buffer,frame);
            const auto control = render(referencePlayback,expected,frame);
            oldAudible = oldAudible && actual.valid && control.valid && sameStereo() && heldMidi() &&
                         instrument->last.bpm == 120 && project.session.graph().stats().swaps == oldSwaps;
        }
        check(oldAudible && project.session.transport().position() == auditionEnd,
              "exact old stereo and MIDI continue past the stale edit's compensated aperture");

        const auto wallTime = peerAt(auditionEnd).audibleMicros;
        const bool actual160 = playback.prepare(*project.store,newest.preparation,wallTime);
        const bool control160 = referencePlayback.prepare(*reference.store,newestReference.preparation,wallTime);
        const auto* nominated160 = LinkPlaybackTestAccess::submitted(playback);
        check(actual160 && control160 && project.session.spec().externalTempoBpm == 120 &&
              nominated160 && nominated160->state() == LinkFirstSlice::State::Waiting && heldMidi(),
              "the newer genuine 160 prepares privately from the still-current live position");
        if (!actual160 || !control160) return;
        project.prime();
        reference.prime();
        const auto rendered = render(playback,buffer,peerAt(auditionEnd));
        const auto renderedReference = render(referencePlayback,expected,peerAt(auditionEnd));
        check(rendered.valid && renderedReference.valid && sameStereo() && heldMidi() &&
              instrument->last.bpm == 160 && nominated160 && nominated160->state() == LinkFirstSlice::State::Rendered,
              "the first 160 callback matches exact reference signed stereo and the original voice");
        (void)playback.prepare(*project.store,newest.preparation,wallTime);
        const auto cut = newest.preparation.boundaryTick;
        {
            auto view = project.session.beginRender();
            const auto staleBpm = view.bpmAtTick(packet.boundaryTick);
            const auto priorBpm = view.bpmAtTick(cut-1);
            const auto newBpm = view.bpmAtTick(cut);
            const auto cutSample = view.sampleAtTick(cut);
            check(view.valid() && packet.boundaryTick < cut && staleBpm == 120 &&
                  priorBpm == 120 && newBpm == 160 && cutSample == held &&
                  project.session.spec().externalTempoBpm == 160 && project.session.clips()->underrunSamples() == 0,
                  "the 160 prefix excludes the stale 140 shift and retains its physical cut");
            std::printf("late Link %llu -> %llu, stale exchange %s, claims %u, old stereo %d, "
                        "stale cut BPM %.9g, before 160 BPM %.9g, true cut %lld (expected %lld)\n",
                        static_cast<unsigned long long>(packet.serial),
                        static_cast<unsigned long long>(newest.preparation.serial),submitted ? "accepted" : "refused",
                        cold.firstPageClaims.load(),oldAudible,staleBpm,priorBpm,
                        static_cast<long long>(cutSample),static_cast<long long>(held));
        }
        return;
    }
    if (authority == RetryAuthority::LateStore) {
        const auto oldPublished = project.session.graph().stats().published;
        const auto oldPrepares = instrument->prepares;
        auto& db = project.store->db();
        const auto oldChanges = sqlite3_total_changes64(db.getHandle());
        const auto oldVersion = db.execAndGet("PRAGMA data_version").getInt64();
        const auto path = media::pathUtf8(project.directory.path()/"song.adi");
        SQLite::Database writer(path, SQLite::OPEN_READWRITE);
        bool wroteDuringRealization = false, oldGraphSelected = false;
        project.session.setSourcesFor([&](std::int64_t track) -> std::vector<Node*> {
            if (track != 1 || wroteDuringRealization) return {};
            oldGraphSelected = project.session.graph().currentGraph() == graph &&
                               project.session.graph().stats().published == oldPublished &&
                               !privateWorker.expired();
            writer.exec("UPDATE tracks SET name='Independent Link author' WHERE id=1");
            wroteDuringRealization = true;
            return {};
        });
        const bool submitted = playback.prepare(*project.store,packet,stamp);
        const auto rejection = project.session.error();
        project.session.setSourcesFor({});
        LinkPlaybackTestAccess::setRetryProbe(playback,nullptr);
        check(wroteDuringRealization && oldGraphSelected && cold.firstPageClaims.load() == 1 &&
              sqlite3_total_changes64(db.getHandle()) == oldChanges &&
              db.execAndGet("PRAGMA data_version").getInt64() != oldVersion &&
              db.execAndGet("SELECT name FROM tracks WHERE id=1").getString() ==
                  std::string_view("Independent Link author"),
              "an independent durable Store writer changes the warm retained generation during realization");
        check(!submitted && rejection == "authored Arrangement changed while preparing an external tempo" &&
              project.session.spec().externalTempoBpm == 120 && project.session.graph().currentGraph() == graph &&
              project.session.graph().stats().published == oldPublished && project.session.clips() == clips &&
              privateWorker.expired() && instrument->prepares == oldPrepares,
              "the late authored write refuses the old draft and preserves the installed source and DSP");
        auto frame = captured(start+microsForFrames(held),true,140);
        frame.beat = static_cast<double>(held)*120/(60*rate);
        project.prime();
        reference.prime();
        const auto actual = render(playback,buffer,frame);
        const auto control = render(referencePlayback,expected,frame);
        check(actual.valid && control.valid && actual.preparation.serial == packet.serial &&
              sameStereo() && heldMidi() && instrument->last.bpm == 120,
              "the unchanged Link serial and installed exact stereo/MIDI survive the Store cancellation");
        const bool refreshed = project.session.refresh(*project.store);
        const bool admitted = refreshed && playback.prepare(*project.store,packet,frame.audibleMicros);
        const bool refAdmitted = referencePlayback.prepare(*reference.store,referenceResult.preparation,frame.audibleMicros);
        check(refreshed && admitted && refAdmitted &&
              project.session.spec().externalTempoBpm == 140 && privateWorker.expired(),
              "normal authored refresh makes the unchanged packet eligible on a fresh worker");
        if (admitted && refAdmitted) {
            const auto now = held+blockSize;
            frame = captured(start+microsForFrames(now),true,140);
            frame.beat = (static_cast<double>(change)*120+static_cast<double>(now-change)*140)/(60*rate);
            const auto rendered = render(playback,buffer,frame);
            const auto renderedReference = render(referencePlayback,expected,frame);
            check(rendered.valid && renderedReference.valid && sameStereo() && heldMidi(),
                  "the ordinary fresh 140 admission exactly matches independently prepared stereo and MIDI");
        }
        std::printf("late Store exchange %s, old private generation expired %d, requalified %d\n",
                    submitted ? "accepted" : "refused",privateWorker.expired(),admitted);
        return;
    }

    const auto wantedTempo = authority == RetryAuthority::Superseded ? 160. : 140.;
    auto nextPacket = packet;
    auto nextReferencePacket = referenceResult.preparation;
    auto ownerTime = stamp;
    auto pcmSample = held;
    std::int64_t boundary = change;
    const auto replacedBacking = authority == RetryAuthority::Rewrite || authority == RetryAuthority::Replace;
    if (authority != RetryAuthority::Same) {
        if (authority == RetryAuthority::Store)
            check(renameRetryTrack(project) && renameRetryTrack(reference),
                  "the ordinary journal and Session refresh apply the authored change");
        if (authority == RetryAuthority::Format) {
            const auto width = blockSize * 2;
            check(driver.changeBlockSize(rate,width,width).opened &&
                  referenceDriver.changeBlockSize(rate,width,width).opened &&
                  project.session.deviceFormatReady(rate,width),
                  "the ordinary DeviceCore accepts a wider grant while the private worker is cached");
        }
        if (replacedBacking)
            check(changeRetryWav(project,authority == RetryAuthority::Replace),
                  "the direct WAV changes with the original byte count, mtime and saved Store");
        if (authority == RetryAuthority::Expired) {
            check(!playback.prepare(*project.store,packet,packet.capturedMicros+2000001) &&
                  privateWorker.expired() && cold.firstPageClaims.load() == 1,
                  "expired owner packet destroys the private worker without new source work");
        }
        const auto oldTempo = authority == RetryAuthority::Expired ? 120. : wantedTempo;
        auto frame = captured(start+microsForFrames(held),true,oldTempo);
        frame.beat = static_cast<double>(held)*120/(60*rate);
        project.prime();
        reference.prime();
        const auto next = render(playback,buffer,frame);
        const auto nextReference = render(referencePlayback,expected,frame);
        check(next.valid && nextReference.valid && sameStereo() && heldMidi() &&
              project.session.spec().externalTempoBpm == 120,
              "the next physical callback still matches the old signed stereo and held MIDI");
        if (authority == RetryAuthority::Expired) return;
        if (!next.preparation || !nextReference.preparation)
            throw std::runtime_error("capture the next admissible Link retry packet");
        nextPacket = next.preparation;
        nextReferencePacket = nextReference.preparation;
        ownerTime = frame.audibleMicros;
        pcmSample += blockSize;
        if (authority == RetryAuthority::Superseded) {
            boundary = held;
            check(nextPacket.serial != packet.serial && nextPacket.tempo == 160 &&
                  !playback.prepare(*project.store,packet,ownerTime) &&
                  privateWorker.expired() && cold.firstPageClaims.load() == 1,
                  "actual newer Link capture discards the old 140 draft before fresh 160 work");
        } else {
            check(nextPacket.serial == packet.serial,
                  "the same still-valid Link serial is offered after independent authority changed");
        }
        if (replacedBacking && !changeRetryWav(reference,authority == RetryAuthority::Replace))
            throw std::runtime_error("change the independent direct-WAV control");
    }

    const auto admitBacking = [&](LinkPlayback& adapter, const Store& store,
                                  const LinkPlayback::Preparation& candidate) {
        if (adapter.prepare(store,candidate,ownerTime)) return true;
        // The new file can still be cold after one owner deadline on a busy
        // machine. Continue only with the same authorized private source.
        return replacedBacking && LinkPlaybackTestAccess::privateSource(adapter) &&
            adapter.prepare(store,candidate,ownerTime);
    };
    const bool admitted = admitBacking(playback,*project.store,nextPacket);
    LinkPlaybackTestAccess::setRetryProbe(playback,nullptr);
    if (!admitted || !admitBacking(referencePlayback,*reference.store,nextReferencePacket))
        throw std::runtime_error("admit the Link retry and its independent reference");
    auto frame = captured(start+microsForFrames(pcmSample),true,wantedTempo);
    frame.beat = (static_cast<double>(boundary)*120+static_cast<double>(pcmSample-boundary)*wantedTempo)/(60*rate);
    const auto rendered = render(playback,buffer,frame);
    const auto renderedReference = render(referencePlayback,expected,frame);
    if (LinkPlaybackTestAccess::submitted(playback))
        (void)playback.prepare(*project.store,nextPacket,ownerTime);
    const auto adoptedWorker = retrySourceLifetime(project.session.clips());
    if (authority == RetryAuthority::Same) {
        check(admitted && sameRetrySource(privateWorker,adoptedWorker) && cold.firstPageClaims.load() == 1,
              "the identical packet adopts its original source worker without reclaiming the completed page");
    } else {
        check(admitted && !sameRetrySource(privateWorker,adoptedWorker) && privateWorker.expired() &&
              cold.firstPageClaims.load() == 2,
              "invalidation disposes the old worker and fresh preparation completes page one on a new worker");
    }
    check(rendered.valid && renderedReference.valid && sameStereo() && heldMidi() &&
          (!replacedBacking || (buffer.sample(0,0) > .5 && buffer.sample(1,0) < -.35)) &&
          project.session.spec().externalTempoBpm == wantedTempo && project.session.clips()->underrunSamples() == 0,
          "first physical adoption matches independent signed stereo, selected backing and uninterrupted MIDI");

    if (authority == RetryAuthority::Same) {
        project.session.prepare(rate,blockSize*2);
        project.prime();
        frame = captured(start+microsForFrames(pcmSample+blockSize),true,wantedTempo);
        frame.beat = (static_cast<double>(boundary)*120+
                      static_cast<double>(pcmSample+blockSize-boundary)*wantedTempo)/(60*rate);
        const auto later = render(playback,buffer,frame);
        (void)project.session.graph().collect();
        check(later.valid && project.session.deviceFormatReady(rate,blockSize*2) && adoptedWorker.expired() && heldMidi(),
              "later normal graph adoption and collection releases the used worker with its Link owner still live");
    }
}

enum class HeldRawLinkBacking { Resident, RetainedPages, StreamingPages, ColdStreamingPages, RewrittenStreamingPages };
enum class HeldRawLinkMutation { None, BeforePreparation, DuringRealization };

struct StreamingRawPageGate {
    explicit StreamingRawPageGate(std::int64_t targetPage) : page(targetPage) {}
    const std::int64_t page;
    std::binary_semaphore entered{0}, resume{0}, filled{0};
    std::atomic<bool> parked{false}, released{false}, timeout{false};
    bool fresh = false, signaled = false; // worker only
    ClipPlayback::RequestSnapshotProbeForTest probe{
        this,
        [](void* raw,std::int64_t first) noexcept {
            auto& self = *static_cast<StreamingRawPageGate*>(raw);
            self.fresh = self.released.load() && first==self.page-1;
        },
        [](void* raw) noexcept {
            auto& self = *static_cast<StreamingRawPageGate*>(raw);
            if (self.fresh && !self.signaled) {
                self.signaled = true;
                self.filled.release();
            }
        },
        [](void* raw,std::int64_t,std::int64_t requested) noexcept {
            auto& self = *static_cast<StreamingRawPageGate*>(raw);
            if (requested != self.page || self.parked.exchange(true)) return;
            self.entered.release();
            if (!self.resume.try_acquire_for(std::chrono::seconds(10))) self.timeout.store(true);
        }
    };
    void release() noexcept {
        if (!released.exchange(true)) resume.release();
    }
};

void mixedActiveNativeLink(bool queueStop,HeldRawLinkBacking backing,
                           HeldRawLinkMutation mutation = HeldRawLinkMutation::None,std::int64_t savedStart = 0) {
    constexpr std::int64_t pageFrames=8192;
    constexpr std::int64_t oldQuarter=24000, anchor=28000000, track=3, clipId=17, scene=10;
    const bool paged=backing!=HeldRawLinkBacking::Resident;
    const bool cold=backing==HeldRawLinkBacking::ColdStreamingPages;
    const bool rewrite=backing==HeldRawLinkBacking::RewrittenStreamingPages;
    const bool streaming=cold || rewrite || backing==HeldRawLinkBacking::StreamingPages;
    const auto rawFrames=streaming ? heldRawFrames*2 : heldRawFrames;
    // A nonzero saved Start can prime page 2. Use the next real cold
    // successor for the held or rewritten page controls in that geometry.
    const auto successorPage=savedStart>0 && (cold || rewrite) ? 3 : 2;
    const auto seamPage=streaming ? successorPage : 1;
    const auto seam=seamPage*pageFrames;
    const auto change=188*blockSize+(streaming ? pageFrames : 0);
    const auto held=change+blockSize;
    const auto launch=paged ? held-seam+savedStart+blockSize/2 : 144*blockSize;
    const Content material{.loop=std::nullopt,.warpMode="complex",.signedRetrySource=true,
                           .mixedRawSlot=true,.mixedRawPaged=paged,.mixedHeldRawFrames=rawFrames,
                           .mixedHeldRawStart=savedStart};
    const bool edit=mutation!=HeldRawLinkMutation::None;
    const bool refuse=queueStop || edit;
    StreamingRawPageGate gate{seamPage};
    Project actual(Precision::Float64,120,material), reference(Precision::Float64,120,material);
    struct ResumeWorker {
        StreamingRawPageGate& gate;
        ~ResumeWorker() { gate.release(); }
    } resumeWorker{gate};
    LaunchPagedAudio* parkedReader = nullptr;
    if (!actual.rawProbe || !reference.rawProbe || !actual.warpProbe || !reference.warpProbe)
        throw std::runtime_error("open the real signed stereo track probes");
    auto link=participant(), referenceLink=participant();
    LinkPlayback playback(actual.session,*link), control(reference.session,*referenceLink);
    Buffer output(Precision::Float64), expected(Precision::Float64);
    const auto capturedAt=[&](std::int64_t sample,double bpm) {
        auto frame=captured(anchor+microsForFrames(sample),true,bpm);
        const auto early=bpm==120. ? sample : std::min(change,sample);
        frame.beat=(static_cast<double>(early)*120. + static_cast<double>(sample-early)*bpm)/(60.*rate);
        return frame;
    };
    const Audit audit;
    const auto renderPair=[&](std::int64_t sample,double bpm,std::int32_t width=blockSize,double referenceBpm=120.) {
        actual.prime();
        reference.prime();
        actual.rawProbe->pcm={};
        reference.rawProbe->pcm={};
        actual.warpProbe->pcm={};
        reference.warpProbe->pcm={};
        output.io.frames=expected.io.frames=width;
        output.io.streamTimeSamples=expected.io.streamTimeSamples=sample;
        const auto result=render(playback,output,capturedAt(sample,bpm));
        const auto old=render(control,expected,capturedAt(sample,referenceBpm));
        // Preparing a new performed clock can report Waiting while the old
        // clock still renders and advances this entire physical callback.
        if (!result.valid || !old.valid || result.stopped || old.stopped ||
            actual.session.transport().position()!=sample+width || reference.session.transport().position()!=sample+width) {
            std::printf("active Link render: sample %lld width %d, valid %d/%d, position %lld/%lld\n",
                        static_cast<long long>(sample),width,result.valid,old.valid,
                        static_cast<long long>(actual.session.transport().position()),
                        static_cast<long long>(reference.session.transport().position()));
            throw std::runtime_error("render the two exact rolling physical callbacks");
        }
        return result;
    };
    const auto post=[&](Project& project,LaunchRequestKind kind) {
        const auto incarnation=project.session.launchIncarnation();
        const auto start=kind==LaunchRequestKind::SlotPress;
        const std::array actions{LaunchRequest{kind,track,start ? std::optional{scene} : std::nullopt,
            start ? std::optional{clipId} : std::nullopt,incarnation}};
        if (!incarnation || !project.session.postLaunchGesture(actions))
            throw std::runtime_error("post the real saved Trigger or explicit Stop Track");
    };
    const auto status=[&](const Project& project,LaunchStatusHeader* completed = nullptr) {
        std::array<LaunchTrackStatus,4> rows{};
        LaunchStatusHeader header;
        if (!project.session.readLaunchStatus(rows,header) || header.trackCount>rows.size())
            throw std::runtime_error("sample completed Session status");
        const auto visible=std::span(rows).first(header.trackCount);
        const auto found=std::ranges::find(visible,track,&LaunchTrackStatus::track);
        if (found==visible.end()) throw std::runtime_error("find the actual paged track in completed status");
        if (completed) *completed=header;
        return *found;
    };
    const auto hasSignedWarp=[](const Project& project) {
        const auto& pcm=project.warpProbe->pcm;
        return pcm[0][0]>.2 && pcm[1][0]<-.2 &&
            std::ranges::any_of(pcm[0],[&](double value) { return value!=pcm[0][0]; }) &&
            std::ranges::any_of(pcm[1],[&](double value) { return value!=pcm[1][0]; });
    };
    const auto pairedRaw=[&](std::int64_t sample,std::int64_t onset,std::int64_t end) {
        const auto& heard=actual.rawProbe->pcm;
        if (heard!=reference.rawProbe->pcm) return false;
        for (std::int32_t frame=0; frame<blockSize; ++frame) {
            const auto physical=sample+frame;
            for (std::size_t channel=0; channel<heard.size(); ++channel) {
                const double wanted=physical<onset || physical>=end ? 0. :
                    heldLinkRawSample(static_cast<std::size_t>(savedStart+physical-onset),channel);
                if (heard[channel][static_cast<std::size_t>(frame)]!=wanted) return false;
            }
        }
        return true;
    };

    std::int64_t rawOnset=-1;
    const auto observeOnset=[&](std::int64_t sample) {
        for (std::int32_t frame=0; rawOnset<0 && frame<blockSize; ++frame) {
            const auto index=static_cast<std::size_t>(frame);
            if (reference.rawProbe->pcm[0][index]<-.5 && reference.rawProbe->pcm[1][index]>.5)
                rawOnset=sample+frame;
        }
    };
    LinkPlayback::Result heard;
    for (std::int64_t sample=0; sample<=change;) {
        if (sample==launch) {
            post(actual,LaunchRequestKind::SlotPress);
            post(reference,LaunchRequestKind::SlotPress);
        }
        if (queueStop && sample==change-2*blockSize) {
            post(actual,LaunchRequestKind::StopTrack);
            post(reference,LaunchRequestKind::StopTrack);
        }
        const auto boundary=blockSize-static_cast<std::int32_t>(sample%blockSize);
        const auto width=sample<launch ? static_cast<std::int32_t>(std::min<std::int64_t>(boundary,launch-sample)) : boundary;
        heard=renderPair(sample,sample<change ? 120. : 140.,width);
        if (sample==0 && (cold || rewrite)) {
            const auto initialBank=TimedSceneOverlayTestAccess::adoptedBank(actual.session);
            const auto* initialRaw=initialBank ? initialBank->clip(clipId) : nullptr;
            parkedReader=initialRaw ? initialRaw->pageReader() : nullptr;
            if (!parkedReader) throw std::runtime_error("find the opened streaming raw pager");
            parkedReader->setRequestSnapshotProbeForTest(&gate.probe);
        }
        observeOnset(sample);
        sample+=width;
    }
    if (parkedReader && !gate.entered.try_acquire_for(std::chrono::seconds(3)))
        throw std::runtime_error("park the old shared reader before its real successor-page claim");
    const auto packet=heard.preparation;
    LaunchStatusHeader actualBefore, referenceBefore;
    const auto before=status(actual,&actualBefore), oldRun=status(reference,&referenceBefore);
    const auto bank=TimedSceneOverlayTestAccess::adoptedBank(actual.session);
    const auto source=TimedSceneOverlayTestAccess::adoptedLaunchSource(actual.session);
    const auto slots=bank ? bank->view().slots : std::span<const LaunchSlot>{};
    const auto* raw=bank ? bank->clip(clipId) : nullptr;
    const auto* reader=raw ? raw->pageReader() : nullptr;
    const auto extent=static_cast<std::int64_t>(rawFrames);
    const auto playable=extent-savedStart;
    const bool pageShape=!paged || (reader && reader->nativeRawEnd(clipId)==extent &&
        reader->hasPreparedNativeRawRevision(clipId) &&
        reader->allPhysicalPhasesPrimed(clipId)==!streaming && reader->retainsRange(clipId,0,extent)==!streaming);
    const bool crossPage=!paged || (rawOnset==launch && (savedStart+held-rawOnset)/pageFrames !=
        (savedStart+held-rawOnset+blockSize-1)/pageFrames);
    const auto* graph=actual.session.graph().currentGraph();
    const auto latency=graph ? graph->latencySamples() : -1;
    const auto* oldClips=actual.session.clips();
    const auto* adopted=TimedSceneOverlayTestAccess::adoptedTiming(actual.session);
    const auto swaps=actual.session.graph().stats().swaps;
    const auto remain=playable-(held-launch);
    const bool rawAtOldAge=rawOnset>=0 && pairedRaw(change,rawOnset,rawOnset+playable);
    if (!packet || packet.tempo!=140 || packet.captureClock!=LinkPlayback::CaptureClock::Supplied ||
        !source || !launchFilesCurrent(*source) || slots.size()!=1 || !slots.front().nativePcmClock ||
        slots.front().physicalStartFrame!=savedStart || slots.front().physicalLoopEndFrame!=0 || slots.front().fade ||
        slots.front().physicalFrames!=playable || !crossPage ||
        !raw || raw->usesPages()!=paged || raw->frames()!=rawFrames || latency!=2048 || raw->followsTempo() ||
        raw->latencySamples()!=0 || raw->legacyAperture() || !(paged ? pageShape : raw->hasDirectPcm()) ||
        before.clip!=clipId || oldRun.clip!=clipId || !before.run || !oldRun.run || before.remainingSamples!=remain ||
        oldRun.remainingSamples!=remain || rawOnset<launch || rawOnset>launch+latency ||
        !hasSignedWarp(actual) || !hasSignedWarp(reference) || !rawAtOldAge) {
        std::printf("active native Link setup: mode %s, packet %d, waiting %d, slots %zu, status tracks %zu/%zu, run %llu/%llu, "
                    "remainder %lld/%lld expected %lld, latency %d, raw onset %lld, signed raw %d, signed Warp %d/%d\n",
                    paged ? "paged" : "resident",static_cast<bool>(packet),heard.waiting,slots.size(),
                    actualBefore.trackCount,referenceBefore.trackCount,
                    static_cast<unsigned long long>(before.run),static_cast<unsigned long long>(oldRun.run),
                    static_cast<long long>(before.remainingSamples),static_cast<long long>(oldRun.remainingSamples),
                    static_cast<long long>(remain),latency,static_cast<long long>(rawOnset),rawAtOldAge,
                    hasSignedWarp(actual),hasSignedWarp(reference));
        throw std::runtime_error("establish the exact active raw source and independent audible signed Complex Arrangement");
    }
    check(before.queued==oldRun.queued && (queueStop ? before.queued.action==LaunchQueuedAction::Stop &&
          before.queued.tick==ppq : before.queued.action==LaunchQueuedAction::None),
          "the old clock admits the bounded Stop before candidate preparation");
    auto* const instrument=actual.instrument;
    const auto note=instrument->active;
    const auto heldMidi=[&] {
        return note && actual.instrument==instrument && actual.instances==1 && instrument->active==note &&
               instrument->ons()==1 && instrument->offs()==0;
    };
    const auto published=actual.session.graph().stats().published;
    auto changedWav=false;
    const auto replaceWav=[&] {
        if (changedWav) return;
        if (!launchFilesCurrent(*source) || actual.session.graph().currentGraph()!=graph ||
            actual.session.graph().stats().published!=published)
            throw std::runtime_error("replace the opened paged WAV while the old graph still owns the run");
        std::vector<float> opposite(rawFrames*2);
        for (std::size_t frame=0; frame<rawFrames; ++frame)
            for (std::size_t channel=0; channel<2; ++channel)
                opposite[frame*2+channel]=-heldLinkRawSample(frame,channel);
#if defined(_WIN32)
        constexpr bool replaceIdentity=false; // the open CRT reader denies deletion
#else
        constexpr bool replaceIdentity=true;
#endif
        changedWav=reviseLinkFixtureWav(actual,actual.directory.path()/"slot.wav",opposite,replaceIdentity);
        if (!changedWav || launchFilesCurrent(*source))
            throw std::runtime_error("observe changed raw WAV backing with the saved Store and mtime intact");
    };
    if (mutation==HeldRawLinkMutation::BeforePreparation) replaceWav();
    if (mutation==HeldRawLinkMutation::DuringRealization)
        actual.session.setSourcesFor([&](std::int64_t routedTrack) -> std::vector<Node*> {
            if (routedTrack==1) replaceWav();
            return {};
        });
    auto prepared=playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
    if (!prepared && LinkPlaybackTestAccess::privateSource(playback))
        prepared=playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
    if (mutation==HeldRawLinkMutation::DuringRealization) actual.session.setSourcesFor({});
    const auto* receipt=LinkPlaybackTestAccess::submitted(playback);
    if (edit) {
        check(changedWav && !prepared && !receipt && !LinkPlaybackTestAccess::privateSource(playback) &&
              actual.session.graph().stats().published==published && actual.session.graph().currentGraph()==graph &&
              actual.session.error()=="external tempo source authority changed while preparing playback",
              "the active native pager with changed backing refuses before private publication");
    }
    const auto oldGraphStillInstalled=[&] {
        return actual.session.spec().externalTempoBpm==120 && actual.session.clips()==oldClips &&
            TimedSceneOverlayTestAccess::adoptedTiming(actual.session)==adopted && actual.session.graph().stats().swaps==swaps;
    };
    const bool privateBefore=prepared && receipt && receipt->state()==LinkFirstSlice::State::Waiting &&
        oldGraphStillInstalled();
    if (refuse) {
        check(privateBefore || (!prepared && !receipt && oldGraphStillInstalled()),
              "a 140 offer stays private or is refused before touching the installed run");
    } else {
        check(privateBefore,"the prepared active bank waits for the private Link physical slice");
    }

    if (parkedReader) {
        const auto revisedPage=seam;
        // The C stream can buffer a prefix from its last read. Preserve
        // those samples and independently observe edited bytes past it.
        const auto revisedFrame=revisedPage+2048;
        const auto oldMissing=reader->underrunSamples();
        if (rewrite) {
            // This write is after the final owner guard, with the actual page
            // worker held before it can seek/read the successor page.
            std::vector<float> opposite(rawFrames*2);
            for (std::size_t frame=0; frame<rawFrames; ++frame)
                for (std::size_t channel=0; channel<2; ++channel)
                    opposite[frame*2+channel]=(frame<static_cast<std::size_t>(revisedFrame) ? 1.f : -1.f) *
                        heldLinkRawSample(frame,channel);
            changedWav=reviseLinkFixtureWav(actual,actual.directory.path()/"slot.wav",opposite,false);
            if (!changedWav || launchFilesCurrent(*source))
                throw std::runtime_error("rewrite the open native WAV in place and restore its mtime");
            gate.release();
            if (!gate.filled.try_acquire_for(std::chrono::seconds(3)))
                throw std::runtime_error("complete the successor fill under modified backing");
        }
        const auto first=renderPair(held,140.);
        const auto after=status(actual), oldAfter=status(reference);
        const auto rawWindow=[&] {
            for (std::size_t frame=0; frame<blockSize; ++frame) {
                const auto physical=static_cast<std::size_t>(savedStart+held-rawOnset)+frame;
                for (std::size_t channel=0; channel<2; ++channel) {
                    const auto sample=heldLinkRawSample(physical,channel);
                    const auto wanted=rewrite || static_cast<std::int64_t>(physical)<revisedPage ? sample : 0.f;
                    if (actual.rawProbe->pcm[channel][frame]!=wanted ||
                        reference.rawProbe->pcm[channel][frame]!=sample) return false;
                }
            }
            return true;
        };
        const bool signedWindow=rawWindow();
        const auto missing=reader->underrunSamples()-oldMissing;
        check(first.valid && privateBefore && oldGraphStillInstalled() && receipt &&
              receipt->state()==(rewrite ? LinkFirstSlice::State::Rejected : LinkFirstSlice::State::Waiting) &&
              instrument->last.bpm==120 && reference.instrument->last.bpm==120 && heldMidi() &&
              output.wide==expected.wide && after.run==before.run && oldAfter.run==oldRun.run &&
              after.remainingSamples==remain-blockSize && after.remainingSamples==oldAfter.remainingSamples,
              "a missing or stale decisive page leaves the original clock, graph, run, compensated PCM and held MIDI");
        check(signedWindow && missing==(rewrite ? 0 : blockSize/2),
              "the old reader renders the signed predecessor and only the attributable missing frames");
        if (cold) {
            check(first.preparation==packet,"the genuine cold refusal retains the identical Link packet");
            gate.release();
            if (!gate.filled.try_acquire_for(std::chrono::seconds(3)))
                throw std::runtime_error("complete the held streaming page with no additional render");
            const auto next=renderPair(held+blockSize,140.);
            check(next.valid && receipt && receipt->state()==LinkFirstSlice::State::Rendered &&
                  actual.session.graph().stats().swaps==swaps+1 && instrument->last.bpm==140 &&
                  pairedRaw(held+blockSize,rawOnset,rawOnset+playable) &&
                  status(actual).run==before.run && heldMidi() &&
                  TimedSceneOverlayTestAccess::adoptedBank(actual.session)==bank &&
                  reader->underrunSamples()-oldMissing==blockSize/2,
                  "the identical now-warm packet elects once with exact next signed PCM, unchanged run and shared reader");
            if (receipt) (void)playback.prepare(*actual.store,packet,next.frame.audibleMicros);
            check(actual.session.spec().externalTempoBpm==140,"only the first valid warm slice installs owner history");
        } else {
            if (receipt) (void)playback.prepare(*actual.store,packet,first.frame.audibleMicros);
            const auto changedAt=rawOnset+revisedFrame-savedStart;
            auto sample=held+blockSize;
            while (sample+blockSize<=changedAt) {
                (void)renderPair(sample,120.);
                sample+=blockSize;
            }
            (void)renderPair(sample,120.);
            bool signedEdit=false, exact=true;
            for (std::size_t frame=0; frame<blockSize; ++frame) {
                const auto physical=sample+static_cast<std::int64_t>(frame);
                for (std::size_t channel=0; channel<2; ++channel) {
                    const auto prior=heldLinkRawSample(static_cast<std::size_t>(savedStart+physical-rawOnset),channel);
                    const auto current=physical>=changedAt ? -prior : prior;
                    signedEdit=signedEdit || current!=prior;
                    exact=exact && actual.rawProbe->pcm[channel][frame]==current &&
                        reference.rawProbe->pcm[channel][frame]==prior;
                }
            }
            check(signedEdit && exact && reader->underrunSamples()==oldMissing && heldMidi() &&
                  oldGraphStillInstalled() && actual.session.graph().currentGraph()==graph &&
                  TimedSceneOverlayTestAccess::adoptedBank(actual.session)==bank,
                  "ordinary playback hears the exact edited bytes without certifying them or installing private history");
        }
        parkedReader->setRequestSnapshotProbeForTest(nullptr);
        check(!gate.timeout.load() && audit.clean() && actual.unchanged() && reference.unchanged() &&
              actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
              "the cold and authority checks complete on the worker with clean callbacks and untouched Store");
        std::printf("streaming raw %s: prepared %d, signed prefix/suffix %d, raw misses %u, adopted bpm %.2f\n",
                    rewrite ? "post-publication rewrite" : "cold successor",privateBefore,signedWindow,missing,
                    actual.session.spec().externalTempoBpm.value_or(0));
        return;
    }

    const auto first=renderPair(held,140.);
    LaunchStatusHeader actualComplete, oldComplete;
    const auto after=status(actual,&actualComplete), oldAfter=status(reference,&oldComplete);
    const auto decisiveBpm=instrument->last.bpm, oldBpm=reference.instrument->last.bpm;
    const bool elected=first.valid && receipt && receipt->state()==LinkFirstSlice::State::Rendered &&
        actual.session.graph().stats().swaps==swaps+1 && decisiveBpm==140 && oldBpm==120;
    const bool rejected=oldGraphStillInstalled() && decisiveBpm==120 && oldBpm==120 &&
        (!receipt || receipt->state()==LinkFirstSlice::State::Rejected);
    const bool sameBankVoice=heldMidi() && hasSignedWarp(actual) && hasSignedWarp(reference) &&
        output.sample(0,0)<-.05 && output.sample(1,0)>.05 && expected.sample(0,0)<-.05 && expected.sample(1,0)>.05 &&
        TimedSceneOverlayTestAccess::adoptedBank(actual.session)==bank;
    if (refuse) {
        check(rejected && sameBankVoice && output.wide==expected.wide,
              "the unsupported active bank or queued Stop keeps the entire decisive block on the exact old graph");
    } else {
        check(elected && sameBankVoice,
              "the decisive callback elects the new Complex clock while carrying the existing native raw bank and note");
    }
    const auto audioEnd=queueStop ? oldQuarter+(rawOnset-launch) : rawOnset+playable;
    const bool phase=pairedRaw(held,rawOnset,audioEnd);
    check(phase && after.run==before.run && oldAfter.run==oldRun.run && after.clip==clipId &&
          after.remainingSamples==remain-blockSize && after.remainingSamples==oldAfter.remainingSamples,
          "the decisive slice matches every signed sample at the held physical age and preserves the run serial");
    check(after.queued==before.queued && oldAfter.queued==oldRun.queued,
          "physical selection preserves the already established queue status and its clock authority");

    std::int64_t newQuarter=0;
    {
        auto clock=actual.session.beginRender();
        newQuarter=clock.sampleAtTick(ppq);
    }
    if (receipt) (void)playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
    if (refuse) {
        check(oldGraphStillInstalled() && actual.session.graph().currentGraph()==graph && newQuarter==oldQuarter &&
              TimedSceneOverlayTestAccess::adoptedBank(actual.session)==bank,
              "settling the refused offer restores the exact old owner graph and Quarter");
    } else {
        check(actual.session.spec().externalTempoBpm==140 && newQuarter>held+blockSize && newQuarter<oldQuarter &&
              TimedSceneOverlayTestAccess::adoptedBank(actual.session)==bank,
              "owner settlement records the new Quarter while keeping the exact raw reader lease");
    }
    const auto audibleStop=oldQuarter+latency;
    const auto renderThrough=queueStop ? std::max(audioEnd,audibleStop)+blockSize :
        edit ? launch+2*pageFrames+blockSize : held+latency+blockSize;
    bool exact=true, activeBeforeStop=false;
    std::int64_t firstRawSilence=-1, actualMixReturn=-1, referenceMixReturn=-1;
    for (auto sample=held+blockSize; sample<=renderThrough; sample+=blockSize) {
        (void)renderPair(sample,140.);
        exact=pairedRaw(sample,rawOnset,audioEnd) && (!refuse || output.wide==expected.wide) && exact;
        if (sample==oldQuarter-2*blockSize) {
            const auto row=status(actual);
            activeBeforeStop=row.run==before.run && row.queued==before.queued;
        }
        for (std::int32_t frame=0; frame<blockSize; ++frame) {
            const auto index=static_cast<std::size_t>(frame);
            if (firstRawSilence<0 && actual.rawProbe->pcm[0][index]==0. && actual.rawProbe->pcm[1][index]==0.)
                firstRawSilence=sample+frame;
            if (actualMixReturn<0 && output.sample(0,frame)>.2 && output.sample(1,frame)<-.05)
                actualMixReturn=sample+frame;
            if (referenceMixReturn<0 && expected.sample(0,frame)>.2 && expected.sample(1,frame)<-.05)
                referenceMixReturn=sample+frame;
        }
    }
    const auto final=status(actual), oldFinal=status(reference);
    if (queueStop) {
        check(exact && activeBeforeStop && oldGraphStillInstalled() && firstRawSilence==audioEnd && final.clip==0 && final.run==0 &&
              final.queued.action==LaunchQueuedAction::None && oldFinal.clip==0 && oldFinal.run==0,
              "the previously admitted Stop keeps its original physical sample and cannot revive the held run");
        check(actualMixReturn==audibleStop && referenceMixReturn==audibleStop,
              "the device stereo falls back to the signed Arrangement at the old compensated Stop sample");
    } else {
        check(exact && firstRawSilence<0 && final.clip==clipId && final.run==before.run && oldFinal.run==oldRun.run &&
              output.sample(0,0)<-.05 && output.sample(1,0)>.05 &&
              expected.sample(0,0)<-.05 && expected.sample(1,0)>.05,
              "the same signed raw age and run continue past a full program-delay carry");
    }
    check(audit.clean() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0 &&
          actual.unchanged() && reference.unchanged() && (!reader || reader->underrunSamples()==0),
          "the physical callbacks stay clean and both reopened Stores are unchanged");
    std::printf("active native Link %s: capture waiting %d status tracks %zu/%zu, "
                "private %d elected %d refused %d signed phase %d, run %llu→%llu, "
                "raw onset %lld, decisive bpm %.2f/%.2f, completed tick %lld/%lld, "
                "new/old Quarter %lld/%lld, raw silence %lld expected %lld, mix return %lld/%lld\n",
                mutation==HeldRawLinkMutation::BeforePreparation ? "early WAV replacement" :
                    mutation==HeldRawLinkMutation::DuringRealization ? "late WAV replacement" :
                    queueStop ? (paged ? "paged queued Stop" : "resident queued Stop") :
                    streaming ? "checked streaming continuation" :
                    paged ? "retained paged continuation" : "resident continuation",
                heard.waiting,actualBefore.trackCount,referenceBefore.trackCount,
                privateBefore,elected,rejected,phase,
                static_cast<unsigned long long>(before.run),static_cast<unsigned long long>(after.run),
                static_cast<long long>(rawOnset),decisiveBpm,oldBpm,
                static_cast<long long>(actualComplete.endTick),static_cast<long long>(oldComplete.endTick),
                static_cast<long long>(newQuarter),static_cast<long long>(oldQuarter),
                static_cast<long long>(firstRawSilence),static_cast<long long>(queueStop ? audioEnd : -1),
                static_cast<long long>(actualMixReturn),static_cast<long long>(referenceMixReturn));
}

void mixedDormantStreamingLink() {
    constexpr std::int64_t change=188*blockSize, anchor=29000000;
    const Content material{.loop=std::nullopt,.warpMode="complex",.signedRetrySource=true,
                           .mixedRawSlot=true,.mixedRawPaged=true,.mixedHeldRawFrames=heldRawFrames*2};
    Project actual(Precision::Float64,120,material);
    auto link=participant();
    LinkPlayback playback(actual.session,*link);
    Buffer output(Precision::Float64);
    const auto capturedAt=[&](std::int64_t sample) {
        auto frame=captured(anchor+microsForFrames(sample),true,sample<change ? 120. : 140.);
        const auto early=std::min(change,sample);
        frame.beat=(static_cast<double>(early)*120.+static_cast<double>(sample-early)*140.)/(60.*rate);
        return frame;
    };
    LinkPlayback::Result heard;
    for (std::int64_t sample=0; sample<=change; sample+=blockSize) {
        actual.prime();
        output.io.streamTimeSamples=sample;
        heard=render(playback,output,capturedAt(sample));
        if (!heard.valid) throw std::runtime_error("roll the saved dormant streaming bank");
    }
    const auto bank=TimedSceneOverlayTestAccess::adoptedBank(actual.session);
    const auto* clip=bank ? bank->clip(17) : nullptr;
    const auto* reader=clip ? clip->pageReader() : nullptr;
    std::array<LaunchTrackStatus,4> tracks{};
    LaunchStatusHeader status;
    check(reader && reader->nativeRawEnd(17)==static_cast<std::int64_t>(heldRawFrames*2) &&
          !reader->allPhysicalPhasesPrimed(17) && actual.session.readLaunchStatus(tracks,status) &&
          std::ranges::none_of(std::span(tracks).first(status.trackCount),
                              [](const auto& track) { return track.run!=0; }),
          "the long saved paging source is dormant and does not retain its complete PCM");
    const auto packet=heard.preparation;
    auto ready=packet && playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
    if (!ready && LinkPlaybackTestAccess::privateSource(playback))
        ready=playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
    check(ready && !LinkPlaybackTestAccess::submitted(playback) && actual.session.spec().externalTempoBpm==140 &&
          actual.unchanged(),"a dormant long pager keeps its existing ordinary external tempo path");
}

enum class PairLinkCase { Continue, QueuedStop, NaturalEnd, FirstActive, SecondActive, LatePeer };

void mixedActiveResidentPairLink(PairLinkCase arm) {
    constexpr std::int64_t change=188*blockSize, decisive=change+blockSize, anchor=30000000;
    constexpr std::int64_t earlyFirst=144*blockSize, earlySecond=earlyFirst+2*blockSize, oldQuarter=24000;
    constexpr std::int64_t later=decisive+3*blockSize;
    constexpr std::int64_t mainLatency=2048, firstTrack=3, secondTrack=4, firstClip=17, secondClip=18, scene=10;
    const bool stop=arm==PairLinkCase::QueuedStop;
    const bool naturalEnd=arm==PairLinkCase::NaturalEnd;
    const bool latePeer=arm==PairLinkCase::LatePeer;
    const bool firstDormant=arm==PairLinkCase::SecondActive;
    const bool secondDormant=arm==PairLinkCase::FirstActive || latePeer;
    const bool mixed=firstDormant || secondDormant;
    const bool accepted=arm==PairLinkCase::Continue || (mixed && !latePeer);
    const auto firstOn=firstDormant ? later : earlyFirst;
    const auto secondOn=secondDormant ? (latePeer ? decisive : later) : earlySecond;
    const auto peerFrames=naturalEnd ? static_cast<std::size_t>(decisive-secondOn+blockSize/2) : heldRawFrames;
    const auto peerEnd=stop ? oldQuarter : secondOn+static_cast<std::int64_t>(peerFrames);
    const Content material{.loop=std::nullopt,.warpMode="complex",.signedRetrySource=true,.mixedRawSlot=true,
                           .mixedHeldRawFrames=heldRawFrames,.mixedHeldPeerFrames=peerFrames};
    Project actual(Precision::Float64,120,material), reference(Precision::Float64,120,material);
    if (!actual.rawProbe || !reference.rawProbe || !actual.rawPeerProbe || !reference.rawPeerProbe)
        throw std::runtime_error("open both independent signed resident probes");
    auto link=participant(), referenceLink=participant();
    LinkPlayback playback(actual.session,*link), control(reference.session,*referenceLink);
    Buffer output(Precision::Float64), expected(Precision::Float64);
    auto* const instrument=actual.instrument;
    const auto capturedAt=[&](std::int64_t sample,double bpm) {
        auto frame=captured(anchor+microsForFrames(sample),true,bpm);
        const auto early=bpm==120. ? sample : std::min(change,sample);
        frame.beat=(static_cast<double>(early)*120.+static_cast<double>(sample-early)*bpm)/(60.*rate);
        return frame;
    };
    const Audit audit;
    const auto renderPair=[&](std::int64_t sample) {
        actual.prime();
        reference.prime();
        output.io.streamTimeSamples=expected.io.streamTimeSamples=sample;
        const auto result=render(playback,output,capturedAt(sample,sample<change ? 120. : 140.));
        const auto old=render(control,expected,capturedAt(sample,120.));
        if (!result.valid || !old.valid || actual.session.transport().position()!=sample+blockSize ||
            reference.session.transport().position()!=sample+blockSize)
            throw std::runtime_error("roll the two saved physical clocks");
        return result;
    };
    const auto post=[&](Project& project,LaunchRequestKind kind,std::int64_t track,std::int64_t clip) {
        const auto incarnation=project.session.launchIncarnation();
        const auto start=kind==LaunchRequestKind::SlotPress;
        const std::array actions{LaunchRequest{kind,track,start ? std::optional{scene} : std::nullopt,
                                               start ? std::optional{clip} : std::nullopt,incarnation}};
        if (!incarnation || !project.session.postLaunchGesture(actions))
            throw std::runtime_error("enqueue the saved Trigger or the peer-only Stop");
    };
    const auto status=[&](const Project& project) {
        std::array<LaunchTrackStatus,8> tracks{};
        LaunchStatusHeader done;
        if (!project.session.readLaunchStatus(tracks,done))
            throw std::runtime_error("read the two completed resident runs");
        const auto rows=std::span(tracks).first(done.trackCount);
        const auto first=std::ranges::find(rows,firstTrack,&LaunchTrackStatus::track);
        const auto second=std::ranges::find(rows,secondTrack,&LaunchTrackStatus::track);
        if (first==rows.end() || second==rows.end()) throw std::runtime_error("find the two routed raw tracks");
        return std::array{*first,*second};
    };
    const auto exactRaw=[&](std::int64_t sample) {
        for (std::size_t frame=0; frame<blockSize; ++frame) {
            const auto physical=sample+static_cast<std::int64_t>(frame);
            for (std::size_t channel=0; channel<2; ++channel) {
                const double first=physical<firstOn ? 0. : heldLinkRawSample(static_cast<std::size_t>(physical-firstOn),channel);
                const double second=physical<secondOn || physical>=peerEnd ? 0. :
                    heldLinkPeerSample(static_cast<std::size_t>(physical-secondOn),channel);
                if (actual.rawProbe->pcm[channel][frame]!=first || reference.rawProbe->pcm[channel][frame]!=first ||
                    actual.rawPeerProbe->pcm[channel][frame]!=second || reference.rawPeerProbe->pcm[channel][frame]!=second)
                    return false;
            }
        }
        return true;
    };
    LinkPlayback::Result offered;
    for (std::int64_t sample=0; sample<=change; sample+=blockSize) {
        for (auto* project : {&actual,&reference}) {
            if (sample==firstOn) post(*project,LaunchRequestKind::SlotPress,firstTrack,firstClip);
            if (sample==secondOn) post(*project,LaunchRequestKind::SlotPress,secondTrack,secondClip);
            if (stop && sample==change-2*blockSize)
                post(*project,LaunchRequestKind::StopTrack,secondTrack,secondClip);
        }
        offered=renderPair(sample);
    }
    const auto packet=offered.preparation;
    const auto before=status(actual), controlBefore=status(reference);
    const auto note=instrument->active;
    const auto bank=TimedSceneOverlayTestAccess::adoptedBank(actual.session);
    const auto* graph=actual.session.graph().currentGraph();
    const auto* timing=TimedSceneOverlayTestAccess::adoptedTiming(actual.session);
    const auto swaps=actual.session.graph().stats().swaps;
    const auto heldNote=[&] {
        return note && actual.instrument==instrument && actual.instances==1 && instrument->active==note &&
            instrument->ons()==1 && instrument->offs()==0;
    };
    bool resident=bank && bank->view().scenes.size()==1 && bank->view().slots.size()==2;
    if (resident) {
        for (const auto& slot : bank->view().slots) {
            const auto* pcm=bank->clip(slot.clip);
            resident=resident && pcm && pcm->hasDirectPcm() && !pcm->usesPages() && slot.nativePcmClock &&
                slot.physicalStartFrame==0 && !slot.physicalLoopEndFrame && !slot.fade &&
                pcm->frames()==static_cast<std::uint64_t>(slot.physicalFrames);
        }
    }
    const auto settledVoice=[](const LaunchTrackStatus& track,bool dormant,std::int64_t clip,
                               std::int64_t frames,std::int64_t age) {
        return dormant ? track.source==LaunchTrackSource::Arrangement && track.clip==0 && track.run==0 :
            track.source==LaunchTrackSource::Session && track.clip==clip && track.run &&
            track.remainingSamples==frames-age;
    };
    if (!packet || packet.tempo!=140 || !resident || !graph || graph->latencySamples()!=mainLatency ||
        !heldNote() || !exactRaw(change) || before!=controlBefore ||
        !settledVoice(before[0],firstDormant,firstClip,static_cast<std::int64_t>(heldRawFrames),decisive-firstOn) ||
        !settledVoice(before[1],secondDormant,secondClip,static_cast<std::int64_t>(peerFrames),decisive-secondOn))
        throw std::runtime_error("establish the exact active or dormant voices, signed stereo and held MIDI");
    check(before[0].queued.action==LaunchQueuedAction::None &&
          before[1].queued.action==(stop ? LaunchQueuedAction::Stop : LaunchQueuedAction::None) &&
          (!stop || before[1].queued.tick==ppq),"only the second run owns the old Quarter Stop");

    auto prepared=playback.prepare(*actual.store,packet,offered.frame.audibleMicros);
    if (!prepared && LinkPlaybackTestAccess::privateSource(playback))
        prepared=playback.prepare(*actual.store,packet,offered.frame.audibleMicros);
    const auto* receipt=LinkPlaybackTestAccess::submitted(playback);
    const auto adoptedBefore=[&] {
        return actual.session.spec().externalTempoBpm==120 && actual.session.graph().stats().swaps==swaps &&
            TimedSceneOverlayTestAccess::adoptedTiming(actual.session)==timing;
    };
    const bool privateOffer=prepared && receipt && receipt->state()==LinkFirstSlice::State::Waiting && adoptedBefore();
    check(privateOffer,"a private Link offer keeps the resident bank on the original owner until the physical cut");
    if (latePeer) {
        post(actual,LaunchRequestKind::SlotPress,secondTrack,secondClip);
        post(reference,LaunchRequestKind::SlotPress,secondTrack,secondClip);
    }
    const auto rendered=renderPair(decisive);
    const auto after=status(actual);
    const auto exactMix=[&] {
        if (!accepted) return output.wide==expected.wide;
        // The new Arrangement clock changes the warp track immediately.
        // Remove exactly that observed track contribution from each device
        // mix to compare the compensated resident pair and held MIDI.
        for (std::int32_t frame=0; frame<blockSize; ++frame) {
            const auto index=static_cast<std::size_t>(frame);
            for (std::size_t channel=0; channel<2; ++channel) {
                const auto c=static_cast<std::int32_t>(channel);
                if (output.sample(c,frame)-actual.warpProbe->pcm[channel][index] !=
                    expected.sample(c,frame)-reference.warpProbe->pcm[channel][index]) return false;
            }
        }
        return true;
    };
    const bool rawExact=exactRaw(decisive), mixExact=exactMix();
    const auto audibleBpm=instrument->last.bpm;
    check(receipt && receipt->state()==(accepted ? LinkFirstSlice::State::Rendered : LinkFirstSlice::State::Rejected) &&
          audibleBpm==(accepted ? 140 : 120) && reference.instrument->last.bpm==120 &&
          actual.session.graph().stats().swaps==swaps+(accepted ? 1u : 0u) &&
          TimedSceneOverlayTestAccess::adoptedBank(actual.session)==bank && heldNote(),
          "only covered, uncontested resident runs admit the actual Link clock with the same bank and held MIDI");
    check(rawExact && mixExact && after==status(reference) && after[0].run==before[0].run &&
          (latePeer ? after[1].clip==secondClip && after[1].run &&
                      after[1].remainingSamples==static_cast<std::int64_t>(peerFrames)-blockSize :
           naturalEnd ? after[1].run==0 : after[1].run==before[1].run),
          "the decisive stereo preserves signed raw ages and exact old-clock edges");
    if (receipt) (void)playback.prepare(*actual.store,packet,rendered.frame.audibleMicros);
    check(accepted ? actual.session.spec().externalTempoBpm==140 :
          adoptedBefore() && actual.session.graph().currentGraph()==graph,
          "owner history settles only after an admitted physical slice");

    bool exact=true;
    const auto through=stop ? oldQuarter+mainLatency+blockSize :
        (mixed ? std::max(firstOn,secondOn)+mainLatency+blockSize : decisive+mainLatency);
    for (auto sample=decisive+blockSize; sample<=through; sample+=blockSize) {
        for (auto* project : {&actual,&reference}) {
            if (sample==firstOn) post(*project,LaunchRequestKind::SlotPress,firstTrack,firstClip);
            if (sample==secondOn) post(*project,LaunchRequestKind::SlotPress,secondTrack,secondClip);
        }
        (void)renderPair(sample);
        exact=exact && exactRaw(sample) && exactMix();
    }
    const auto final=status(actual);
    const auto endOfRead=through+blockSize;
    const auto firstContinued=firstDormant ? settledVoice(final[0],false,firstClip,
        static_cast<std::int64_t>(heldRawFrames),endOfRead-firstOn) : final[0].run==before[0].run;
    const auto secondContinued=secondDormant ? settledVoice(final[1],false,secondClip,
        static_cast<std::int64_t>(peerFrames),endOfRead-secondOn) :
        accepted ? final[1].run==before[1].run : final[1].run==0;
    check(exact && firstContinued && secondContinued && final==status(reference) && (!mixed || heldNote()) &&
          final[1].queued.action==LaunchQueuedAction::None,
          "signed raw ages and compensated mix stay exact through the later peer onset or old-clock stop");
    check(audit.clean() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0 &&
          actual.unchanged() && reference.unchanged(),"both saved projects render without a callback allocation, lock or Store write");
    std::printf("active resident pair: arm %d, private %d, BPM %.2f, raw %d mix %d, second end %lld, exact tail %d\n",
                static_cast<int>(arm),privateOffer,audibleBpm,rawExact,mixExact,
                static_cast<long long>(peerEnd),exact);
}

enum class ResidentRePitchRefusal { Rolling, Dormant, ClockGap, StoppedDormant };

void residentRePitchLinkFallback(ResidentRePitchRefusal arm) {
    const bool stopped=arm==ResidentRePitchRefusal::StoppedDormant;
    const bool dormant=arm==ResidentRePitchRefusal::Dormant || stopped;
    const bool clockGap=arm==ResidentRePitchRefusal::ClockGap;
    constexpr std::int64_t launch=144*blockSize, change=188*blockSize, cut=change+blockSize;
    constexpr std::int64_t anchor=31000000, clip=17, track=3;
    constexpr std::int64_t endTick=static_cast<std::int64_t>(heldRawFrames)*ppq/24000;
    constexpr double oldStep=static_cast<double>(ppq)/24000.;
    const Content material{.loop=std::nullopt,.warpMode="complex",.signedRetrySource=true,.mixedRawSlot=true,
                           .mixedHeldRePitch=true,.mixedHeldRawFrames=heldRawFrames};
    Project project(Precision::Float64,120,material);
    if (!project.rawProbe) throw std::runtime_error("open the actual native Re-Pitch route");
    auto link=participant();
    LinkPlayback playback(project.session,*link);
    Buffer output(Precision::Float64);
    const auto capturedAt=[&](std::int64_t sample,double bpm) {
        auto frame=captured(anchor+microsForFrames(sample),!stopped,bpm);
        if (stopped) {
            frame.startStopSync=false;
            return frame;
        }
        const auto early=std::min(change,sample);
        frame.beat=(static_cast<double>(early)*120.+static_cast<double>(sample-early)*bpm)/(60.*rate);
        return frame;
    };
    audio::WarpRenderPlan plan;
    plan.mode=audio::WarpMode::RePitch;
    plan.outputRate=48000;
    plan.sourceFrames=heldRawFrames;
    constexpr std::array markers{WarpMarker{0,0},WarpMarker{heldRawFrames,endTick}};
    const audio::StreamingWarp kernel(plan,markers,48000,2);
    const audio::WarpStreamInput input{nullptr,[](void*,std::int64_t frame,std::uint16_t channel) noexcept {
        return frame>=0 && static_cast<std::size_t>(frame)<heldRawFrames
            ? heldLinkRawSample(static_cast<std::size_t>(frame),channel) : 0.f;
    }};
    struct Projection { double phase,step; };
    const auto expectedError=[&](const Projection& projection) {
        const audio::WarpStreamClock clock{&projection,[](const void* raw,double frame) noexcept {
            const auto& p=*static_cast<const Projection*>(raw);
            return p.phase+frame*p.step;
        },[](const void* raw,double tick) noexcept {
            const auto& p=*static_cast<const Projection*>(raw);
            return (tick-p.phase)/p.step;
        }};
        double error=0;
        for (std::int32_t frame=0; frame<blockSize; ++frame) {
            std::array<float,2> predicted{};
            if (!kernel.renderFrame(frame,input,clock,predicted))
                throw std::runtime_error("the analytic Re-Pitch rate is unsupported");
            for (std::size_t channel=0; channel<2; ++channel)
                error=std::max(error,std::abs(static_cast<double>(predicted[channel])-
                    project.rawProbe->pcm[channel][static_cast<std::size_t>(frame)]));
        }
        return error;
    };
    const auto status=[&] {
        std::array<LaunchTrackStatus,5> rows{};
        LaunchStatusHeader header;
        if (!project.session.readLaunchStatus(rows,header))
            throw std::runtime_error("read the completed Re-Pitch run");
        const auto view=std::span(rows).first(header.trackCount);
        const auto row=std::ranges::find(view,track,&LaunchTrackStatus::track);
        if (row==view.end()) throw std::runtime_error("find the active Re-Pitch track");
        return *row;
    };

    const auto post=[&](LaunchRequestKind kind) {
        const auto start=kind==LaunchRequestKind::SlotPress;
        const std::array request{LaunchRequest{kind,track,start ? std::optional<std::int64_t>{10} : std::nullopt,
            start ? std::optional{clip} : std::nullopt,project.session.launchIncarnation()}};
        if (!project.session.postLaunchGesture(request)) throw std::runtime_error("post Session Trigger or Stop Track");
    };
    const Audit audit;
    LinkPlayback::Result gathered;
    for (std::int64_t sample=stopped ? change : 0; sample<=change; sample+=blockSize) {
        if (!dormant && sample==launch) post(LaunchRequestKind::SlotPress);
        if (!dormant && sample==change-2*blockSize) post(LaunchRequestKind::StopTrack);
        project.prime();
        output.io.streamTimeSamples=sample;
        gathered=render(playback,output,capturedAt(sample,sample<change ? 120. : 140.));
        if (!gathered.valid) throw std::runtime_error("roll the real 120 clock until a 140 preparation is captured");
    }
    const auto packet=gathered.preparation;
    const auto before=status();
    const auto bank=TimedSceneOverlayTestAccess::adoptedBank(project.session);
    const auto* pcm=bank ? bank->clip(clip) : nullptr;
    const auto* player=pcm ? pcm->warpPlayer() : nullptr;
    const auto extent=player ? player->linearRePitchExtent(endTick) : std::optional<WarpMarker>{};
    const auto installedBpm=project.instrument->last.bpm;
    const auto oldError=dormant ? 0. : expectedError({static_cast<double>(change-launch)*oldStep,oldStep});
    const bool active=dormant ? before.run==0 : before.clip==clip && before.run!=0;
    if (!packet || packet.reset || packet.tempo!=140 || !player || !extent || pcm->usesPages() ||
        extent->sourceFrame!=heldRawFrames || extent->tick!=endTick || !active ||
        (!stopped && !project.instrument->active) || installedBpm!=120 || oldError>1e-7 ||
        (!dormant && (before.queued.action!=LaunchQueuedAction::Stop || before.queued.tick!=ppq)))
        throw std::runtime_error("establish warmed signed linear Re-Pitch geometry, phase and held MIDI");

    const auto* timing=TimedSceneOverlayTestAccess::adoptedTiming(project.session);
    const auto* graph=project.session.graph().currentGraph();
    const auto* clips=project.session.clips();
    const auto stats=project.session.graph().stats();
    LinkPlayback::Result inFlight;
    const auto prepare=[&] {
        if (!clockGap) return playback.prepare(*project.store,packet,gathered.frame.audibleMicros);
        project.prime();
        output.io.streamTimeSamples=cut;
        LaunchClockGapGate gate;
        project.rawProbe->launchClockGap=&gate;
        std::jthread driver([&] { inFlight=render(playback,output,capturedAt(cut,140.)); });
        struct ReleaseGate {
            LaunchClockGapGate& gate;
            ~ReleaseGate() { gate.release.store(true,std::memory_order_release); }
        } release{gate};
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(4);
        while (!gate.entered.load(std::memory_order_acquire) && std::chrono::steady_clock::now()<until)
            std::this_thread::yield();
        Session::DriverClock first, last;
        std::array<LaunchTrackStatus,5> rows{};
        LaunchStatusHeader header;
        const auto mismatched = gate.entered.load(std::memory_order_acquire) &&
            project.session.readDriverClock(first) && project.session.readLaunchStatus(rows,header) &&
            project.session.readDriverClock(last) && first.playing && last.playing &&
            first.sample==cut && last.sample==cut && first.revision==last.revision &&
            header.transportPlaying && header.endSample==cut+blockSize &&
            std::ranges::any_of(std::span(rows).first(header.trackCount),[&](const auto& row) {
                return row.track==track && row.clip==clip && row.run==before.run;
            });
        const auto changed = mismatched && playback.prepare(*project.store,packet,gathered.frame.audibleMicros);
        gate.release.store(true,std::memory_order_release);
        driver.join();
        project.rawProbe->launchClockGap=nullptr;
        if (!mismatched || gate.expired.load(std::memory_order_acquire) || !inFlight.valid)
            throw std::runtime_error("hold launch status exactly one block ahead of the driver clock");
        check(inFlight.preparation==packet,"the actual in-flight callback still carries the captured predecessor packet");
        return changed;
    };
    const auto prepared=prepare();
    const auto* receipt=LinkPlaybackTestAccess::submitted(playback);
    if (dormant) {
        const auto stillDormant=status();
        if (stopped) {
            Session::DriverClock clock;
            std::array<LaunchTrackStatus,5> tracks{};
            LaunchStatusHeader header;
            check(project.session.readDriverClock(clock) && project.session.readLaunchStatus(tracks,header) &&
                  !clock.playing && !header.transportPlaying && clock.sample==0 && header.endSample==0,
                  "a non-reset Link packet can own a coherently stopped and dormant Session");
        }
        check(prepared && !receipt && project.session.spec().externalTempoBpm==140 &&
              project.session.graph().stats().published==stats.published+1 && stillDormant.run==0,
              "an idle saved resident Re-Pitch clip still permits ordinary external tempo preparation");
        output.io.streamTimeSamples=cut;
        const auto selected=render(playback,output,capturedAt(cut,140.));
        check(selected.valid && project.instrument->last.bpm==140 && status().run==0 && audit.clean() &&
              project.unchanged() && project.session.transport().playing()==!stopped,
              "the original idle behavior selects the prepared clock without changing Play or Stop");
        return;
    }
    constexpr std::int64_t oldStop=24000;
    const auto unchanged=[&] {
        const auto now=project.session.graph().stats();
        return project.session.spec().externalTempoBpm==120 && project.session.graph().currentGraph()==graph &&
            project.session.clips()==clips && TimedSceneOverlayTestAccess::adoptedTiming(project.session)==timing &&
            TimedSceneOverlayTestAccess::adoptedBank(project.session)==bank &&
            stats.published==now.published && stats.swaps==now.swaps;
    };
    check(!prepared && !receipt && unchanged() &&
          project.session.error()=="captured tempo waits for the exact active resident Re-Pitch phase",
          "the original captured packet refuses before a new owner clock or replacement source is published");
    auto maxDelta=clockGap ? expectedError({static_cast<double>(cut-launch)*oldStep,oldStep}) : 0.;
    std::int64_t firstRawSilence=-1;
    bool valid=true, fixed120=true, heldRun=true;
    auto* const instrument=project.instrument;
    const auto note=instrument->active;
    for (auto sample=cut+(clockGap ? blockSize : 0); sample<=oldStop+2048+blockSize; sample+=blockSize) {
        project.prime();
        output.io.streamTimeSamples=sample;
        const auto result=render(playback,output,capturedAt(sample,140.));
        valid=valid && result.valid;
        fixed120=fixed120 && instrument->last.bpm==120;
        if (sample==cut+(clockGap ? blockSize : 0))
            heldRun=instrument==project.instrument && instrument->ons()==1 && instrument->offs()==0 &&
                instrument->active==note && status().run==before.run && status().queued==before.queued;
        if (sample<oldStop)
            maxDelta=std::max(maxDelta,expectedError({static_cast<double>(sample-launch)*oldStep,oldStep}));
        for (std::int32_t frame=0; frame<blockSize; ++frame) {
            const auto i=static_cast<std::size_t>(frame);
            const auto left=project.rawProbe->pcm[0][i], right=project.rawProbe->pcm[1][i];
            if (firstRawSilence<0 && left==0. && right==0.) firstRawSilence=sample+frame;
            if (sample>=oldStop) maxDelta=std::max({maxDelta,std::abs(left),std::abs(right)});
        }
    }
    check(valid && fixed120 && heldRun && unchanged() && maxDelta<=1e-7,
          "every signed Re-Pitch sample and held MIDI follow the exact old clock through refusal");
    const auto ended=status();
    check(firstRawSilence==oldStop && ended.run==0 && ended.queued.action==LaunchQueuedAction::None &&
          audit.clean() && project.unchanged() && !project.sqlOnCallback,
          "the queued Stop wins at its original Quarter and the source remains silent afterwards");
    std::printf("active resident Re-Pitch refusal: owner prepared %d old clock %d signed max delta %.12g"
                " physical Stop %lld\n",prepared,fixed120,maxDelta,static_cast<long long>(firstRawSilence));
}

enum class MixedIngress {
    Idle, Slots, Gain, PagedStable, PagedRewrite, DecodedStable, DecodedRewrite,
    PagedIdle, PagedQueued, PagedReplaced, PagedLateReplace
};

void mixedFirstLink(MixedIngress ingress, bool paired = false) {
    constexpr std::int64_t change = 188 * blockSize;
    constexpr std::int64_t start = 28000000;
    constexpr std::int64_t oldQuarter = 24000;
    const bool decoded = ingress==MixedIngress::DecodedStable || ingress==MixedIngress::DecodedRewrite;
    const bool pagedRefresh = decoded || ingress==MixedIngress::PagedStable || ingress==MixedIngress::PagedRewrite;
    const bool paged = pagedRefresh || ingress==MixedIngress::PagedIdle || ingress==MixedIngress::PagedQueued ||
        ingress==MixedIngress::PagedReplaced || ingress==MixedIngress::PagedLateReplace;
    const bool idle = ingress==MixedIngress::Idle || ingress==MixedIngress::PagedIdle;
    const bool queued = ingress==MixedIngress::Slots || ingress==MixedIngress::PagedQueued;
    const Content material{.loop=std::nullopt,.warpMode="complex",.signedRetrySource=true,
                           .mixedRawSlot=true,.mixedRawPair=paired,.mixedRawPaged=paged,.mixedRawDecoded=decoded};
    constexpr std::array addresses{std::pair{std::int64_t{1},std::int64_t{17}},
                                   std::pair{std::int64_t{3},std::int64_t{18}}};
    const auto slots=std::span(addresses).first(paired ? 2u : 1u);
    Project actual(Precision::Float64,120,material), reference(Precision::Float64,120,material);
    auto link = participant(), referenceLink = participant();
    LinkPlayback playback(actual.session,*link), control(reference.session,*referenceLink);
    Buffer output(Precision::Float64), expected(Precision::Float64);
    const auto sameStereo = [&] { return std::memcmp(output.wide.data(),expected.wide.data(),sizeof(output.wide)) == 0; };
    const auto clock = [&](std::int64_t sample, double bpm) {
        auto frame = captured(start+microsForFrames(sample),true,bpm);
        const auto performed = bpm == 120 ? sample : std::min(change,sample);
        frame.beat = (static_cast<double>(performed)*120 + static_cast<double>(sample-performed)*bpm)/(60*rate);
        return frame;
    };
    const auto audition = [&](std::int64_t sample, double bpm, double referenceBpm) {
        actual.prime();
        reference.prime();
        output.io.streamTimeSamples = sample;
        expected.io.streamTimeSamples = sample;
        return std::pair{render(playback,output,clock(sample,bpm)),render(control,expected,clock(sample,referenceBpm))};
    };
    const Audit callbackAudit;
    const auto verifyRealtime = [&] {
        check(callbackAudit.clean() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
              "mixed physical callbacks do no allocations, frees, locks, file I/O or SQLite work");
    };
    LinkPlayback::Result heard, heardControl;
    for (std::int64_t sample=0; sample<=change; sample+=blockSize) {
        auto pair = audition(sample,sample<change ? 120. : 140.,sample<change ? 120. : 140.);
        heard = pair.first;
        heardControl = pair.second;
    }
    const auto packet = heard.preparation;
    if (!packet || packet.tempo!=140 || !heardControl.preparation)
        throw std::runtime_error("capture an actual first mixed Link tempo request");
    const auto held = actual.session.transport().position();
    auto* instrument = actual.instrument;
    const auto heldNote = instrument->active;
    const auto heldMidi = [&] {
        return heldNote && instrument==actual.instrument && actual.instances==1 &&
               instrument->active==heldNote && instrument->ons()==1 && instrument->offs()==0;
    };
    const auto* adopted = TimedSceneOverlayTestAccess::adoptedTiming(actual.session);
    const auto* oldGraph = actual.session.graph().currentGraph();
    const auto* oldClips = actual.session.clips();
    const auto oldSwaps = actual.session.graph().stats().swaps;
    const auto oldLatency = oldGraph ? oldGraph->latencySamples() : 0;
    const auto bank = [paired](const Project& project) {
        return std::array{TimedSceneOverlayTestAccess::adoptedClip(project.session,17),
                          paired ? TimedSceneOverlayTestAccess::adoptedClip(project.session,18) : nullptr};
    };
    const auto savedBank = bank(actual);
    const auto isPhysical = [paged,decoded](const LaunchAudioClip* slot) {
        if (!slot || slot->usesPages()!=paged || slot->followsTempo() || slot->legacyAperture() ||
            slot->latencySamples()!=0 || slot->frames()!=4800) return false;
        if (!paged) return true;
        const auto* reader = slot->pageReader();
        return reader && reader->firstFrame(17)==0 && reader->nativeRawEnd(17)==(decoded ? -1 : 4800) &&
               reader->allPhysicalPhasesPrimed(17) && reader->retainsRange(17,0,4800) && reader->underrunSamples()==0;
    };
    const auto status = [](const Project& project, std::int64_t track) {
        std::array<LaunchTrackStatus,3> tracks{};
        LaunchStatusHeader header;
        if (project.session.readLaunchStatus(tracks,header)) {
            const auto available = std::span(tracks).first(header.trackCount);
            const auto item = std::ranges::find(available,track,&LaunchTrackStatus::track);
            if (item!=available.end()) return *item;
        }
        throw std::runtime_error("read actual mixed Session track status");
    };
    const auto arrangement = [&](const Project& project) {
        return std::ranges::all_of(slots,[&](const auto& address) {
            const auto row = status(project,address.first);
            return row.source==LaunchTrackSource::Arrangement && row.run==0 && row.queued.action==LaunchQueuedAction::None;
        });
    };
    check(held==change+blockSize && oldLatency==2048 && isPhysical(savedBank.front()) &&
          (!paired || isPhysical(savedBank.back())) && sameStereo() && output.sample(0,0)>.2 && output.sample(1,0)<-.2 &&
          heldMidi() && arrangement(actual) && arrangement(reference),
          "reopened signed Complex Arrangement and dormant raw Triggers share the real graph");
    const auto post = [&](Project& project, bool scene) {
        const auto incarnation = project.session.launchIncarnation();
        if (scene) return project.session.submitLaunchGesture(std::array{LaunchRequest{
            LaunchRequestKind::ScenePress,std::nullopt,10,std::nullopt,incarnation}});
        std::array<LaunchRequest,2> requests{};
        for (std::size_t index=0; index<slots.size(); ++index)
            requests[index]={LaunchRequestKind::SlotPress,slots[index].first,10,slots[index].second,incarnation};
        return project.session.postLaunchGesture(std::span(requests).first(slots.size()));
    };
    if (queued) {
        check(post(actual,false) && post(reference,false) && arrangement(actual) && arrangement(reference),
              "actual preexisting slot ingress is invisible in each completed idle status row");
    } else if (ingress==MixedIngress::Gain) {
        check(paired && actual.session.postLaunchClipGainEdit({3,18,actual.session.launchIncarnation(),1,
                                                              0.5f,ClipUpdateRate::None}) && arrangement(actual),
              "the real gain mailbox queues a stale right-slot run stamp outside completed status");
    }
    const auto queuedTogether = [&] {
        return std::ranges::all_of(slots,[&](const auto& address) {
            const auto request = status(actual,address.first).queued;
            return request.action==LaunchQueuedAction::Start && request.clip==address.second && request.tick==ppq &&
                   request==status(reference,address.first).queued;
        });
    };
    const auto runningTogether = [&] {
        return std::ranges::all_of(slots,[&](const auto& address) {
            const auto a = status(actual,address.first);
            const auto b = status(reference,address.first);
            return a.source==LaunchTrackSource::Session && b.source==LaunchTrackSource::Session &&
                   a.clip==address.second && b.clip==address.second && a.run!=0 && b.run!=0 && a.sourceTick==b.sourceTick;
        });
    };
    if (pagedRefresh) {
        const bool rewrite = ingress==MixedIngress::PagedRewrite || ingress==MixedIngress::DecodedRewrite;
        const auto oldBank = TimedSceneOverlayTestAccess::adoptedBank(actual.session);
        const auto oldReferenceBank = TimedSceneOverlayTestAccess::adoptedBank(reference.session);
        const auto oldSource = TimedSceneOverlayTestAccess::adoptedLaunchSource(actual.session);
        if (!oldBank || !oldReferenceBank || !isPhysical(oldBank->clip(17)) || !isPhysical(oldReferenceBank->clip(17)) ||
            !oldSource || !launchFilesCurrent(*oldSource))
            throw std::runtime_error("reopen both saved RAM-Off Triggers with their full PCM prefilled");
        const auto* oldReader = oldBank->clip(17)->pageReader();
        if (rewrite) {
            const auto path = actual.directory.path()/"slot.wav";
            std::error_code error;
            const auto before = media::readFileRevision(path,error);
            const auto oldTime = std::filesystem::last_write_time(path);
            if (!before) throw std::runtime_error("read the original raw WAV revision");
            std::array<float,9600> changed{};
            for (std::size_t frame=0; frame<4800; ++frame) {
                changed[frame*2]=.75f;
                changed[frame*2+1]=-.75f;
            }
            if (decoded) {
                writeConvertedRaw(path,true);
            } else {
                audio::WavWriter writer(path,48000,2,audio::WavFormat::Float32);
                writer.write(changed.data(),4800);
                writer.close();
            }
            std::filesystem::last_write_time(path,oldTime);
            const auto after = media::readFileRevision(path,error);
            if (!after || before->identity!=after->identity || before->size!=after->size ||
                before->modified!=after->modified || *before==*after || !actual.unchanged())
                throw std::runtime_error("rewrite the same WAV with restored mtime and unchanged Store");
            check(!launchFilesCurrent(*oldSource),"the saved source stamp detects a restored-mtime WAV rewrite");
        }

        const auto acceptedTempo = actual.session.setExternalTempoAt(*actual.store,140,packet.boundaryTick);
        if (decoded && rewrite) {
            const auto error = actual.session.error();
            const auto stillOld = audition(held,120.,120.);
            check(!acceptedTempo && error.ends_with("saved converted source revision changed; relink the media") &&
                  actual.session.graph().currentGraph()==oldGraph && bank(actual).front()==savedBank.front() &&
                  actual.session.spec().externalTempoBpm==120 && stillOld.first.valid && stillOld.second.valid &&
                  sameStereo() && heldMidi() && actual.unchanged(),
                  "a rewritten saved decode refuses relabelling and keeps the exact installed graph");
            std::printf("converted rewrite owner accepted %d, previous graph retained %d, error %s\n",
                        acceptedTempo,actual.session.graph().currentGraph()==oldGraph,error.c_str());
            verifyRealtime();
            return;
        }
        if (!acceptedTempo ||
            !reference.session.setExternalTempoAt(*reference.store,140,heardControl.preparation.boundaryTick))
            throw std::runtime_error("prepare the two ordinary mixed 140 clocks");
        const auto adoptedBlock = audition(held,140.,140.);
        const auto refreshed = TimedSceneOverlayTestAccess::adoptedLaunchSource(actual.session);
        const auto* refreshedClip = bank(actual).front();
        const auto* referenceClip = bank(reference).front();
        const bool currentStamp = refreshed && launchFilesCurrent(*refreshed);
        const bool oldReaderReused = refreshedClip && refreshedClip->pageReader()==oldReader;
        check(adoptedBlock.first.valid && adoptedBlock.second.valid && sameStereo() && heldMidi() &&
              currentStamp && sameLaunchSource(*oldSource,*refreshed)!=rewrite &&
              isPhysical(refreshedClip) && isPhysical(referenceClip) &&
              referenceClip->pageReader()==oldReferenceBank->clip(17)->pageReader(),
              "ordinary tempo preparation preserves held Arrangement audio and the unchanged raw pager");
        check(oldReaderReused!=rewrite,
              "raw page-reader identity is preserved only for the same WAV revision");

        const auto quarter = [&] {
            auto block = reference.session.beginRender();
            return block.sampleAtTick(ppq);
        }();
        if (quarter<=held+blockSize || quarter>=oldQuarter || !post(actual,false) || !post(reference,false))
            throw std::runtime_error("post both saved paged Triggers on the prepared 140 Quarter");
        const auto onset = quarter+oldLatency;
        std::int64_t heardFirst = -1, referenceFirst = -1;
        bool exact = true;
        for (auto sample=held+blockSize; sample<onset+blockSize; sample+=blockSize) {
            const auto rendered = audition(sample,140.,140.);
            if (!rendered.first.valid || !rendered.second.valid)
                throw std::runtime_error("render the prepared paged Triggers past their onset");
            for (std::int32_t frame=0; frame<blockSize; ++frame) {
                const auto at = sample+frame;
                const auto left = output.sample(0,frame), right = output.sample(1,frame);
                const auto oldLeft = expected.sample(0,frame), oldRight = expected.sample(1,frame);
                if (heardFirst<0 && (rewrite ? left>.5 && right<-.5 : left<-.5 && right>.5)) heardFirst=at;
                if (referenceFirst<0 && oldLeft<-.5 && oldRight>.5) referenceFirst=at;
                if (rewrite && at>=onset)
                    exact = exact && left==.75 && right==-.75 && oldLeft==-.75 && oldRight==.75;
                else
                    exact = exact && left==oldLeft && right==oldRight;
            }
        }
        std::printf("raw paged refresh: rewrite %d, current stamp %d, old reader reused %d, exact PCM %d, "
                    "signed onsets %lld/%lld expected %lld\n",rewrite,currentStamp,oldReaderReused,exact,
                    static_cast<long long>(heardFirst),static_cast<long long>(referenceFirst),static_cast<long long>(onset));
        check(exact && heardFirst==onset && referenceFirst==onset && runningTogether() &&
              actual.unchanged() && reference.unchanged() && isPhysical(bank(actual).front()),
              "the saved Trigger renders exact signed native PCM at the compensated Quarter");
        verifyRealtime();
        return;
    }
    if (ingress==MixedIngress::PagedReplaced || ingress==MixedIngress::PagedLateReplace) {
        const bool late = ingress==MixedIngress::PagedLateReplace;
        const auto oldBank = TimedSceneOverlayTestAccess::adoptedBank(actual.session);
        const auto oldSource = TimedSceneOverlayTestAccess::adoptedLaunchSource(actual.session);
        if (!oldBank || !oldSource || !launchFilesCurrent(*oldSource) || !isPhysical(oldBank->clip(17)))
            throw std::runtime_error("hold the adopted native page reader and its saved path observation");
        const auto path = actual.directory.path()/"slot.wav";
        std::error_code fileError;
        const auto before = media::readFileRevision(path,fileError);
        const auto modified = std::filesystem::last_write_time(path);
        if (!before) throw std::runtime_error("read the installed slot file revision");
        std::array<float,9600> pcm{};
        for (std::size_t frame=0; frame<4800; ++frame) {
            pcm[frame*2]=.75f;
            pcm[frame*2+1]=-.75f;
        }
        const auto write = [&](const std::filesystem::path& target) {
            audio::WavWriter writer(target,48000,2,audio::WavFormat::Float32);
            writer.write(pcm.data(),4800);
            writer.close();
            std::filesystem::last_write_time(target,modified);
        };
#if !defined(_WIN32)
        const auto replacement = actual.directory.path()/"slot-new.wav";
        write(replacement);
#endif
        bool replaced = false;
        const auto oldPublished = actual.session.graph().stats().published;
        const auto replace = [&] {
            if (replaced) return;
            if (actual.session.graph().stats().published!=oldPublished || actual.session.graph().currentGraph()!=oldGraph)
                throw std::runtime_error("the exact old graph must still own the slot at replacement");
#if defined(_WIN32)
            // The active CRT reader can deny deletion. A same-file rewrite
            // with the original timestamps still changes the observed revision.
            write(path);
#else
            std::filesystem::rename(replacement,path);
#endif
            const auto after = media::readFileRevision(path,fileError);
            if (!after || before->size!=after->size || before->modified!=after->modified || *before==*after ||
                launchFilesCurrent(*oldSource) || !actual.unchanged())
                throw std::runtime_error("replace the saved source while leaving its Store and mtime intact");
#if !defined(_WIN32)
            if (before->identity==after->identity) throw std::runtime_error("capture the new actual file identity");
#endif
            replaced = true;
        };
        if (late)
            actual.session.setSourcesFor([&](std::int64_t track) -> std::vector<Node*> {
                if (track==1) replace();
                return {};
            });
        else
            replace();
        const auto stamp = heard.frame.capturedMicros.value_or(heard.frame.audibleMicros);
        bool prepared = playback.prepare(*actual.store,packet,stamp);
        if (!replaced && !prepared && LinkPlaybackTestAccess::privateSource(playback))
            prepared = playback.prepare(*actual.store,packet,stamp);
        actual.session.setSourcesFor({});
        const auto& issue = actual.session.error();
        check(replaced && !prepared && issue=="external tempo source authority changed while preparing playback" &&
              !LinkPlaybackTestAccess::submitted(playback) && !LinkPlaybackTestAccess::privateSource(playback),
              "a changed file revision refuses the exact native paged Link packet");
        const bool untouched = actual.session.spec().externalTempoBpm==120 &&
            actual.session.graph().currentGraph()==oldGraph && actual.session.graph().stats().published==oldPublished &&
            actual.session.clips()==oldClips && bank(actual)==savedBank && heldMidi();
        check(untouched,"source refusal preserves the installed clock, graph, pager and held MIDI");
        std::printf("paged Link replacement %s: replaced %d, prepared %d, old publication %d, error %s\n",
                    late ? "during realization" : "before preparation",replaced,prepared,untouched,issue.c_str());
        if (!untouched) {
            verifyRealtime();
            return;
        }

        if (!post(actual,false) || !post(reference,false)) throw std::runtime_error("post the still-installed old raw pager");
        const auto onset = oldQuarter+oldLatency;
        auto heardRaw = std::int64_t{-1};
        bool exact = true;
        for (auto sample=held; sample<=onset+blockSize; sample+=blockSize) {
            const auto rendered = audition(sample,140.,120.);
            if (!rendered.first.valid || !rendered.second.valid) throw std::runtime_error("render the old signed pager");
            exact = exact && sameStereo();
            for (std::int32_t frame=0; frame<blockSize && heardRaw<0; ++frame)
                if (output.sample(0,frame)==-.75 && output.sample(1,frame)==.75) heardRaw=sample+frame;
        }
        const bool finishedHeldNote = actual.instrument==instrument && actual.instances==1 &&
            instrument->ons()==1 && instrument->offs()==1 && instrument->active==0 &&
            instrument->events[1].noteId==heldNote && reference.instrument->ons()==1 && reference.instrument->offs()==1;
        check(exact && heardRaw==onset && runningTogether() && finishedHeldNote && isPhysical(bank(actual).front()) &&
              actual.unchanged() && reference.unchanged(),
              "the prefilled reader plays exact old signed PCM and the original note ends once on the old clock");
        std::printf("paged replacement old onset %lld/%lld, exact stereo %d, held note finished once %d\n",
                    static_cast<long long>(heardRaw),static_cast<long long>(onset),exact,finishedHeldNote);
        verifyRealtime();
        return;
    }
    if (LinkPlaybackTestAccess::privateSource(playback))
        throw std::runtime_error("first mixed owner must have no previous candidate worker");
    bool prepared = playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
    if (!prepared && LinkPlaybackTestAccess::privateSource(playback))
        prepared = playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
    const auto* receipt = LinkPlaybackTestAccess::submitted(playback);
    const auto ownerTempo = actual.session.spec().externalTempoBpm;
    const auto ownerStillPrivate = ownerTempo==120 && actual.session.clips()==oldClips &&
                                   TimedSceneOverlayTestAccess::adoptedTiming(actual.session)==adopted &&
                                   actual.session.graph().stats().swaps==oldSwaps;
    check(prepared && ownerStillPrivate && receipt && receipt->state()==LinkFirstSlice::State::Waiting,
          "warm first mixed preparation keeps owner history private before a valid electing slice");
    const auto intent = idle ? "idle" : queued ? "queued" : "gain";
    std::printf("mixed %zu slots %s owner prepared %d, previous adopted %d, owner bpm %.9g, receipt %d\n",
                slots.size(),intent,prepared,TimedSceneOverlayTestAccess::adoptedTiming(actual.session)==adopted,
                ownerTempo.value_or(0.),receipt!=nullptr);

    const auto sawRaw = [paired](const Buffer& signal,std::int64_t sample,std::array<std::int64_t,2>& onsets) {
        for (std::int32_t frame=0; frame<blockSize; ++frame) {
            const bool left = signal.sample(0,frame)<-.3;
            const bool right = signal.sample(1,frame)>.3;
            if (onsets.front()<0 && left && (paired || right)) onsets.front()=sample+frame;
            if (paired && onsets.back()<0 && right) onsets.back()=sample+frame;
        }
    };
    const auto exactOnsets = [paired](const auto& actualOnsets,const auto& referenceOnsets,std::int64_t wanted) {
        return actualOnsets==referenceOnsets && actualOnsets.front()==wanted &&
               (!paired || actualOnsets.back()==wanted);
    };

    if (ingress==MixedIngress::Gain) {
        const auto first = audition(held,140.,120.);
        check(first.first.valid && first.second.valid && sameStereo() && heldMidi() && instrument->last.bpm==120 &&
              actual.session.graph().stats().swaps==oldSwaps && receipt && receipt->state()==LinkFirstSlice::State::Rejected,
              "a preexisting second-track gain command rejects election and retains exact old signed stereo");
        const auto restored = !playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
        check(restored && actual.session.graph().currentGraph()==oldGraph && actual.session.clips()==oldClips &&
              bank(actual)==savedBank && arrangement(actual) && actual.unchanged(),
              "gain rejection restores the exact predecessor with both raw slots dormant");
        verifyRealtime();
        return;
    }

    if (idle) {
        if (!reference.session.setExternalTempoAt(*reference.store,140,heardControl.preparation.boundaryTick))
            throw std::runtime_error("prepare independent ordinary mixed 140 reference");
        const auto result = audition(held,140.,140.);
        check(result.first.valid && result.second.valid && sameStereo() && heldMidi() && instrument->last.bpm==140 &&
              actual.session.graph().stats().swaps==oldSwaps+1 &&
              (receipt && receipt->state()==LinkFirstSlice::State::Rendered),
              "the first idle 140 slice matches the independent reference signed stereo and keeps its held voice");
        if (receipt) (void)playback.prepare(*actual.store,packet,heard.frame.audibleMicros);
        check(actual.session.spec().externalTempoBpm==140 && bank(actual)==savedBank &&
              arrangement(actual) && actual.unchanged(),
              "owner settlement keeps the exact saved raw bank and authored Store intact");

        std::int64_t quarter = 0;
        {
            auto referenceClock = reference.session.beginRender();
            quarter = referenceClock.sampleAtTick(ppq);
        }
        if (quarter<=held+blockSize || quarter>=oldQuarter || !post(actual,paired) || !post(reference,paired))
            throw std::runtime_error("post the saved Trigger or plain Scene after both 140 clocks settled");
        const auto accepted = audition(held+blockSize,140.,140.);
        check(accepted.first.valid && accepted.second.valid && sameStereo() && heldMidi() && queuedTogether(),
              "post-election launch arms each saved Trigger at the same independent 140 Quarter");

        std::array<std::int64_t,2> onsets{-1,-1}, referenceOnsets{-1,-1};
        bool exact = sameStereo();
        for (auto sample=held+2*blockSize; sample<=quarter+oldLatency+blockSize; sample+=blockSize) {
            const auto rendered = audition(sample,140.,140.);
            if (!rendered.first.valid || !rendered.second.valid)
                throw std::runtime_error("render both 140 clocks through the saved raw onset");
            exact = exact && sameStereo();
            sawRaw(output,sample,onsets);
            sawRaw(expected,sample,referenceOnsets);
        }
        check(exact && exactOnsets(onsets,referenceOnsets,quarter+oldLatency) && runningTogether() &&
              bank(actual)==savedBank && (!paged || isPhysical(bank(actual).front())) &&
              actual.unchanged() && reference.unchanged() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
              "the reused bank plays the saved Trigger channels at the simultaneous compensated 140 onset");
        std::printf("mixed idle post-election Quarter %lld, signed onsets %lld/%lld vs 140 reference %lld/%lld\n",
                    static_cast<long long>(quarter),static_cast<long long>(onsets.front()),
                    static_cast<long long>(onsets.back()),static_cast<long long>(referenceOnsets.front()),
                    static_cast<long long>(referenceOnsets.back()));
        verifyRealtime();
        return;
    }

    const auto first = audition(held,140.,120.);
    check(first.first.valid && first.second.valid && heldMidi() && queuedTogether() &&
          sameStereo() && instrument->last.bpm==120 &&
          actual.session.graph().stats().swaps==oldSwaps && receipt &&
          receipt->state()==LinkFirstSlice::State::Rejected,
          "the actual ingress arms one identical musical Quarter while the qualified path preserves old signed audio");
    std::int64_t electedQuarter = 0;
    {
        auto graph = actual.session.beginRender();
        electedQuarter = graph.sampleAtTick(ppq);
    }
    check(electedQuarter==oldQuarter && !playback.prepare(*actual.store,packet,heard.frame.audibleMicros) &&
          actual.session.graph().currentGraph()==oldGraph && actual.session.clips()==oldClips,
          "preexisting ingress keeps its physical Quarter and restores the exact old owner graph");
    std::array<std::int64_t,2> onsets{-1,-1}, referenceOnsets{-1,-1};
    bool exact=sameStereo();
    for (auto sample=held+blockSize; sample<=oldQuarter+oldLatency+blockSize; sample+=blockSize) {
        const auto result = audition(sample,140.,120.);
        if (!result.first.valid || !result.second.valid) throw std::runtime_error("render mixed cue through raw onset");
        exact = exact && sameStereo();
        sawRaw(output,sample,onsets);
        sawRaw(expected,sample,referenceOnsets);
    }
    check(runningTogether() && exact && exactOnsets(onsets,referenceOnsets,oldQuarter+oldLatency) &&
          bank(actual)==savedBank && (!paged || isPhysical(bank(actual).front())),
          "exact signed Trigger channels retain the simultaneous old-clock physical onset");
    check(actual.unchanged() && reference.unchanged() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
          "mixed Link and launch playback write no authored history or callback SQL");
    verifyRealtime();
    std::printf("mixed queued Quarter %lld vs old %lld, signed onsets %lld/%lld vs old %lld/%lld\n",
                static_cast<long long>(electedQuarter),static_cast<long long>(oldQuarter),
                static_cast<long long>(onsets.front()),static_cast<long long>(onsets.back()),
                static_cast<long long>(referenceOnsets.front()),static_cast<long long>(referenceOnsets.back()));
}

void mixedNativePagedLinkElections() {
    for (const auto ingress : {MixedIngress::PagedIdle,MixedIngress::PagedQueued,
                              MixedIngress::PagedReplaced,MixedIngress::PagedLateReplace})
        mixedFirstLink(ingress);
}

void freshLinkPrepares() {
    privateLinkSourceRetry(RetryAuthority::FreshOversized);
    privateLinkSourceRetry(RetryAuthority::FreshSuperseded);
    privateLinkSourceRetry(RetryAuthority::FreshUnsupported);
}

void privateLinkSourceRetries() {
    for (const auto authority : {RetryAuthority::Same, RetryAuthority::Expired, RetryAuthority::Superseded,
                                 RetryAuthority::Store, RetryAuthority::Format, RetryAuthority::Rewrite,
                                 RetryAuthority::LateSerial, RetryAuthority::LateStore,
                                 RetryAuthority::WithdrawUnsubmitted, RetryAuthority::WithdrawCold})
        privateLinkSourceRetry(authority);
#ifndef _WIN32
    // The Windows CRT reader permits other reads and writes, but its open
    // handle denies deleting/replacing the path. The in-place case runs there.
    privateLinkSourceRetry(RetryAuthority::Replace);
#endif
}

void optOutAndValidation() {
    Project project(Precision::Float64);
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float64);
    auto frame = captured(4000000);
    frame.startStopSync = false;
    const auto ignored = render(playback, buffer, frame);
    check(ignored.valid && !ignored.started && !project.session.transport().playing() && buffer.silent(0, 64),
          "Start Stop Sync opt-out ignores a peer's start intention");
    LinkCommand local; local.transport = LinkTransport::Play;
    const auto start = render(playback, buffer, frame, local);
    check(start.valid && start.started && buffer.sounds(0, 64),
          "local Play still starts native playback while peer transport sync is opted out");
    frame.requestedPlaying = false; frame.transportChangeMicros += 1000;
    const auto keep = render(playback, buffer, frame);
    check(keep.valid && !keep.stopped && project.session.transport().playing(),
          "peer stop cannot override the opted-out local transport intention");
    local.transport = LinkTransport::Stop;
    const auto stop = render(playback, buffer, frame, local);
    check(stop.valid && stop.stopped && !project.session.transport().playing() && project.instrument->active == 0,
          "local Stop releases the native instrument while synchronization is opted out");
    check(!playback.setLaunchTick(-1), "negative project launch tick is refused");
    check(playback.setLaunchTick(ppq / 2), "driver accepts a valid musical launch position");
    frame.startStopSync = true; frame.requestedPlaying = true; frame.transportChangeMicros += 1000;
    frame.launchMicros = frame.audibleMicros;
    const auto seek = render(playback, buffer, frame);
    check(seek.valid && seek.started && project.session.transport().position() == 12064 && buffer.sounds(0, 64),
          "quantized launch at a nonzero tick locates native PCM and chases the sustained note");
    project.session.transport().locate(12000);
    project.session.transport().loop(12000, 12032);
    const auto beforeOn = project.instrument->ons(), beforeOff = project.instrument->offs();
    frame.audibleMicros += microsForFrames(64);
    frame.beat = .5;
    const auto loop = render(playback, buffer, frame);
    check(loop.valid && project.session.transport().position() == 12000 &&
          project.instrument->ons() >= beforeOn + 2 && project.instrument->offs() >= beforeOff + 2,
          "native short loop releases and chases note ownership across two interior boundaries");
    project.session.transport().loop(12000, 12032, false);
    const auto before = project.session.transport().position();
    frame.valid = false;
    std::fill(buffer.wide.begin(), buffer.wide.end(), 7);
    const auto invalid = render(playback, buffer, frame);
    check(!invalid.valid && project.session.transport().position() == before && buffer.silent(0, 64),
          "invalid captured SDK frame outputs silence without advancing transport");
}

void drift() {
    Project project(Precision::Float32);
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float32);
    auto frame = captured(5000000);
    (void)render(playback, buffer, frame);
    const auto held = project.instrument->active;
    frame.audibleMicros += microsForFrames(64);
    frame.beat = 64 * 120. / (60 * rate);
    const auto aligned = render(playback, buffer, frame);
    check(aligned.valid && std::abs(aligned.phaseErrorFrames) <= 2 && !aligned.preparation,
          "ordinary tick and microsecond quantization does not request a clock rebuild");
    frame.audibleMicros += microsForFrames(64);
    frame.beat = (128 + 8) * 120. / (60 * rate);
    const auto correction = render(playback, buffer, frame);
    check(correction.valid && correction.phaseErrorFrames > 2 && static_cast<bool>(correction.preparation) &&
          correction.preparation.tempo && *correction.preparation.tempo > 120 &&
          *correction.preparation.tempo <= 120 * 1.005,
          "positive phase drift requests bounded musical rate correction rather than a transport seek");
    const auto before = project.session.transport().position();
    check(playback.prepare(*project.store, correction.preparation, frame.audibleMicros),
          "phase correction prepares on the serialized owner");
    project.prime();
    frame.audibleMicros += microsForFrames(64);
    frame.beat += 64 * 120. / (60 * rate);
    const auto corrected = render(playback, buffer, frame);
    check(corrected.valid && project.session.transport().position() == before + 64 &&
          project.instrument->active == held && project.instrument->ons() == 1 && project.instrument->offs() == 0,
          "prepared phase correction advances native time continuously and never retriggers the held note");
    check(std::abs(corrected.phaseErrorFrames) < std::abs(correction.phaseErrorFrames),
          "native musical-clock phase error decreases after owner correction");
    check(project.unchanged(), "phase correction stays outside the project and undo history");
}

void pendingLaunchUpdates() {
    Project project(Precision::Float32);
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float32);
    constexpr std::int64_t origin = 6000000;
    auto frame = captured(origin);
    frame.launchMicros = origin + microsForFrames(128);
    const auto pending = render(playback, buffer, frame);
    check(pending.valid && pending.waiting && !pending.started && buffer.silent(0, 64),
          "a future peer launch stays pending without advancing the native transport");
    frame.audibleMicros = origin + microsForFrames(64);
    frame.beat = .1; frame.phase = .1;
    frame.launchMicros = frame.audibleMicros + microsForFrames(17);
    const auto moved = render(playback, buffer, frame);
    check(moved.valid && moved.started && moved.startOffset == 17 &&
          buffer.silent(0, 17) && buffer.sounds(17, 64),
          "same transport event follows its newly captured launch time after a peer phase move");
    check(project.session.transport().position() == 47 && project.unchanged(),
          "updated launch time starts at the authored origin with no project writes");
}

void restartClearsPerformedHistory() {
    Project project(Precision::Float64);
    check(project.session.setExternalTempoAt(*project.store, 240, ppq / 2),
          "fixture prepares a performed history with an earlier 120 BPM segment and latest 240 BPM");
    project.prime();
    {
        auto block = project.session.beginRender();
        check(!block.constantExternalTempo() && block.sampleAtTick(ppq) == 18000,
              "performed-history fixture retains its old tempo before the boundary");
    }
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float64);
    auto frame = captured(7000000, true, 240);
    const auto request = render(playback, buffer, frame);
    check(request.valid && request.waiting && !request.started &&
          request.preparation && request.preparation.reset && buffer.silent(0, 64),
          "restart at tick zero refuses to reuse an old performed-history segment merely because latest BPM matches");
    check(playback.prepare(*project.store, request.preparation, frame.audibleMicros),
          "restart owner resets the performed tempo history to the current peer tempo");
    project.prime();
    frame.audibleMicros += microsForFrames(64); frame.launchMicros = frame.audibleMicros;
    const auto restarted = render(playback, buffer, frame);
    check(restarted.valid && restarted.started && restarted.startOffset == 0 && buffer.sounds(0, 64) &&
          project.instrument->last.bpm == 240,
          "restarted native Warp audio and MIDI use current 240 BPM from tick zero");
    {
        auto block = project.session.beginRender();
        check(block.constantExternalTempo() && block.sampleAtTick(ppq) == 12000,
              "new start's first beat takes 12000 samples instead of the previous performed history's 18000");
    }
    check(project.instances == 1 && project.unchanged(),
          "resetting performed history keeps the actual device and authored project intact");
}

void cancelPendingIntent() {
    {
        Project project(Precision::Float32);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(Precision::Float32);
        auto frame = captured(8000000);
        frame.launchMicros += microsForFrames(128);
        const auto pending = render(playback, buffer, frame);
        check(pending.waiting && !pending.started, "peer start is pending before Start Stop Sync opt-out");
        frame.startStopSync = false;
        frame.audibleMicros += microsForFrames(64);
        frame.launchMicros = frame.audibleMicros + microsForFrames(17);
        const auto cancelled = render(playback, buffer, frame);
        frame.audibleMicros += microsForFrames(128);
        const auto after = render(playback, buffer, frame);
        check(cancelled.valid && !cancelled.started && !after.started &&
              !project.session.transport().playing() && buffer.silent(0, 64) && project.instrument->ons() == 0,
              "opting out cancels an already pending peer start even after its launch time passes");
    }
    {
        Project project(Precision::Float32, std::nullopt);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(Precision::Float32);
        auto frame = captured(9000000, false, 90);
        const auto pending = render(playback, buffer, frame);
        check(static_cast<bool>(pending.preparation), "tempo preparation is pending while the native graph is still authored");
        frame.enabled = false; frame.audibleMicros += 1000;
        const auto disabled = render(playback, buffer, frame);
        check(disabled.valid && !disabled.preparation &&
              !playback.prepare(*project.store, pending.preparation, frame.audibleMicros) &&
              !project.session.spec().externalTempoBpm && project.unchanged(),
              "disable invalidates an in-flight external packet even when no external generation had reached the graph");
    }
}

void captureTimeAdmission() {
    Project project(Precision::Float32);
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float32);
    // No networking: the disabled actual SDK capture requests restoration from
    // the fixture's external clock. Positive physical latency must not make
    // its owner packet appear to have been captured in the future.
    const LinkBuffer timing{link->clockMicros(), 100000, 4};
    auto supplied = captured(timing.callbackMicros + timing.outputLatencyMicros, false);
    supplied.enabled = false;
    supplied.capturedMicros = timing.callbackMicros;
    const auto previous = render(playback, buffer, supplied);
    LinkPlayback::Result result;
    { audio::CallbackScope callback; result = playback.process(buffer.io, timing); }
    const auto now = link->clockMicros();
    check(previous.preparation && result.preparation && previous.preparation.serial != result.preparation.serial &&
          !playback.prepare(*project.store, previous.preparation, now),
          "an SDK capture supersedes a supplied-clock packet with matching time and intent");
    check(result.valid && result.preparation && result.frame.capturedMicros &&
          *result.frame.capturedMicros == timing.callbackMicros &&
          result.preparation.capturedMicros == timing.callbackMicros &&
          result.frame.audibleMicros > result.preparation.capturedMicros,
          "actual SDK owner packet retains capture time separately from latency-shifted audible time");
    check(playback.prepare(*project.store, result.preparation, now) && !project.session.spec().externalTempoBpm,
          "immediate owner preparation with the real clock accepts positive-output-latency SDK capture");
}

void sdkCaptureExpiry() {
    Project project(Precision::Float32);
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float32);
    const LinkBuffer timing{link->clockMicros() - 2'100'000, 0, 4};
    LinkPlayback::Result expired;
    { audio::CallbackScope callback; expired = playback.process(buffer.io, timing); }
    const auto* graph = project.session.graph().currentGraph();
    unsigned ownerQueries = 0;
    auto* connection = project.store->db().getHandle();
    sqlite3_trace_v2(connection,SQLITE_TRACE_STMT,[](unsigned,void* opaque,void*,void*) {
        ++*static_cast<unsigned*>(opaque);
        return 0;
    },&ownerQueries);
    const auto accepted = playback.prepare(*project.store,expired.preparation,timing.callbackMicros);
    sqlite3_trace_v2(connection,0,nullptr,nullptr);
    check(expired.valid && expired.preparation && !accepted &&
          project.session.graph().currentGraph() == graph && project.session.spec().externalTempoBpm == 120,
          "an SDK packet expires on the Link clock even when the caller timestamp still matches the capture");
    std::printf("Already expired real SDK packet: %u owner SQL statements\n",ownerQueries);
    check(ownerQueries==0,"an already expired SDK packet is refused before rebuilding or priming Session sources");
}

void slowOwnerAndLoops() {
    {
        Project project(Precision::Float32);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(Precision::Float32);
        // Deliberately place the supplied clock near the Link clock's current
        // value so numeric proximity cannot be used to infer its source.
        const auto origin = link->clockMicros() + 1'900'000;
        auto frame = captured(origin);
        frame.capturedMicros = origin;
        (void)render(playback, buffer, frame);
        const auto held = project.instrument->active;
        frame.audibleMicros = origin + microsForFrames(64);
        frame.capturedMicros = frame.audibleMicros;
        frame.beat = 72 * 120. / (60 * rate);
        const auto first = render(playback, buffer, frame);
        check(static_cast<bool>(first.preparation), "drift starts one owner preparation before the owner is serviced");
        bool samePacket = true;
        Audit audit;
        for (int callback = 2; callback <= 12; ++callback) {
            frame.audibleMicros = origin + microsForFrames(callback * 64);
            frame.capturedMicros = frame.audibleMicros;
            frame.beat = (callback * 64 + 8 + .25 * callback) * 120 / (60 * rate);
            const auto next = render(playback, buffer, frame);
            samePacket = samePacket && next.valid && next.preparation &&
                next.preparation.serial == first.preparation.serial &&
                next.preparation.capturedMicros == first.preparation.capturedMicros;
        }
        check(samePacket && audit.clean(),
              "audio callbacks coalesce changing drift corrections while a slow owner works on the same peer tempo");
        check(playback.prepare(*project.store, first.preparation, frame.audibleMicros),
              "the original slow-owner drift packet remains eligible after twelve callbacks");
        project.prime();
        frame.audibleMicros += microsForFrames(64); frame.beat += 64 * 120. / (60 * rate);
        frame.capturedMicros = frame.audibleMicros;
        const auto after = render(playback, buffer, frame);
        check(after.valid && project.instrument->active == held &&
              project.instrument->ons() == 1 && project.instrument->offs() == 0 && project.unchanged(),
              "slow-owner clock publication preserves the sustained note and authored state");
    }
    {
        Project project(Precision::Float64);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(Precision::Float64);
        constexpr std::int64_t origin = 11000000;
        auto frame = captured(origin);
        // The brace is set before playback starts inside it: a brace set behind a playing
        // position no longer pulls the playback back, as in Live.
        project.session.transport().loop(0, 32);
        (void)render(playback, buffer, frame);
        bool follows = true;
        Audit audit;
        for (int callback = 1; callback <= 1024; ++callback) {
            frame.audibleMicros = origin + microsForFrames(callback * 64);
            frame.beat = callback * 64 * 120. / (60 * rate);
            const auto next = render(playback, buffer, frame);
            follows = follows && next.valid && std::abs(next.phaseErrorFrames) <= 2 &&
                !next.preparation && project.session.transport().position() == 0 && buffer.sounds(0, 64);
        }
        check(follows && audit.clean(),
              "over a second of repeated 32-sample loops preserves fractional beats without fabricated phase correction");
        check(project.instrument->ons() > 1 && project.instrument->offs() > 0 && project.unchanged(),
              "loop regression exercises actual native note release/chase without authoring clock changes");
    }
}

void repeatedLocalPlay() {
    Project project(Precision::Float64);
    auto link = participant();
    LinkPlayback playback(project.session, *link);
    Buffer buffer(Precision::Float64);
    constexpr std::int64_t origin = 12000000;
    auto frame = captured(origin);
    (void)render(playback, buffer, frame);
    const auto held = project.instrument->active;
    check(playback.setLaunchTick(ppq / 2), "a future stopped launch can have a different musical position");
    LinkCommand play; play.transport = LinkTransport::Play;
    bool continuous = true;
    Audit audit;
    for (int callback = 1; callback <= 4; ++callback) {
        const auto before = project.session.transport().position();
        frame.audibleMicros = origin + microsForFrames(callback * 64);
        frame.beat = callback * 64 * 120. / (60 * rate);
        frame.launchMicros = frame.audibleMicros;
        const auto again = render(playback, buffer, frame, play);
        continuous = continuous && again.valid && !again.started && !again.waiting &&
            !again.preparation && project.session.transport().position() == before + 64 &&
            project.instrument->active == held && buffer.sounds(0, 64);
    }
    check(continuous && project.instrument->ons() == 1 && project.instrument->offs() == 0,
          "explicit Play on an already playing Session is idempotent and never seeks or retriggers its held note");
    check(audit.clean() && project.instances == 1 && project.unchanged(),
          "repeated local Play preserves realtime safety, device ownership and authored state");
}

void localPlayCancelsPendingPeerStop() {
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Project project(width);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(width);
        constexpr std::int64_t origin = 19000000;
        auto frame = captured(origin);
        (void)render(playback, buffer, frame);
        const auto held = project.instrument->active;
        const auto revision = project.session.transport().revision();
        frame.audibleMicros = origin + microsForFrames(64);
        frame.beat = 64 * 120. / (60 * rate);
        frame.requestedPlaying = false;
        frame.transportChangeMicros = origin + microsForFrames(3 * 64 + 23);
        Audit audit;
        const auto queued = render(playback, buffer, frame);
        check(queued.valid && !queued.stopped && project.session.transport().playing() &&
              project.session.transport().position() == 128 && buffer.sounds(0, 64),
              "a future peer Stop remains pending while native PCM and MIDI continue");

        frame = captured(origin + microsForFrames(128));
        frame.beat = 128 * 120. / (60 * rate);
        LinkCommand play; play.transport = LinkTransport::Play;
        const auto renewed = render(playback, buffer, frame, play);
        check(renewed.valid && !renewed.started && !renewed.stopped &&
              project.session.transport().position() == 192 &&
              project.session.transport().revision() == revision && buffer.sounds(0, 64),
              "newer local Play cancels the pending peer Stop without restarting an already playing Session");

        bool continuous = true;
        for (int callback = 3; callback <= 4; ++callback) {
            frame.audibleMicros = origin + microsForFrames(callback * 64);
            frame.beat = callback * 64 * 120. / (60 * rate);
            const auto after = render(playback, buffer, frame);
            continuous = continuous && after.valid && !after.started && !after.stopped &&
                project.session.transport().playing() &&
                project.session.transport().position() == (callback + 1) * 64 && buffer.sounds(0, 64);
        }
        check(continuous && project.session.transport().revision() == revision && held != 0 &&
              project.instrument->active == held && project.instrument->ons() == 1 && project.instrument->offs() == 0,
              "obsolete Stop at frame 23 never interrupts native PCM, releases MIDI or relocates after a newer Play in either width");
        check(audit.clean() && project.sqlOnCallback == 0 && project.instances == 1 && project.unchanged(),
              "cancelling a pending peer Stop retains realtime safety, device ownership and authored history");
    }
}

void distantLaunchReadiness() {
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Content content; content.clipStart = 64 * ppq; content.ramp = true;
        Project project(width, 120, content);
        // Re-Pitch filters the finite source edge even at ratio one. Prepare
        // the expected musical source separately from Session's clip placement
        // and compare every launched sample, rather than assuming raw PCM.
        std::array<float, blockSize * 2> reference{};
        {
            audio::WarpRenderPlan plan;
            plan.source = project.directory.path() / "source.wav";
            plan.workFolder = project.directory.path() / "reference";
            plan.sourceFrames = 48000; plan.outputRate = 48000;
            plan.mode = audio::WarpMode::RePitch;
            plan.anchors = {{0, 0}, {48000, 48000}};
            const auto prepared = audio::prepareWarp(plan);
            if (!prepared) throw std::runtime_error("prepare independent distant Warp reference");
            audio::WavReader reader(prepared.prepared->file);
            if (reader.read(reference.data(), blockSize) != blockSize)
                throw std::runtime_error("read independent distant Warp reference");
        }
        project.session.clips()->stallForTest(true);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(width);
        check(playback.setLaunchTick(content.clipStart), "native consumer accepts a launch 64 beats into the project");
        constexpr std::int64_t origin = 13000000;
        auto frame = captured(origin);
        frame.launchMicros += microsForFrames(17);
        Audit audit;
        const auto waiting = render(playback, buffer, frame);
        check(waiting.valid && waiting.waiting && !waiting.started && waiting.preparation &&
              waiting.preparation.reset && waiting.preparation.boundaryTick == content.clipStart &&
              !project.session.transport().playing() && project.session.transport().position() == 0 &&
              project.instrument->ons() == 0 && buffer.silent(0, 64),
              "missing distant Warp pages hold launch and request owner preparation at the exact launch tick");
        check(audit.clean() && project.sqlOnCallback == 0,
              "callback launch readiness never waits, allocates, performs I/O or touches SQL");
        check(playback.prepare(*project.store, waiting.preparation, frame.audibleMicros),
              "owner prepares a new distant candidate even while the previous source worker is stalled");
        frame.audibleMicros = origin + microsForFrames(64);
        frame.launchMicros = frame.audibleMicros + microsForFrames(17);
        const auto start = render(playback, buffer, frame);
        bool exactPcm = true;
        for (int i = 17; i < blockSize; ++i)
            exactPcm = exactPcm &&
                buffer.sample(0, i) == static_cast<double>(reference[static_cast<std::size_t>(i - 17) * 2]) &&
                buffer.sample(1, i) == .125;
        check(start.valid && start.started && !start.waiting && !start.preparation && start.startOffset == 17 &&
              buffer.silent(0, 17) && buffer.sounds(17, 64) &&
              exactPcm &&
              buffer.sample(0, 63) > buffer.sample(0, 17) &&
              project.session.transport().position() == 64 * 24000 + 47,
              "prepared distant launch starts real ramp Warp PCM and MIDI together at frame 17 in both widths");
        check(project.instrument->ons() == 1 && project.instances == 1 && project.unchanged(),
              "distant candidate publication retains the device and starts one authored note without project changes");
    }
}

bool currentClockAgrees(Session& session) {
    const auto block = session.beginRender();
    const auto selected = block.externalTempoBpm();
    return block.valid() && selected && std::abs(block.bpmAtTick(block.tick()) - *selected) < 1e-8;
}

void performedHistoryLoopRepair() {
    for (const auto initial : {120., 240.}) for (const auto begin : {std::int64_t{0}, ppq / 4}) {
        const double tempo = initial == 120 ? 240 : 120;
        Content content; content.loop = std::pair{begin, 3 * ppq / 4};
        Project project(Precision::Float64, initial, content);
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(Precision::Float64);
        std::int64_t boundarySample = 0;
        {
            const auto block = project.session.beginRender();
            boundarySample = block.sampleAtTick(ppq / 2);
        }
        project.session.transport().locate(boundarySample - blockSize);
        project.session.transport().play();
        constexpr std::int64_t origin = 14000000;
        auto frame = captured(origin, true, initial);
        frame.beat = .5 - blockSize * initial / (60 * rate);
        (void)render(playback, buffer, frame);
        frame.audibleMicros += microsForFrames(blockSize); frame.beat = .5; frame.tempo = tempo;
        const auto change = render(playback, buffer, frame);
        check(change.valid && change.waiting && change.preparation && !change.preparation.reset &&
              change.preparation.boundaryTick == ppq / 2 &&
              project.instrument->last.bpm == initial && buffer.sounds(0, blockSize),
              "consumer tempo change at a positive exact boundary explicitly renders the old clock while preparation is pending");
        check(playback.prepare(*project.store, change.preparation, frame.audibleMicros),
              "owner publishes the changed performed tempo before the loop reaches its prior history");
        frame.audibleMicros += microsForFrames(blockSize); frame.beat += blockSize * tempo / (60 * rate);
        bool valid = true, exactRepairs = true, prepared = true, readyAfterOwner = true, sawMismatch = false;
        unsigned wraps = 0, ownerActions = 0;
        Audit audit;
        for (int callback = 0; callback < 2000; ++callback) {
            const bool agrees = currentClockAgrees(project.session);
            const auto before = project.session.transport().position();
            const auto next = render(playback, buffer, frame);
            valid = valid && next.valid && project.session.transport().playing() && buffer.sounds(0, blockSize);
            if (project.session.transport().position() < before) ++wraps;
            if (!agrees) {
                sawMismatch = true;
                exactRepairs = exactRepairs && next.waiting && next.preparation && !next.preparation.reset &&
                    next.preparation.boundaryTick == begin;
            }
            if (next.preparation) {
                ++ownerActions;
                if (ownerActions > 32 || !playback.prepare(*project.store, next.preparation, frame.audibleMicros)) {
                    prepared = false;
                    break;
                }
                // The previous callback may honestly use its old pinned graph.
                // Once owner preparation completes, current and selected BPM
                // must agree; a prior-history segment is never a ready clock.
                readyAfterOwner = readyAfterOwner && currentClockAgrees(project.session);
            } else if (!agrees) {
                readyAfterOwner = false;
            }
            frame.audibleMicros += microsForFrames(blockSize);
            frame.beat += blockSize * tempo / (60 * rate);
            if (wraps >= 4 && currentClockAgrees(project.session)) break;
        }
        check(valid && wraps >= 4 && sawMismatch && exactRepairs,
              "both tempo directions detect old history on repeated loops and repair at exact zero or nonzero loop begin");
        check(prepared && ownerActions > 0 && readyAfterOwner && currentClockAgrees(project.session),
              "bounded owner preparation makes every observed current BPM agree with its selected clock across later complete passes");
        check(audit.clean() && project.instances == 1 && project.unchanged(),
              "performed loop repairs preserve actual native audio, device ownership, realtime safety and authored history");
    }
}

void backwardSeekRepair() {
    for (const auto initial : {120., 240.}) {
        const double tempo = initial == 120 ? 240 : 120;
        Project project(Precision::Float32, initial);
        check(project.session.setExternalTempoAt(*project.store, tempo, ppq / 2),
              "seek fixture contains an earlier tempo segment and a later performed boundary");
        std::int64_t beforeSeek = 0, landing = 0;
        {
            const auto block = project.session.beginRender();
            beforeSeek = block.sampleAtTick(3 * ppq / 4);
            landing = block.sampleAtTick(ppq / 4);
        }
        project.session.transport().locate(beforeSeek);
        project.session.transport().play();
        project.prime();
        auto link = participant();
        LinkPlayback playback(project.session, *link);
        Buffer buffer(Precision::Float32);
        auto frame = captured(18000000, true, tempo); frame.beat = .75;
        (void)render(playback, buffer, frame);
        project.session.transport().locate(landing);
        project.prime(); // Keep this clock-history regression independent of disk seek latency.
        frame.audibleMicros += microsForFrames(blockSize); frame.beat += blockSize * tempo / (60 * rate);
        const auto seek = render(playback, buffer, frame);
        check(seek.valid && seek.waiting && !seek.started && seek.preparation && !seek.preparation.reset &&
              seek.preparation.boundaryTick == ppq / 4 &&
              project.session.transport().position() == landing + blockSize &&
              project.instrument->last.bpm == initial && buffer.sounds(0, blockSize),
              "backward seek reports the stale actual BPM and repairs from the exact landing tick before callback advancement");
        check(playback.prepare(*project.store, seek.preparation, frame.audibleMicros),
              "owner repairs backward-seek history at its captured landing");
        bool ready = currentClockAgrees(project.session);
        for (int callback = 0; callback < 16; ++callback) {
            frame.audibleMicros += microsForFrames(blockSize); frame.beat += blockSize * tempo / (60 * rate);
            const auto next = render(playback, buffer, frame);
            if (next.preparation)
                ready = playback.prepare(*project.store, next.preparation, frame.audibleMicros) && ready;
            ready = ready && next.valid && buffer.sounds(0, blockSize) && currentClockAgrees(project.session);
        }
        check(ready && project.instances == 1 && project.unchanged(),
              "repaired backward seek continues real native audio at the selected clock without changing the authored project");
    }
}

void fractionalPerformedPrefixPhase() {
    constexpr auto originTick=ppq/8;
    constexpr auto originSample=3000;
    constexpr double peerTempo=143;
    constexpr long double first=.005L, difference=.02L;
    // Quadrature is performed in the independent curve parameter, including
    // the endpoint where the full-tension Bézier is steep in musical ticks.
    for (const int curve : {0,1,2}) {
        const auto framesAt = [curve](long double tick) {
            constexpr long double scale=60.L*rate/ppq;
            if (curve==0) return scale*tick/first;
            if (curve==1) return scale*std::log1p(difference*tick/first)/difference;
            const auto parameter=1-std::sqrt(1-tick);
            constexpr int intervals=1024;
            const auto step=parameter / intervals;
            long double sum=0;
            for(int i=0;i<=intervals;++i) {
                const auto t=i*step;
                const auto derivative=2*(1-t);
                const auto bpm=first+difference*t*t;
                const auto weight=(i==0 || i==intervals) ? 1 : (i%2==0 ? 2 : 4);
                sum+=weight*derivative/bpm;
            }
            return scale*sum*step/3;
        };
        const auto interior=curve==1 ? 32 : 48;
        const auto cutFrame=originSample+std::llround(framesAt(1));
        const auto exactCut=originSample+framesAt(1);
        long double low=0,high=1;
        for(int i=0;i<48;++i) {
            const auto middle=(low+high)/2;
            if(framesAt(middle)<interior) low=middle;
            else high=middle;
        }
        const auto expectedTick=(low+high)/2;
        const auto expectedBeat=static_cast<double>((originTick+expectedTick)/ppq);
        Content material;
        material.clipStart=originTick-ppq/120;
        material.interiorCurve=curve;
        Project project(Precision::Float64,std::nullopt,material);
        check(project.session.setExternalTempoAt(*project.store,peerTempo,originTick+1),
              "owner preserves the authored short prefix of the private Link clock");
        const auto prefix=originSample+interior;
        double beat=0;
        std::int64_t clipSample=0;
        {
            const auto clock=project.session.beginRender();
            beat=clock.beatAtSample(prefix);
            clipSample=clock.sampleAtTick(material.clipStart);
            check(clock.sampleAtTick(originTick)==originSample && clock.sampleAtTick(originTick+1)==cutFrame &&
                  clock.tickAtSample(prefix)==originTick && clock.externalTempoBpm()==peerTempo,
                  "integer clip placements and raw inverse keep the original prefix and private cut");
            const auto cutBeat=static_cast<double>(originTick+1)/ppq;
            const auto roundedCut=static_cast<long double>(cutFrame);
            const auto afterBeat=cutBeat+static_cast<double>(roundedCut+1-exactCut)*peerTempo/(60*rate);
            check((clock.beatAtSample(cutFrame)<cutBeat)==(roundedCut<exactCut) &&
                  std::abs(clock.beatAtSample(cutFrame+1)-afterBeat)<1e-13,
                  "raw projection keeps the sub-sample cut and the following held arithmetic");
        }
        project.session.transport().locate(clipSample);
        project.session.transport().play();
        project.prime();
        auto link=participant();
        LinkPlayback playback(project.session,*link);
        auto frame=captured(20000000,true,peerTempo);
        frame.beat=expectedBeat;
        Buffer buffer(Precision::Float64);
        Audit audit;
        const auto rollTo = [&](std::int64_t end) {
            auto remaining=end-project.session.transport().position();
            while (remaining>0) {
                buffer.io.frames=static_cast<std::int32_t>(std::min<std::int64_t>(blockSize,remaining));
                project.session.process(buffer.io);
                remaining-=buffer.io.frames;
            }
        };
        rollTo(prefix);
        buffer.io.frames=1;
        const auto playing=render(playback,buffer,frame);
        const auto& device=project.instrument->exact;
        const auto actualTick=(static_cast<long double>(device.quarterNotes)-.125L)*ppq;
        const auto frameError=framesAt(actualTick)-interior;
        std::printf("Performed prefix curve %d: frame %d, cut %lld, exact tick %.9Lf, hosted %.9Lf, "
                    "hosted time error %.9Lf frames, Link phase error %.9g frames, PCM %.9g/%.9g\n",curve,prefix,
                    static_cast<long long>(cutFrame),expectedTick,actualTick,frameError,playing.phaseErrorFrames,
                    buffer.sample(0,0),buffer.sample(1,0));
        check(playing.valid && device.sample==prefix && buffer.sounds(0,1),
              "active native audio and MIDI render through the pinned device clock");
        check(std::abs(beat-expectedBeat)<1e-13 && std::abs(frameError)<1e-5L &&
              std::abs(playing.phaseErrorFrames)<1e-9,
              "native device and Link use the integrated fractional position in the authored prefix");
        rollTo(cutFrame-1);
        buffer.io.frames=1;
        project.session.process(buffer.io);
        std::printf("Cut predecessor: clock %lld/%.9g, next %lld, PCM %.9g/%.9g\n",
                    static_cast<long long>(project.instrument->exact.sample),project.instrument->exact.bpm,
                    static_cast<long long>(project.instrument->exact.nextChange),buffer.sample(0,0),buffer.sample(1,0));
        check(project.instrument->exact.sample==cutFrame-1 && project.instrument->exact.bpm!=peerTempo &&
              project.instrument->exact.nextChange==cutFrame && buffer.sounds(0,1),
              "the prior physical sample remains on the authored prefix with its scheduled successor");
        project.session.process(buffer.io);
        check(project.instrument->exact.sample==cutFrame && project.instrument->exact.bpm==peerTempo &&
              project.instrument->exact.quarterNotes>=static_cast<double>(originTick+1)/ppq && buffer.sounds(0,1),
              "private cut remains on the existing rounded sample with continuous native audio and MIDI");
        check(audit.clean() && project.sqlOnCallback==0 && project.instances==1 && project.unchanged(),
              "the performed prefix keeps driver resources and the persisted project intact");
    }
}

void fractionalPerformedRepair() {
    constexpr auto endTick=ppq + ppq/400;
    constexpr auto initialTick=ppq + ppq/2000;
    constexpr auto rounded=22636;
    constexpr auto newTempo=143.;
    constexpr auto oldTempo=129.;
    // Independent quadrature of the quadratic Bézier x/y parameterization.
    constexpr long double qStart=127, qEnd=167;
    const auto sourceSample = [&](std::int64_t tick) {
        constexpr int slices=2048;
        const auto x=static_cast<long double>(tick)/(4*ppq);
        const auto h=x/slices;
        long double sum=0;
        for(int i=0;i<=slices;++i) {
            const auto param=1-std::sqrt(1-h*i);
            const auto bpm=qStart+(qEnd-qStart)*param*param;
            const int weight=i==0 || i==slices ? 1 : (i%2 ? 4 : 2);
            sum+=weight/bpm;
        }
        return sum*h/3*240*rate;
    };
    const auto cut=sourceSample(ppq);
    check(cut>rounded && cut<rounded+.5L,"the performed cut genuinely rounds down between physical frames");
    Content content;
    content.fractional=true;
    content.loop=std::pair{ppq,endTick};
    Project project(Precision::Float64,std::nullopt,content);
    auto link=participant();
    LinkPlayback playback(project.session,*link);
    Buffer buffer(Precision::Float64);
    check(playback.setLaunchTick(ppq),"the Link launch cue names the same authored musical boundary");
    {
        const auto block=project.session.beginRender();
        check(block.sampleAtTick(ppq)==rounded && block.tickAtSample(rounded)<ppq &&
              block.sampleAtTick(ppq/2)==std::llround(sourceSample(ppq/2)),
              "authored launch projection follows the Bézier while raw inverse stays earlier");
    }
    check(project.session.setExternalTempoAt(*project.store,oldTempo,initialTick),
          "seed a real 129 BPM segment after the future loop repair boundary");
    std::int64_t oldEnd=0, oldBegin=0;
    double beforeBeat=0, deltaFirst=0, deltaLap=0;
    {
        const auto block=project.session.beginRender();
        oldBegin=block.sampleAtTick(ppq);
        oldEnd=block.sampleAtTick(endTick);
        beforeBeat=block.beatAtSample(oldEnd-1);
        deltaFirst=block.beatAtSample(oldEnd)-beforeBeat;
        deltaLap=block.beatAtSample(oldEnd)-block.beatAtSample(oldBegin);
        check(oldBegin==rounded && oldEnd>oldBegin && oldEnd-oldBegin<=blockSize,
              "saved loop is small enough to land exactly at the down-rounded seam");
    }
    if(oldBegin!=rounded || oldEnd<=oldBegin || oldEnd-oldBegin>blockSize) return;
    project.session.transport().locate(oldEnd-1);
    project.session.transport().play();
    project.prime();
    auto frame=captured(22000000,true,oldTempo);
    frame.beat=beforeBeat;
    buffer.io.frames=1;
    Audit audit;
    const auto wraps=render(playback,buffer,frame);
    check(wraps.valid && !wraps.waiting && project.session.transport().position()==rounded,
          "a captured 129 BPM Link callback wraps naturally to the authored loop sample");
    frame.audibleMicros+=microsForFrames(1);
    frame.beat+=deltaFirst;
    frame.tempo=newTempo;
    buffer.io.frames=static_cast<std::int32_t>(oldEnd-oldBegin);
    const auto change=render(playback,buffer,frame);
    check(change.valid && change.waiting && change.preparation && !change.preparation.reset &&
          change.preparation.boundaryTick==ppq && change.preparation.tempo==newTempo &&
          project.session.transport().position()==rounded,
          "the old prefix legitimately asks Link to prepare 143 BPM at the musical loop beginning");
    if(!change.preparation) return;
    if(!playback.prepare(*project.store,change.preparation,frame.audibleMicros)) {
        check(false,"owner prepares the live Link update");
        std::printf("Owner failure: %s\n",project.session.error().c_str());
        return;
    }
    const auto before=sourceSample(ppq-9137);
    std::int64_t raw=0;
    {
        const auto block=project.session.beginRender();
        raw=block.tickAtSample(rounded);
        check(block.externalTempoBpm()==newTempo && raw<ppq && block.tick()==raw && block.bpmAtTick(raw)<newTempo &&
              block.bpmAtTick(ppq)==newTempo && block.sampleAtTick(ppq)==rounded &&
              block.sampleAtTick(ppq-9137)==std::llround(before) &&
              block.sampleAtTick(2*ppq)==std::llround(cut+rate*60/newTempo),
              "the private overlay keeps the authored Bézier and raw inverse, with launch projection on the same rounded note seam");
    }
    frame.audibleMicros+=microsForFrames(oldEnd-oldBegin);
    frame.beat+=deltaLap;
    buffer.io.frames=1;
    const auto beforeNotes=project.instrument->ons();
    const auto repaired=render(playback,buffer,frame);
    const auto* device=project.instrument;
    std::printf("Link %.9Lf -> %d, raw %lld vs cut %lld, first packet %llu, next packet %llu, waiting %d, "
                "launch/device/note sample %lld/%lld/%lld, device bpm %.3f, note ons %zu to %zu, phase %.6f\n",
                cut,rounded,static_cast<long long>(raw),static_cast<long long>(ppq),
                static_cast<unsigned long long>(change.preparation.serial),
                static_cast<unsigned long long>(repaired.preparation.serial),repaired.waiting,
                static_cast<long long>(oldBegin),
                static_cast<long long>(device->exact.sample),static_cast<long long>(device->last.timelineSample),
                device->exact.bpm,beforeNotes,device->ons(),repaired.phaseErrorFrames);
    check(repaired.valid && !repaired.waiting && !repaired.preparation,
          "a rounded-down sample with the adopted 143 BPM clock does not ask Link to repair again");
    check(device->exact.sample==rounded && device->exact.bpm==newTempo && device->exact.quarterNotes>=1 &&
          device->last.timelineSample==rounded && device->last.bpm==newTempo &&
          device->exact.numerator==3 && device->exact.denominator==8 &&
          device->ons()==beforeNotes+1 && device->count>0 &&
          device->events[device->count-1].frame==0 && buffer.sample(0,0)!=0 && buffer.sample(1,0)==.125,
          "real device BPM, meter and MIDI note land at the same launch-projected sample");
    // The immediately adopted packet can suppress duplicate requests for
    // 250 ms. An interior callback settles its pending token. The next
    // natural wrap exposes whether Link actually considers the seam ready.
    std::int64_t newEnd=0;
    double oneBeat=0, finishBeat=0;
    {
        const auto block=project.session.beginRender();
        newEnd=block.sampleAtTick(endTick);
        oneBeat=block.beatAtSample(rounded+1)-block.beatAtSample(rounded);
        finishBeat=block.beatAtSample(newEnd)-block.beatAtSample(rounded+1);
    }
    if(newEnd<=rounded+1 || newEnd-rounded>blockSize) {
        check(false,"the performed loop keeps one short callback per natural lap");
        return;
    }
    frame.audibleMicros+=microsForFrames(1);
    frame.beat+=oneBeat;
    buffer.io.frames=static_cast<std::int32_t>(newEnd-rounded-1);
    const auto interior=render(playback,buffer,frame);
    check(interior.valid && !interior.waiting && !interior.preparation &&
          project.session.transport().position()==rounded,
          "the interior Link callback settles pending state and reaches the exact new loop head");
    frame.audibleMicros+=microsForFrames(newEnd-rounded-1);
    frame.beat+=finishBeat;
    buffer.io.frames=1;
    const auto repeated=render(playback,buffer,frame);
    std::printf("Second natural wrap: graph already 143, sample %lld, new repair serial %llu, "
                "boundary %lld, waiting %d, phase %.6f\n",
                static_cast<long long>(device->exact.sample),
                static_cast<unsigned long long>(repeated.preparation.serial),
                static_cast<long long>(repeated.preparation.boundaryTick),repeated.waiting,
                repeated.phaseErrorFrames);
    check(repeated.valid && std::abs(repeated.phaseErrorFrames)<1e-8 && !repeated.waiting && !repeated.preparation,
          "an already published fractional seam needs no Link repair on the next natural wrap");
    check(audit.clean() && project.instances==1 && project.sqlOnCallback==0 && project.unchanged() &&
          project.store->db().execAndGet("SELECT count(*) FROM tempo_map").getInt()==2 &&
          project.store->db().execAndGet("SELECT bpm FROM tempo_map WHERE pos_ticks=0").getDouble()==127,
          "both realtime slices and private map adoption preserve the device, persisted tempo and journal");
}

enum class AuthoredRestoreCase { Oversized, Locate, Stop, SdkRejoin };

void authoredRestoreBeforeFirstSlice(AuthoredRestoreCase test) {
    const Content content{.loop=std::nullopt,.warpMode="complex",.signedRetrySource=true};
    Project actual(Precision::Float64,120,content), reference(Precision::Float64,120,content);
    auto remote=test==AuthoredRestoreCase::SdkRejoin ? participant(140) : nullptr;
    auto local=participant(remote ? 140 : 120);
    const auto inspect = [](LinkSession& sdk,std::int64_t when,const LinkCommand& command=LinkCommand{}) {
        audio::CallbackScope scope;
        return sdk.process({when,0,4},command);
    };
    const auto waitForBoth = [&](std::optional<double> tempo,bool playing,std::int64_t until) {
        LinkFrame here,there;
        do {
            const auto now=local->clockMicros();
            here=inspect(*local,now);
            there=inspect(*remote,now);
            if (here.valid && there.valid && here.enabled && there.enabled && here.peers==1 && there.peers==1 &&
                (!tempo || (std::abs(here.tempo-*tempo)<.001 && std::abs(there.tempo-*tempo)<.001)) &&
                (!playing || (here.requestedPlaying && there.requestedPlaying))) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (local->clockMicros()<until);
        std::printf("Peer setup before deadline: raw BPM %.12f/%.12f, peers %zu/%zu, rolling %d/%d\n",
                    here.tempo,there.tempo,static_cast<std::size_t>(here.peers),static_cast<std::size_t>(there.peers),
                    here.requestedPlaying,there.requestedPlaying);
        return false;
    };
    if (remote) {
        if (!local->enableStartStopSync(true) || !remote->enableStartStopSync(true) ||
            !local->enable(true) || !remote->enable(true)) throw std::runtime_error("open genuine Link peers at 140");
        if (!waitForBoth(140,false,local->clockMicros()+8000000))
            throw std::runtime_error("both genuine SDK peers did not discover at shared 140");
        LinkCommand play;
        play.transport=LinkTransport::Play;
        (void)inspect(*local,local->clockMicros(),play);
        if (!waitForBoth(140,true,local->clockMicros()+8000000))
            throw std::runtime_error("shared 140 did not settle its initial Play");
    }
    LinkPlayback adapter(actual.session,*local);
    Buffer output(Precision::Float64), expected(Precision::Float64);
    constexpr auto change=188*blockSize;
    constexpr std::int64_t origin=28000000, hardwareDelay=277;
    reference.session.transport().play();
    const auto referenceSlice = [&] {
        audio::CallbackScope scope;
        reference.session.process(expected.io);
    };
    const auto signedStereo = [&] {
        return std::memcmp(output.wide.data(),expected.wide.data(),sizeof(output.wide))==0 &&
            output.sample(0,0)>.2 && output.sample(1,0)<-.2;
    };
    LinkPlayback::Result capture;
    bool prefixExact=true;
    for (std::int64_t sample=0; sample<=change; sample+=blockSize) {
        actual.prime();
        reference.prime();
        auto frame=captured(origin+microsForFrames(sample),true,sample<change ? 120 : 140);
        frame.beat=static_cast<double>(sample)*120/(60*rate);
        capture=render(adapter,output,frame);
        referenceSlice();
        prefixExact=prefixExact && capture.valid &&
            std::memcmp(output.wide.data(),expected.wide.data(),sizeof(output.wide))==0;
    }
    const auto first=capture.preparation;
    auto* instrument=actual.instrument;
    const auto note=instrument->active;
    const auto heldMidi = [&] {
        return note && actual.instrument==instrument && actual.instances==1 && instrument->active==note &&
            instrument->ons()==1 && instrument->offs()==0;
    };
    if (!first || first.tempo!=140 || !prefixExact || !heldMidi() ||
        !adapter.prepare(*actual.store,first,capture.frame.audibleMicros) ||
        !reference.session.setExternalTempoAt(*reference.store,140,first.boundaryTick))
        throw std::runtime_error("prepare the real performed 140 clock and its independent reference");
    actual.prime();
    reference.prime();
    const auto seedSample=actual.session.transport().position();
    auto seed=captured(origin+microsForFrames(seedSample),true,140);
    seed.beat=static_cast<double>(seedSample)*120/(60*rate);
    const auto heard140=render(adapter,output,seed);
    referenceSlice();
    (void)adapter.prepare(*actual.store,first,seed.audibleMicros);
    check(heard140.valid && signedStereo() && heldMidi() && instrument->last.bpm==140 &&
          actual.session.spec().externalTempoBpm==140 && actual.session.graph().renderedLatency()==2048,
          "the actual played Complex graph is on its performed 140 clock and original held MIDI voice");

    if (!local->enable(false)) throw std::runtime_error("disable the actual Link SDK adapter");
    if (remote) {
        // Discovery changes asynchronously. Witness departure before starting
        // the two-second restore clock so re-enable requires a real rejoin.
        const auto departureDeadline=local->clockMicros()+8000000;
        bool departed=false;
        do {
            const auto now=local->clockMicros();
            const auto here=inspect(*local,now);
            const auto there=inspect(*remote,now);
            departed=here.valid && there.valid && !here.enabled && there.enabled && there.peers==0;
            if (departed) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (local->clockMicros()<departureDeadline);
        if (!departed) throw std::runtime_error("the real remote SDK did not observe the local departure");
        actual.prime();
        reference.prime();
    }
    const auto nativeSlice = [&](const AudioIo& io,const LinkCommand& command = {}) {
        audio::CallbackScope scope;
        return adapter.process(io,{local->clockMicros(),hardwareDelay,4},command);
    };
    const auto disablingAt=actual.session.transport().position();
    LinkCommand disableCommand;
    if (test==AuthoredRestoreCase::Stop) {
        disableCommand.transport=LinkTransport::Stop;
        reference.session.transport().play(false);
    }
    const auto disabled=nativeSlice(output.io,disableCommand);
    if (!remote) reference.prime();
    referenceSlice();
    const auto restore=disabled.preparation;
    if (!disabled.valid || disabled.frame.enabled || !restore || restore.tempo ||
        restore.captureClock!=LinkPlayback::CaptureClock::Link)
        throw std::runtime_error("capture a real disabled request for authored tempo");
    if (test==AuthoredRestoreCase::Stop) {
        check(restore.reset && !actual.session.transport().playing() &&
              actual.session.transport().position()==disablingAt && actual.instrument==instrument &&
              instrument->active==0 && instrument->offs()==1 &&
              std::memcmp(output.wide.data(),expected.wide.data(),sizeof(output.wide))==0,
              "an actual disabled Stop requests a held reset and releases the same note at the old playhead");
        check(adapter.prepare(*actual.store,restore,local->clockMicros()) &&
              !LinkPlaybackTestAccess::submitted(adapter) && !actual.session.spec().externalTempoBpm,
              "a held authored reset settles on the owner without a rolling first-slice receipt");
        {
            auto history=actual.session.beginRender();
            check(history.bpmAtTick(first.boundaryTick)==120 && history.bpmAtTick(restore.boundaryTick)==120,
                  "the held reset restores the whole authored clock, including former performed boundaries");
        }
        check(actual.unchanged() && reference.unchanged() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
              "the disabled Stop and held reset preserve the authored records");
        return;
    }
    if (restore.reset || !signedStereo() || !heldMidi())
        throw std::runtime_error("a disabled rolling capture still renders exact old 140 stereo and MIDI");
    if (test==AuthoredRestoreCase::Locate) {
        const auto located=actual.session.transport().position()+145;
        actual.session.transport().locate(located);
        reference.session.transport().locate(located);
        actual.prime();
        reference.prime();
        std::int64_t expectedCut=0;
        { const auto history=reference.session.beginRender(); expectedCut=history.tick(); }
        Audit audit;
        const auto afterLocate=nativeSlice(output.io);
        referenceSlice();
        const auto fresh=afterLocate.preparation;
        check(afterLocate.valid && fresh && !fresh.tempo && !fresh.reset && fresh.serial!=restore.serial &&
              fresh.boundaryTick==expectedCut && fresh.boundaryTick!=restore.boundaryTick &&
              actual.session.transport().position()==located+blockSize && audit.clean() &&
              std::memcmp(output.wide.data(),expected.wide.data(),sizeof(output.wide))==0,
              "a real Locate discards the unsubmitted old restore cut and captures the new disabled cut");
        auto* selected=actual.session.clips();
        check(!adapter.prepare(*actual.store,restore,local->clockMicros()) &&
              actual.session.clips()==selected && actual.session.spec().externalTempoBpm==140,
              "the owner refuses the old pre-Locate restore and keeps the physically heard clock");
        check(actual.unchanged() && reference.unchanged() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
              "locating and reanchoring do not change the authored arrangement or journal");
        return;
    }
    const auto oldStats=actual.session.graph().stats();
    auto* oldClips=actual.session.clips();
    Session::DriverClock held{};
    if (!actual.session.readDriverClock(held) || !held.playing) throw std::runtime_error("capture the rolling physical sample");
    const auto prepared=adapter.prepare(*actual.store,restore,local->clockMicros());
    const auto* receipt=LinkPlaybackTestAccess::submitted(adapter);
    const auto nominated=actual.session.graph().stats();
    Session::DriverClock afterPrepare{};
    const bool privateNomination=!remote ||
        (nominated.published==oldStats.published+1 && nominated.blocks==oldStats.blocks &&
         nominated.historyCarried==oldStats.historyCarried && actual.session.readDriverClock(afterPrepare) &&
         afterPrepare.sample==held.sample && afterPrepare.revision==held.revision &&
         afterPrepare.streamedFrames==held.streamedFrames);
    check(prepared && privateNomination && receipt && receipt->state()==LinkFirstSlice::State::Waiting &&
          actual.session.spec().externalTempoBpm==140 && actual.session.clips()==oldClips &&
          actual.session.graph().stats().swaps==oldStats.swaps && heldMidi(),
          "successful rolling restoration remains private until a valid disabled slice is heard");
    if (!prepared) throw std::runtime_error("prepare the actual authored restoration: "+actual.session.error());
    if (remote) {
        actual.prime();
        reference.prime();
        std::int64_t expectedCut=0;
        { const auto history=reference.session.beginRender(); expectedCut=history.tick(); }
        const auto expires=restore.capturedMicros+maximumLinkPreparationAge;
        if (!local->enable(true) || !waitForBoth(std::nullopt,false,expires-10000))
            throw std::runtime_error("both genuine SDK participants failed to rediscover before restore expiry");
        LinkCommand newerTempo;
        newerTempo.tempo=160;
        newerTempo.transport=LinkTransport::Play;
        const auto remote160=inspect(*remote,remote->clockMicros(),newerTempo);
        if (!remote160.valid || remote160.tempo!=160 ||
            !waitForBoth(160,true,expires-10000))
            throw std::runtime_error("genuine remote 160 did not converge before restoration expiry");
        Audit audit;
        const auto newer=nativeSlice(output.io);
        referenceSlice();
        const auto fresh=newer.preparation;
        const auto stats=actual.session.graph().stats();
        const auto age=newer.frame.capturedMicros.value_or(0)-restore.capturedMicros;
        std::printf("Real SDK restore supersession: age %lld us, raw %.12f BPM, selected %.12f BPM, receipt %d\n",
                    static_cast<long long>(age),newer.frame.tempo,fresh.tempo.value_or(0),
                    receipt ? static_cast<int>(receipt->state()) : -1);
        check(newer.valid && age>=0 && age<=maximumLinkPreparationAge && newer.frame.enabled &&
              newer.frame.peers==1 && newer.frame.tempo==160 && newer.frame.startStopSync && newer.frame.requestedPlaying &&
              !newer.stopped && newer.frame.capturedMicros &&
              newer.frame.audibleMicros-*newer.frame.capturedMicros==hardwareDelay+microsForFrames(2048) &&
              fresh && fresh.tempo && std::abs(*fresh.tempo-160)<=.801 && fresh.serial!=restore.serial &&
              fresh.generation==restore.generation && fresh.boundaryTick==expectedCut && signedStereo() && heldMidi() &&
              instrument->last.bpm==140 && audit.clean() && actual.session.spec().externalTempoBpm==140 &&
              stats.swaps==oldStats.swaps && stats.historyCarried==oldStats.historyCarried &&
              (!receipt || receipt->state()==LinkFirstSlice::State::Rejected),
              "real peer 160 before any restored slice keeps exact old signed stereo and leaves the restoration unheard");
        if (!fresh || !fresh.tempo || !adapter.prepare(*actual.store,fresh,local->clockMicros()) ||
            !reference.session.setExternalTempoAt(*reference.store,fresh.tempo,expectedCut))
            throw std::runtime_error("prepare the fresh peer and independent performed control");
        actual.prime();
        reference.prime();
        const auto heard=nativeSlice(output.io);
        referenceSlice();
        check(heard.valid && signedStereo() && heldMidi() && instrument->last.bpm==*fresh.tempo,
              "fresh physical 160 agrees with independent signed stereo and the same held MIDI");
        {
            auto history=actual.session.beginRender();
            check(history.bpmAtTick(restore.boundaryTick)==140 && history.bpmAtTick(expectedCut-1)==140 &&
                  history.bpmAtTick(expectedCut)==*fresh.tempo && history.sampleAtTick(expectedCut)==held.sample,
                  "the 160 history retains the actual heard 140 and excludes the unheard 120 restoration");
        }
        (void)local->enable(false);
        (void)remote->enable(false);

        check(actual.unchanged() && reference.unchanged() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
              "restoration and peer election leave the authored Store and journal unchanged");
        return;
    }

    constexpr auto rejectedFrames=blockSize+1;
    std::array<double,2*rejectedFrames> oversized{};
    oversized.fill(.875);
    double* channels[]{oversized.data(),oversized.data()+rejectedFrames};
    AudioIo invalid;
    invalid.frames=rejectedFrames; invalid.numOut=2; invalid.out64=channels;
    Audit audit;
    const auto rejected=nativeSlice(invalid);
    Session::DriverClock after{};
    const auto invalidStats=actual.session.graph().stats();
    check(!rejected.valid && audit.clean() && std::ranges::all_of(oversized,[](double sample){return sample==0;}) &&
          invalidStats.swaps==oldStats.swaps && invalidStats.historyCarried==oldStats.historyCarried &&
          actual.session.readDriverClock(after) && after.sample==held.sample && after.revision==held.revision &&
          after.streamedFrames==held.streamedFrames && after.playing && heldMidi() && instrument->last.bpm==140 &&
          (!receipt || receipt->state()==LinkFirstSlice::State::Waiting),
          "an oversized native callback cannot restore the clock, transfer history or advance the old voice");
    if (!reference.session.setExternalTempoAt(*reference.store,std::nullopt,restore.boundaryTick))
        throw std::runtime_error("prepare the independent authored restoration");
    actual.prime();
    reference.prime();
    const auto heard=nativeSlice(output.io);
    referenceSlice();
    check(heard.valid && !heard.frame.enabled && signedStereo() && heldMidi() && instrument->last.bpm==120 &&
          actual.session.graph().stats().swaps==oldStats.swaps+1 &&
          (!receipt || receipt->state()==LinkFirstSlice::State::Rendered),
          "the first valid disabled slice restores authored PCM and keeps the exact held note");
    (void)adapter.prepare(*actual.store,restore,local->clockMicros());
    check(!actual.session.spec().externalTempoBpm,"the owner settles the physically restored authored clock");
    {
        auto history=actual.session.beginRender();
        check(history.bpmAtTick(restore.boundaryTick-1)==140 && history.bpmAtTick(restore.boundaryTick)==120,
              "valid restoration retains the heard 140 prefix and restores at the actual requested boundary");
    }

    check(actual.unchanged() && reference.unchanged() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
          "rolling authored restoration preserves the Store and journal");
}

void authoredRestoresBeforeFirstSlice() {
    for (const auto test : {AuthoredRestoreCase::Oversized,AuthoredRestoreCase::Locate,AuthoredRestoreCase::Stop})
        authoredRestoreBeforeFirstSlice(test);
}

void retainedSdkPeer(bool withdraw) {
    ColdRetryPage cold;
    const Content content{.loop=std::nullopt,.warpMode="complex",.signedRetrySource=true};
    Project actual(Precision::Float64,120,content), reference(Precision::Float64,120,content);
    auto local=participant(), remote=participant();
    LinkPlayback adapter(actual.session,*local);
    Buffer audioOut(Precision::Float64), expected(Precision::Float64);
    check(local->enableStartStopSync(true) && remote->enableStartStopSync(true) &&
          local->enable(true) && remote->enable(true),
          "open two actual musical Link SDK participants explicitly");
    const auto inspect = [](LinkSession& sdk,const LinkCommand& command=LinkCommand{}) {
        audio::CallbackScope scope;
        return sdk.process({sdk.clockMicros(),0,4},command);
    };
    const auto discoveryDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
    bool joined=false;
    do {
        const auto other=inspect(*remote);
        const auto here=inspect(*local);
        joined=other.peers==1 && here.peers==1;
        if (joined) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now()<discoveryDeadline);
    check(joined,"real peer discovery is already complete before the retained packet is captured");
    if (!joined) throw std::runtime_error("native peers did not discover");

    actual.session.transport().play();
    reference.session.transport().play();
    constexpr std::int64_t hardwareDelay=277;
    constexpr auto change=188*blockSize;
    const auto origin=local->clockMicros()-microsForFrames(change+blockSize)-15000;
    struct Observation { LinkPlayback::Result result; std::int32_t playedLatency; bool clean; };
    const auto drive = [&](std::int64_t at,const LinkCommand& command=LinkCommand{}) {
        Audit audit;
        audio::CallbackScope scope;
        const auto result=adapter.process(audioOut.io,{at,hardwareDelay,4},command);
        return Observation{result,actual.session.graph().renderedLatency(),audit.clean()};
    };
    const auto renderWitness = [&] {
        audio::CallbackScope scope;
        reference.session.process(expected.io);
    };
    const auto sameStereo = [&] {
        return std::memcmp(audioOut.wide.data(),expected.wide.data(),sizeof(audioOut.wide))==0;
    };
    bool oldExact=true, allRealtime=true;
    Observation capture{};
    for (int offset=0;offset<=change;offset+=blockSize) {
        actual.prime();
        reference.prime();
        LinkCommand command;
        if (offset==0) {
            command.transport=LinkTransport::Play;
            command.requestBeat=true;
        }
        if (offset==change) command.tempo=140;
        // The measured packet starts its SDK TTL at the real capture,
        // independently of how long the fixture's preroll took to warm.
        const auto callbackTime=offset==change ? local->clockMicros() : origin+microsForFrames(offset);
        capture=drive(callbackTime,command);
        renderWitness();
        oldExact=oldExact && capture.result.valid && sameStereo() && actual.instrument->last.bpm==120;
        allRealtime=allRealtime && capture.clean;
    }
    const auto packet=capture.result.preparation;
    const auto priorLatency=capture.playedLatency;
    auto* instrument=actual.instrument;
    const auto heldNote=instrument->active;
    const auto held=actual.session.transport().position();
    const auto sameNote = [&] {
        return heldNote && actual.instrument==instrument && actual.instances==1 &&
               instrument->active==heldNote && instrument->ons()==1 && instrument->offs()==0;
    };
    check(oldExact && allRealtime && held==change+blockSize && priorLatency==2048 && sameNote() &&
          audioOut.sample(0,0)>.2 && audioOut.sample(1,0)<-.2,
          "before nomination the actual rendered graph has 2,048 frames and exact signed 120 stereo and MIDI");
    if (!packet || !packet.tempo || packet.captureClock!=LinkPlayback::CaptureClock::Link ||
        capture.result.frame.tempo!=140 || std::abs(*packet.tempo-140)>.701)
        throw std::runtime_error("capture the real native 140 intent");

    LinkPlaybackTestAccess::setRetryProbe(adapter,&cold.probe);
    const bool immediate=adapter.prepare(*actual.store,packet,local->clockMicros());
    const auto worker=retrySourceLifetime(LinkPlaybackTestAccess::privateSource(adapter));
    const bool parked=!immediate && !worker.expired() && cold.entered.try_acquire_for(std::chrono::seconds(10));
    cold.resume.release();
    const bool warmed=parked && cold.finished.try_acquire_for(std::chrono::seconds(10)) &&
                      !cold.timeLimit.load() && cold.firstPageClaims.load()==1;
    check(warmed,"the SDK packet actually times out with page two parked and retains completed page one");
    if (!warmed) return;

    const auto before=actual.session.graph().stats();
    const auto* oldClips=actual.session.clips();
    if (!adapter.prepare(*actual.store,packet,local->clockMicros()))
        throw std::runtime_error("unchanged native retry could not nominate: "+actual.session.error());
    const auto* receipt=LinkPlaybackTestAccess::submitted(adapter);
    if (!receipt) throw std::runtime_error("native retry failed to take the deferred retained branch");
    check(receipt->state()==LinkFirstSlice::State::Waiting && !worker.expired() &&
          actual.session.spec().externalTempoBpm==120 && actual.session.clips()==oldClips &&
          actual.session.graph().stats().published==before.published+1 &&
          actual.session.graph().stats().swaps==before.swaps,
          "native nomination neither changes owner tempo nor touches old graph history");
    LinkPlaybackTestAccess::setRetryProbe(adapter,nullptr);

    const auto expires=packet.capturedMicros+maximumLinkPreparationAge;
    const auto observeTempo = [&](double tempo) {
        while (local->clockMicros()<expires-10000) {
            const auto frame=inspect(*local);
            if (frame.valid && frame.enabled && frame.peers==1 && frame.tempo==tempo && frame.requestedPlaying)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    if (!observeTempo(140)) throw std::runtime_error("native 140 did not settle in the real peer group");
    if (withdraw) {
        LinkCommand next;
        next.tempo=160;
        next.transport=LinkTransport::Play;
        (void)inspect(*remote,next);
        if (!observeTempo(160)) throw std::runtime_error("remote 160 did not propagate before the original expiry");
    }
    actual.prime();
    const auto decisiveStamp=local->clockMicros();
    const auto decisive=drive(decisiveStamp);
    // The independent renderer is still on this exact physical sample.
    // Its owner work must not consume the actual packet's capture lifetime.
    if (!withdraw && !reference.session.setExternalTempoAt(*reference.store,packet.tempo,packet.boundaryTick))
        throw std::runtime_error("prepare the independent performed 140 reference");
    reference.prime();
    renderWitness();
    const auto heardState=receipt->state();
    const auto physicalOffset=decisive.result.frame.audibleMicros-decisiveStamp;
    const auto age=decisiveStamp-packet.capturedMicros;
    check(decisive.result.valid && decisive.result.frame.enabled && decisive.result.frame.peers==1 &&
          decisive.result.frame.requestedPlaying && decisive.result.frame.tempo==(withdraw ? 160 : 140) &&
          decisive.result.frame.capturedMicros==decisiveStamp && age>=0 && age<=maximumLinkPreparationAge &&
          physicalOffset==hardwareDelay+microsForFrames(priorLatency) && physicalOffset==42944 &&
          decisive.playedLatency==priorLatency,
          "actual SDK capture uses the prior physically played compensation and hardware latency exactly once");
    std::printf("SDK %s at %lld: raw %.9g, packet age %lld us, physical delay %lld us, receipt %u\n",
                withdraw ? "remote withdrawal" : "warm election",static_cast<long long>(held),
                decisive.result.frame.tempo,static_cast<long long>(age),static_cast<long long>(physicalOffset),
                static_cast<unsigned>(heardState));
    if (!withdraw) {
        check(heardState==LinkFirstSlice::State::Rendered && sameStereo() && sameNote() && decisive.clean &&
              instrument->last.bpm==*packet.tempo && !decisive.result.preparation &&
              actual.session.graph().stats().swaps==before.swaps+1 &&
              actual.session.spec().externalTempoBpm==120,
              "unchanged live SDK intent elects the warm worker once with exact first stereo and held MIDI");
        check(!adapter.prepare(*actual.store,packet,local->clockMicros()) &&
              actual.session.spec().externalTempoBpm==packet.tempo &&
              sameRetrySource(worker,retrySourceLifetime(actual.session.clips())),
              "owner promotion consumes that native Rendered receipt without replaying the old packet");
    } else {
        const auto fresh=decisive.result.preparation;
        const auto after=actual.session.graph().stats();
        check(heardState==LinkFirstSlice::State::Rejected && sameStereo() && sameNote() && decisive.clean &&
              instrument->last.bpm==120 && after.swaps==before.swaps && after.historyCarried==before.historyCarried &&
              actual.session.spec().externalTempoBpm==120 && actual.session.clips()==oldClips &&
              fresh && fresh.serial!=packet.serial && fresh.generation==packet.generation &&
              fresh.captureClock==LinkPlayback::CaptureClock::Link && fresh.tempo && std::abs(*fresh.tempo-160)<=.801,
              "the real remote command revokes before candidate readiness or history and the old signed stereo remains exact");
        if (!fresh || !fresh.tempo) throw std::runtime_error("missing fresh native 160 intent");
        if (!adapter.prepare(*actual.store,fresh,local->clockMicros()) ||
            !reference.session.setExternalTempoAt(*reference.store,fresh.tempo,fresh.boundaryTick))
            throw std::runtime_error("prepare the fresh actual and independent performed clock");
        actual.prime();
        reference.prime();
        const auto next=drive(local->clockMicros());
        renderWitness();
        check(next.result.valid && next.clean && sameStereo() && sameNote() &&
              instrument->last.bpm==*fresh.tempo && actual.session.clips()->underrunSamples()==0,
              "first physical output of the fresh native intent matches independent signed stereo and held MIDI");
        {
            auto timing=actual.session.beginRender();
            check(timing.valid() && timing.bpmAtTick(packet.boundaryTick)==120 &&
                  timing.bpmAtTick(fresh.boundaryTick-1)==120 && timing.bpmAtTick(fresh.boundaryTick)==*fresh.tempo &&
                  timing.sampleAtTick(fresh.boundaryTick)==held,
                  "fresh native performed history excludes the rejected 140 and retains the exact old-clock cut");
        }
        (void)actual.session.graph().collect();
        check(worker.expired(),"the first fresh physical announcement permits collection of the rejected worker");
    }
    check(actual.unchanged() && reference.unchanged() && actual.sqlOnCallback==0 && reference.sqlOnCallback==0,
          "native election and withdrawal preserve the authored Store on both controls");
    check(local->enable(false) && remote->enable(false),"close both actual SDK participants");
}

void suppliedLinkOffers() {
    for (const auto authority : {RetryAuthority::OfferPlays, RetryAuthority::OfferExpires,
                                 RetryAuthority::OfferWithdraws, RetryAuthority::OfferRefresh})
        privateLinkSourceRetry(authority);
}

void linkCompensationRoutes() {
    privateLinkSourceRetry(RetryAuthority::OfferSameRoute);
    privateLinkSourceRetry(RetryAuthority::OfferChangedRoute);
}

void retainedSdkPeers() {
    retainedSdkPeer(false);
    retainedSdkPeer(true);
}

void peers() {
    Project project(Precision::Float32);
    auto local = participant(), remote = participant();
    LinkPlayback playback(project.session, *local);
    Buffer buffer(Precision::Float32);
    check(local->enableStartStopSync(true) && remote->enableStartStopSync(true) &&
          local->enable(true) && remote->enable(true), "explicit --peers opens two actual SDK participants");
    LinkPlayback::Result result;
    LinkFrame other;
    const auto process = [&] {
        const LinkBuffer timing{local->clockMicros(), 4000, 4};
        { audio::CallbackScope callback;
          other = remote->process(timing);
          result = playback.process(buffer.io, timing); }
        if (result.preparation) {
            if (!playback.prepare(*project.store, result.preparation, local->clockMicros()))
                throw std::runtime_error("prepare real peer consumer");
            project.prime();
        }
    };
    const auto poll = [&](auto predicate) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        do { process(); if (predicate()) return true;
             std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    const bool joined = poll([&] { return result.frame.peers == 1 && other.peers == 1; });
    check(joined, "real SDK discovery reaches the actual native playback consumer");
    if (joined) {
        LinkCommand tempo; tempo.tempo = 123;
        { audio::CallbackScope callback; (void)remote->process({remote->clockMicros(), 4000, 4}, tempo); }
        check(poll([&] { return std::abs(result.frame.tempo - 123) < .001 &&
            project.session.spec().externalTempoBpm && std::abs(*project.session.spec().externalTempoBpm - 123) < .001; }),
            "real peer tempo causes owner preparation of the native playback generation");
        LinkCommand play; play.transport = LinkTransport::Play; play.requestBeat = true;
        { audio::CallbackScope callback; (void)remote->process({remote->clockMicros(), 4000, 4}, play); }
        const bool started = poll([&] { return result.started; });
        check(started, "actual remote SDK start reaches the native Session");
        if (started) {
            const auto offset = static_cast<int>(std::clamp<std::int64_t>(std::llround(
                static_cast<double>(result.frame.launchMicros - result.frame.audibleMicros) * rate / 1000000), 0, 64));
            check(result.startOffset == offset && buffer.silent(0, offset) && buffer.sounds(offset, 64),
                  "actual SDK launch timestamp including physical and graph latency matches both native PCM onsets");
        }
        LinkCommand stop; stop.transport = LinkTransport::Stop;
        { audio::CallbackScope callback; (void)remote->process({remote->clockMicros(), 4000, 4}, stop); }
        check(poll([&] { return result.stopped; }) && project.instrument->active == 0,
              "actual remote SDK stop releases the native instrument");
        check(project.instances == 1 && project.unchanged(),
              "real peer performance preserves device ownership and authored project/history");
    }
    check(local->enable(false) && remote->enable(false), "owner closes both explicit SDK participants");
}
void decodedPagedRefresh() {
    auto& cache = audio::defaultDecodeCache();
    struct RestoreLimits {
        audio::DecodeCache& cache;
        audio::DecodeCacheLimits previous;
        ~RestoreLimits() { cache.setLimits(previous); }
    } limits{cache,cache.limits()};
    // This fixture uses two small media files in the default Session decoder.
    cache.setLimits({limits.previous.maxBytes,1u << 20});
    mixedFirstLink(MixedIngress::DecodedStable);
    mixedFirstLink(MixedIngress::DecodedRewrite);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc==2 && std::string_view(argv[1])=="--mixed-link-resident-repitch-refusal") {
            for (const auto arm : {ResidentRePitchRefusal::Rolling,ResidentRePitchRefusal::Dormant,
                                   ResidentRePitchRefusal::ClockGap,ResidentRePitchRefusal::StoppedDormant})
                residentRePitchLinkFallback(arm);
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc==2 && std::string_view(argv[1])=="--mixed-link-active-resident-pair") {
            for (const auto arm : {PairLinkCase::Continue,PairLinkCase::QueuedStop,PairLinkCase::NaturalEnd,
                                   PairLinkCase::FirstActive,PairLinkCase::SecondActive,PairLinkCase::LatePeer})
                mixedActiveResidentPairLink(arm);
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc==2 && std::string_view(argv[1])=="--mixed-link-active-native") {
            mixedActiveNativeLink(false,HeldRawLinkBacking::Resident);
            mixedActiveNativeLink(true,HeldRawLinkBacking::Resident);
            mixedActiveNativeLink(false,HeldRawLinkBacking::RetainedPages);
            mixedActiveNativeLink(true,HeldRawLinkBacking::RetainedPages);
            mixedActiveNativeLink(false,HeldRawLinkBacking::RetainedPages,HeldRawLinkMutation::BeforePreparation);
            mixedActiveNativeLink(false,HeldRawLinkBacking::RetainedPages,HeldRawLinkMutation::DuringRealization);
            mixedActiveNativeLink(false,HeldRawLinkBacking::StreamingPages);
            mixedActiveNativeLink(true,HeldRawLinkBacking::StreamingPages);
            mixedActiveNativeLink(false,HeldRawLinkBacking::ColdStreamingPages);
            mixedActiveNativeLink(false,HeldRawLinkBacking::RewrittenStreamingPages);
            mixedActiveNativeLink(false,HeldRawLinkBacking::StreamingPages,HeldRawLinkMutation::None,317);
            mixedActiveNativeLink(true,HeldRawLinkBacking::StreamingPages,HeldRawLinkMutation::None,317);
            mixedActiveNativeLink(false,HeldRawLinkBacking::StreamingPages,HeldRawLinkMutation::BeforePreparation,317);
            mixedActiveNativeLink(false,HeldRawLinkBacking::ColdStreamingPages,HeldRawLinkMutation::None,4771);
            mixedActiveNativeLink(false,HeldRawLinkBacking::RewrittenStreamingPages,HeldRawLinkMutation::None,4771);
            mixedDormantStreamingLink();
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--decoded-paged-refresh") {
            decodedPagedRefresh();
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--paged-bank-refresh") {
            mixedFirstLink(MixedIngress::PagedStable);
            mixedFirstLink(MixedIngress::PagedRewrite);
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--mixed-link-paged-native") {
            mixedNativePagedLinkElections();
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--mixed-link-two") {
            for (const auto ingress : {MixedIngress::Idle,MixedIngress::Slots,MixedIngress::Gain})
                mixedFirstLink(ingress,true);
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--mixed-link-election") {
            mixedFirstLink(MixedIngress::Idle);
            mixedFirstLink(MixedIngress::Slots);
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--authored-restore-peers") {
            authoredRestoreBeforeFirstSlice(AuthoredRestoreCase::SdkRejoin);
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--authored-restore") {
            authoredRestoresBeforeFirstSlice();
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--fresh-link") {
            freshLinkPrepares();
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--sdk-retained-peer") {
            retainedSdkPeers();
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--equal-total-pdc") {
            linkCompensationRoutes();
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--supplied-offer") {
            suppliedLinkOffers();
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--late-retained-store") {
            privateLinkSourceRetry(RetryAuthority::LateStore);
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--late-retained-serial") {
            privateLinkSourceRetry(RetryAuthority::LateSerial);
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--withdraw-to-heard") {
            privateLinkSourceRetry(RetryAuthority::WithdrawUnsubmitted);
            privateLinkSourceRetry(RetryAuthority::WithdrawCold);
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--retry-worker") {
            privateLinkSourceRetries();
            std::printf("%d checks, %d failures\n", checks, failures);
            return failures ? 1 : 0;
        }
        transportStopPriority();
        transportStopKeepsUnheardTrigger();
        transportStopSettlesDueQuarterFade();
        mixedFirstLink(MixedIngress::Idle);
        mixedFirstLink(MixedIngress::Slots);
        mixedNativePagedLinkElections();
        mixedFirstLink(MixedIngress::PagedStable);
        mixedFirstLink(MixedIngress::PagedRewrite);
        decodedPagedRefresh();
        launchStop(); preparation(); latencyBoundary(); continuity(); warpedLoopFollowsPeerTempo("re-pitch");
        warpedLoopFollowsPeerTempo("complex"); delayedPageAtLinkBoundary();
        privateLinkSourceRetries(); suppliedLinkOffers(); linkCompensationRoutes(); freshLinkPrepares(); optOutAndValidation(); drift();
        pendingLaunchUpdates(); restartClearsPerformedHistory(); cancelPendingIntent();
        authoredRestoresBeforeFirstSlice(); captureTimeAdmission(); sdkCaptureExpiry(); slowOwnerAndLoops(); repeatedLocalPlay(); localPlayCancelsPendingPeerStop();
        distantLaunchReadiness();
        performedHistoryLoopRepair(); backwardSeekRepair(); fractionalPerformedRepair(); fractionalPerformedPrefixPhase();
        if (argc == 2 && std::string_view(argv[1]) == "--peers") {
            peers();
            retainedSdkPeers();
            authoredRestoreBeforeFirstSlice(AuthoredRestoreCase::SdkRejoin);
        }
    } catch (const std::exception& error) {
        ++failures; std::printf("EXCEPTION: %s\n", error.what());
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
