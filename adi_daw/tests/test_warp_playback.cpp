// SPDX-License-Identifier: AGPL-3.0-or-later
#include "replace_operator_new.hpp"
#include "temp_directory.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/progressive_decode.hpp"
#include "adi/audio/transients.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_timing_cache.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/session.hpp"
#include "adi/ui/window_state.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/engine/warp_clip_player.hpp"
#include "adi/engine/warp_projection.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/clip_commands.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/edit_plan.hpp"
#include "adi/textproj_store.hpp"
#include "adi/textproj.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <functional>
#include <numeric>
#include <numbers>
#include <optional>
#include <stop_token>
#include <string_view>
#include <thread>
namespace {std::atomic<unsigned> callbackAllocations{0};}
void adi::test::countReplacedNew() noexcept{if(adi::audio::onAudioThread)++callbackAllocations;}
namespace {
using namespace adi;using namespace adi::engine;constexpr std::int64_t q=textproj::kPPQ;
int checks=0,failures=0;
void check(bool ok,const char* text){++checks;if(!ok){++failures;std::printf("FAIL %s\n",text);}}
struct Fixture {
    test::TempDirectory temporary{"warp_playback","project"};std::unique_ptr<Store> store;Session session;
    explicit Fixture(std::uint32_t sourceRate=48000) {
        StoreError error{};store=Store::createEmpty(temporary.path()/"song.adi",error);if(!store)throw std::runtime_error(toString(error));
        const auto frames=sourceRate/4;std::vector<float> input(static_cast<std::size_t>(frames)*2);
        for(std::uint32_t frame=0;frame<frames;++frame)for(std::size_t channel=0;channel<2;++channel)
            input[static_cast<std::size_t>(frame)*2+channel]=static_cast<float>(0.25*std::sin(2*std::numbers::pi*(channel==0?440:660)*frame/sourceRate));
        {audio::WavWriter writer(temporary.path()/"source.wav",sourceRate,2,audio::WavFormat::Float32);writer.write(input.data(),frames);writer.close();}
        auto& db=store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Warp'),(9,'master','Main');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'warp-source','source.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'audio',0,5765760)");
        {SQLite::Statement row(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode) VALUES(7,1,?,1,'complex')");row.bind(1,frames);row.exec();}
        const auto markers=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{frames,q}},frames);
        {SQLite::Statement row(db,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");row.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size()));row.exec();}
        db.exec("INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns) VALUES(7,0,250000000,0,250000000)");
    }
    void load(Precision width, audio::ProgressiveDecoder* decoder = nullptr) {
        SessionSpec spec{2,48000,1024};spec.precision=width;session.graph().setFadeFrames(0);
        spec.progressiveDecoder=decoder;
        if(!session.load(*store,{},spec))throw std::runtime_error(session.error());
        session.transport().locate(0);session.transport().play();
    }
    std::vector<double> render(std::size_t frames,Precision width,std::size_t blockFrames = 1024) {
        std::vector<double> result(frames*2);std::array<float,2048> narrow{};std::array<double,2048> wide{};
        float* out[]={narrow.data(),narrow.data()+1024};double* out64[]={wide.data(),wide.data()+1024};
        // Compare Arrangement frames at their compensated output positions,
        // including when a seek or play starts the source delay pipeline.
        const auto* graph=session.graph().currentGraph();
        const auto delay=graph?graph->latencySamples():0;
        const auto preroll=static_cast<std::size_t>(std::max<std::int64_t>(0,delay-session.transport().streamedFrames()));
        const auto rawFrames=frames+preroll;
        for(std::size_t first=0;first<rawFrames;) {
            const auto count=static_cast<std::int32_t>(std::min(blockFrames,rawFrames-first));
            if(!session.clips()->prime(std::chrono::seconds(5)))throw std::runtime_error("prime warped project");
            AudioIo io;io.frames=count;io.numOut=2;if(width==Precision::Float64)io.out64=out64;else io.out=out;
            {audio::CallbackScope scope;session.process(io);}
            for(std::size_t channel=0;channel<2;++channel)for(std::int32_t frame=0;frame<count;++frame) {
                const auto position=first+static_cast<std::size_t>(frame);
                if(position>=preroll)
                    result[(position-preroll)*2+channel]=width==Precision::Float64?wide[channel*1024+static_cast<std::size_t>(frame)]:narrow[channel*1024+static_cast<std::size_t>(frame)];
            }
            first+=static_cast<std::size_t>(count);
        }
        return result;
    }
};
void modesAndLoops() {
    for(const auto width:{Precision::Float32,Precision::Float64})for(const auto* mode:{"beats","tones","texture","re-pitch","complex","complexPro"}) {
        Fixture f;
        {SQLite::Statement row(f.store->db(),"UPDATE audio_clips SET warp_mode=?");row.bind(1,mode);row.exec();}
        if(std::string_view(mode)=="re-pitch")
            f.store->db().exec("UPDATE audio_clips SET transpose_semis=7 WHERE clip_id=7");
        f.load(width);const auto output=f.render(26000,width);
        if(!f.session.problems().empty())std::printf("mode %s: %s\n",mode,f.session.problems().front().c_str());
        check(f.session.problems().empty(),"actual Session loads every stored warp mode at either native precision");
        if(std::string_view(mode)=="re-pitch")
            check(f.store->db().execAndGet("SELECT transpose_semis FROM audio_clips WHERE clip_id=7").getDouble()==7,
                  "Re-Pitch plays without discarding transposition stored for the other modes");
        double power=0;bool finite=true;
        for(std::size_t frame=18000;frame<22000;++frame){power+=output[frame*2]*output[frame*2];finite=finite && std::isfinite(output[frame*2]);}
        check(finite && power>1,"heard warped PCM continues beyond the old unwarped source-end pin");
        check(std::all_of(output.begin()+48000,output.end(),[](double value){return value==0;}) &&
              f.session.clips()->underrunSamples()==0,"warped clip ends at its projected timeline boundary without underruns");
        f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,length_ticks=11531520");
        check(f.session.refresh(*f.store),"refresh a source musical loop on a warped clip");
        f.session.transport().locate(0);const auto looped=f.render(48000,width);
        check(std::equal(looped.begin(),looped.begin()+48000,looped.begin()+48000),"warped loop uses musical bounds rather than old physical loop pins");
    }
}
std::array<float,2048> hearWarpHead(Session& session) {
    session.transport().locate(0);session.transport().play();
    if(!session.clips()->prime(std::chrono::seconds(60)))throw std::runtime_error("prime warped audio");
    std::array<float,2048> samples{};
    float* channels[]={samples.data(),samples.data()+1024};
    AudioIo io;io.frames=1024;io.numOut=2;io.out=channels;
    {audio::CallbackScope scope;session.process(io);}
    return samples;
}
// Only the prepared-cache case redirects staging. All other test directories
// are claimed before or after this process-local override.
class ScopedWarpTemp {
    using Char = std::filesystem::path::value_type;
public:
    ScopedWarpTemp(const Char* name,const std::filesystem::path& root) : name_(name) {
#if defined(_WIN32)
        wchar_t* value = nullptr;
        std::size_t size = 0;
        if (_wdupenv_s(&value,&size,name_) != 0) throw std::runtime_error("read test Warp temp root");
        const std::unique_ptr<wchar_t,decltype(&std::free)> owned(value,std::free);
        if (owned) saved_ = owned.get();
        if (_wputenv_s(name_,root.c_str()) != 0) throw std::runtime_error("set test Warp temp root");
#else
        if (const auto* value = std::getenv(name_)) saved_ = value;
        if (setenv(name_,root.c_str(),1) != 0) throw std::runtime_error("set test Warp temp root");
#endif
    }
    ~ScopedWarpTemp() {
#if defined(_WIN32)
        (void)_wputenv_s(name_,saved_ ? saved_->c_str() : L"");
#else
        if (saved_) (void)setenv(name_,saved_->c_str(),1);
        else (void)unsetenv(name_);
#endif
    }
    ScopedWarpTemp(const ScopedWarpTemp&) = delete;
    ScopedWarpTemp& operator=(const ScopedWarpTemp&) = delete;

private:
    const Char* const name_;
    std::optional<std::filesystem::path::string_type> saved_;
};

constexpr std::uint32_t reverseSourceStart = 263, reverseSourceFrames = 32768;
constexpr std::int64_t reverseOutputFrames = 40960, reverseOrigin = 1379, reversePageFrames = 8192;
constexpr std::int32_t reverseBlockFrames = 257;

struct ReverseRatio { std::uint32_t output, source; };
constexpr ReverseRatio reverseFiveToFour{5,4}, reverseSixToFive{6,5}, reverseFourToFive{4,5}, reverseSevenToFive{7,5};

struct SavedReverseAudition {
    test::TempDirectory files{"warp_playback","saved_reverse"};
    std::unique_ptr<Store> store;
    const std::int64_t begin, end;
    const std::uint32_t rate;
    SavedReverseAudition(std::int64_t offset, std::int64_t duration, std::uint32_t sourceLength, int channelMode = 0,
                         bool changedDiscarded = false, std::uint32_t sampleRate = 48000,
                         ReverseRatio ratio = reverseFiveToFour, const char* warpMode = "complex",
                         double transpose = 0, double formantShift = 0)
        : begin(reverseOrigin+offset), end(begin+duration), rate(sampleRate) {
        const auto rendered = static_cast<std::int64_t>(sourceLength/ratio.source*ratio.output);
        const auto wav = files.path()/"source.wav";
        std::vector<float> stereo(static_cast<std::size_t>(reverseSourceStart+sourceLength)*2,.8125f);
        for (std::uint32_t frame=0; frame<sourceLength; ++frame) {
            const auto at = static_cast<std::size_t>(reverseSourceStart+frame)*2;
            const auto time = static_cast<double>(frame);
            stereo[at] = static_cast<float>(.32*std::cos(.051*time)+(frame>=821 && frame<863 ? .19 : 0));
            stereo[at+1] = static_cast<float>(-.23*std::cos(.037*time+.22)-(frame>=1121 && frame<1162 ? .14 : 0));
            if (changedDiscarded && channelMode != 0) {
                const auto other = channelMode == 1 ? 1u : 0u;
                const auto nearby = channelMode == 1 ? .052 : .038;
                stereo[at+other] = static_cast<float>(.39*std::cos(nearby*time+.7)+.16*std::sin(.041*time));
            }
        }
        {
            audio::WavWriter writer(wav,rate,2,audio::WavFormat::Float32);
            writer.write(stereo.data(),reverseSourceStart+sourceLength);
            writer.close();
        }
        const auto identity = media::blake3File(wav);
        if (!identity) throw std::runtime_error("hash the saved reverse WAV");

        StoreError error{};
        const auto project = files.path()/"song.adi";
        store = Store::createEmpty(project,error);
        if (!store) throw std::runtime_error(toString(error));
        {
            auto& db = store->db();
            SQLite::Statement projectRow(db,"INSERT INTO project(id,name,sample_rate) VALUES(1,'Reverse excerpt',?)");
            projectRow.bind(1,rate);
            projectRow.exec();
            db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Reverse'),(9,'master','Main');"
                    "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
            SQLite::Statement mediaRow(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                                         " VALUES(1,?,'source.wav','wav',?,2,?)");
            mediaRow.bind(1,identity.hex);
            mediaRow.bind(2,rate);
            mediaRow.bind(3,reverseSourceStart+sourceLength);
            mediaRow.exec();
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks)"
                                     " VALUES(7,1,'audio',?,?)");
            clip.bind(1,tick(reverseOrigin));
            clip.bind(2,tick(rendered));
            clip.exec();
            const auto markers = audio::writeWarpMap(
                std::array{WarpMarker{0,0},WarpMarker{sourceLength,tick(rendered)}},sourceLength);
            if (!markers) throw std::runtime_error("write the endpoint-only reverse map");
            SQLite::Statement audioRow(db,"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,"
                                         "warp_enabled,warp_mode,warp_markers,reverse,channel_mode,transpose_semis,formant_shift) "
                                         "VALUES(7,1,?,?,1,?,?,1,?,?,?)");
            audioRow.bind(1,reverseSourceStart);
            audioRow.bind(2,sourceLength);
            audioRow.bind(3,warpMode);
            audioRow.bind(4,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
            audioRow.bind(5,channelMode);
            audioRow.bind(6,transpose);
            audioRow.bind(7,formantShift);
            audioRow.exec();
        }
        const std::array<std::int64_t,1> tracks{1};
        const auto scope = edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,tick(3*rate)});
        edit_plan::Options options;
        options.policy.automationFollowsClips = false;
        if (offset+duration != rendered) {
            const auto resize = edit_plan::prepareResizeEnd(*store,scope,
                {7,{0,tick(reverseOrigin)+tick(offset+duration)}},options);
            if (!resize.ok) throw std::runtime_error(resize.error);
            const auto committed = clip_edit::commitPrepared(*store,resize);
            if (!committed.ok) throw std::runtime_error(committed.error);
        }
        if (offset > 0) {
            const auto trim = edit_plan::prepareTrim(*store,scope,{7,{0,tick(reverseOrigin)+tick(offset)}},options);
            if (!trim.ok) throw std::runtime_error(trim.error);
            const auto committed = clip_edit::commitPrepared(*store,trim);
            if (!committed.ok) throw std::runtime_error(committed.error);
        }
        const auto saved = files.path()/"reopened.adi";
        if (!store->saveAs(saved).ok) throw std::runtime_error("save the reverse audition under a new name");
        store.reset();
        store = Store::open(saved,error);
        if (!store) throw std::runtime_error(toString(error));
        SQLite::Statement settings(store->db(),"SELECT channel_mode,warp_mode,transpose_semis,formant_shift FROM audio_clips WHERE clip_id=7");
        check(settings.executeStep() && settings.getColumn(0).getInt()==channelMode &&
                  settings.getColumn(1).getString()==warpMode && settings.getColumn(2).getDouble()==transpose &&
                  settings.getColumn(3).getDouble()==formantShift,
              "Save As reopens the exact saved channel, Warp, transpose and formant settings");
        SQLite::Statement row(store->db(),"SELECT pos_ticks,length_ticks,content_offset_ticks FROM clips WHERE id=7");
        check(row.executeStep() && row.getColumn(0).getInt64()==tick(reverseOrigin)+tick(offset) &&
                  row.getColumn(1).getInt64()==tick(offset+duration)-tick(offset) &&
                  row.getColumn(2).getInt64()==tick(offset),
              "reopened Resize End and Trim retain the exact authored reverse aperture");
    }

    std::int64_t tick(std::int64_t sample) const {
        const auto framesPerQuarter = rate/2;
        return (sample*q+framesPerQuarter/2)/framesPerQuarter;
    }

    std::int64_t pageFrames() const { return (reversePageFrames*rate+47999)/48000; }

    void load(Session& session, std::int64_t seek, bool prepared = false) {
        SessionSpec spec{2,static_cast<double>(rate),reverseBlockFrames};
        spec.synchronousClipReads = prepared;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{},spec)) throw std::runtime_error(session.error());
        session.transport().locate(seek);
    }
};

struct ReversePageAudit {
    std::atomic<std::uint64_t> pages{0};
    std::atomic<bool> attached{false}, hold{false};
    std::atomic<std::int64_t> waitingPage{-1};
    std::int64_t blockedPage = -1;
    ClipPlayback::RequestSnapshotProbeForTest probe{this,
        [](void* context,std::int64_t) noexcept {
            static_cast<ReversePageAudit*>(context)->attached.store(true,std::memory_order_release);
        },nullptr,
        [](void* context,std::int64_t,std::int64_t page) noexcept {
            auto& self = *static_cast<ReversePageAudit*>(context);
            if ((self.blockedPage >= 0 && self.blockedPage != page) ||
                !self.hold.load(std::memory_order_acquire)) return;
            self.waitingPage.store(page,std::memory_order_release);
            self.hold.wait(true,std::memory_order_acquire);
        },
        [](void* context,std::int64_t,std::int64_t page,bool claimed) noexcept {
            if (!claimed) return;
            const auto bit = page>=0 && page<63 ? std::uint64_t{1}<<page : std::uint64_t{1}<<63;
            static_cast<ReversePageAudit*>(context)->pages.fetch_or(bit,std::memory_order_relaxed);
        }};

    void release() noexcept {
        hold.store(false,std::memory_order_release);
        hold.notify_all();
    }
};

template<class Predicate>
void waitForReversePageWorker(Predicate ready) {
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while (!ready()) {
        if (std::chrono::steady_clock::now()>=deadline) throw std::runtime_error("reverse worker did not reach the page rendezvous");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

bool reverseSourcesReady(Session& session, std::int64_t at, std::int32_t frames) {
    const audio::CallbackScope callback;
    return session.beginRender().sourcesReadyAt(at,frames,false);
}

void waitForReverseSources(Session& session, std::int64_t at, std::int32_t frames) {
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while (!reverseSourcesReady(session,at,frames)) {
        if (std::chrono::steady_clock::now()>=deadline) throw std::runtime_error("reverse audition pages did not become ready");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

using ReverseStereo = std::array<float,2>;

bool sameReverseStereo(const ReverseStereo& left, const ReverseStereo& right) {
    return std::bit_cast<std::uint32_t>(left[0])==std::bit_cast<std::uint32_t>(right[0]) &&
           std::bit_cast<std::uint32_t>(left[1])==std::bit_cast<std::uint32_t>(right[1]);
}

std::vector<ReverseStereo> renderReverseAudition(Session& session, std::int32_t frames, bool prepared = false) {
    std::array<float,reverseBlockFrames> left{},right{};
    float* out[]{left.data(),right.data()};
    std::vector<ReverseStereo> pcm(static_cast<std::size_t>(frames));
    for (std::int32_t from=0; from<frames;) {
        const auto count = std::min(reverseBlockFrames,frames-from);
        if (prepared && !session.clips()->primeAt(session.transport(),std::chrono::seconds(10)))
            throw std::runtime_error("prime current prepared reverse block");
        {
            const audio::CallbackScope callback;
            session.process(AudioIo{out,nullptr,2,0,count,0});
        }
        for (std::size_t frame=0; frame<static_cast<std::size_t>(count); ++frame)
            pcm[static_cast<std::size_t>(from)+frame] = {left[frame],right[frame]};
        from+=count;
    }
    return pcm;
}

void savedReverseAffineAudition() {
    struct PrefixCase { ReverseRatio ratio; std::uint64_t prefix; };
    constexpr std::array prefixes{PrefixCase{reverseSixToFive,5376},PrefixCase{reverseFourToFive,3081},
                                  PrefixCase{reverseSevenToFive,6622}};
    constexpr auto modes = std::array{audio::WarpMode::Complex,audio::WarpMode::ComplexPro};
    for (const auto mode : modes) for (const auto rate : {44100u,48000u}) for (const auto& [ratio,prefix] : prefixes) {
        audio::WarpRenderPlan plan;
        plan.outputRate = rate;
        plan.sourceFrames = 8195;
        plan.mode = mode;
        const auto end = plan.sourceFrames/ratio.source*ratio.output;
        plan.anchors = {{0,0},{plan.sourceFrames,end}};
        const auto accepts = [&](std::uint32_t sourceRate) {
            return audio::canRenderReversedAffineR3Prefix(plan,sourceRate,2,plan.anchors.back().outputFrame-prefix,prefix);
        };
        check(accepts(rate) && !accepts(rate==44100 ? 48000u : 44100u),
              "the smallest exact source is admissible only at matching input and output rates");
        if (ratio.output != 4) {
            const auto oldMode = std::fegetround();
            const bool changed = std::fesetround(FE_DOWNWARD)==0;
            unsigned rawReads = 0;
            const audio::WarpPcmReader reader{&rawReads,[](void* context,std::uint64_t,float*,std::uint32_t) {
                ++*static_cast<unsigned*>(context);
            }};
            std::array<float,2> untouched{.125f,-.875f};
            const bool shortReady = audio::canRenderReversedAffineR3Prefix(plan,rate,2,end-2048,2048);
            const bool wideReady = accepts(rate);
            const bool wideRendered = audio::renderReversedAffineR3Prefix(plan,reader,rate,2,end-prefix,untouched);
            const bool restored = std::fesetround(oldMode)==0;
            check(changed && restored && shortReady && !wideReady && !wideRendered &&
                  rawReads==0 && untouched==std::array<float,2>{.125f,-.875f},
                  "directed rounding keeps short 6:5 and 7:5 admission and refuses the wider worker prefix before I/O");
        }
        ++plan.anchors.back().outputFrame;
        check(!accepts(rate),"a saved endpoint one frame off an exact ratio is refused");
        plan.sourceFrames = 8196;
        plan.anchors.back() = {plan.sourceFrames,end};
        check(!accepts(rate),"a fractional five-frame source group cannot enter the exact ratio route");
    }
    audio::WarpRenderPlan pro;
    pro.outputRate = 48000;
    pro.sourceFrames = 32780;
    pro.mode = audio::WarpMode::ComplexPro;
    const auto admitsPro = [&](ReverseRatio ratio, std::uint32_t rate = 48000, std::uint16_t channels = 2) {
        const auto end = pro.sourceFrames/ratio.source*ratio.output;
        pro.anchors = {{0,0},{pro.sourceFrames,end}};
        return audio::canRenderReversedAffineR3Prefix(pro,rate,channels,end-192,192);
    };
    check(admitsPro(reverseFiveToFour) && admitsPro(reverseSevenToFive) &&
              admitsPro(reverseSixToFive) && admitsPro(reverseFourToFive) && !admitsPro(reverseFiveToFour,48000,1),
          "Complex Pro admits the certified stereo ratios");
    pro.outputRate = 96000;
    check(!admitsPro(reverseFiveToFour,96000), "the affine Complex Pro route refuses 96 kHz");
    pro.outputRate = 48000;
    pro.transposeSemis = 3;
    check(!admitsPro(reverseFiveToFour), "custom Complex Pro transpose uses the prepared route");
    pro.transposeSemis = 0;
    pro.formantScale = 1.25;
    check(!admitsPro(reverseFiveToFour), "custom Complex Pro formant uses the prepared route");
    struct Case {
        std::int64_t offset, duration;
        bool bounded;
        std::uint32_t sourceLength = reverseSourceFrames;
        std::uint32_t rate = 48000;
        ReverseRatio ratio = reverseFiveToFour;
        const char* warpMode = "complex";
        double transpose = 0, formantShift = 0;
    };
    const auto silent = [](const ReverseStereo& sample) { return sample[0]==0 && sample[1]==0; };
    for (const auto& c : {Case{40897,63,true},Case{38912,192,true},Case{40585,257,true},
                        Case{39900,512,true},Case{38912,2048,true},Case{38911,192,true},
                        Case{35103,5857,true},Case{35102,5858,false},Case{35102,192,false},
                        Case{0,reverseOutputFrames,false},Case{40585,257,true,32768,44100},
                        Case{38912,2048,true,32768,44100},Case{31643,5857,true,30000,44100},
                        Case{32142,5858,false,30400,44100},
                        Case{32256,5376,true,31360,44100,reverseSixToFive},
                        Case{35580,5376,true,34130,48000,reverseSixToFive},
                        Case{32621,5377,false,31665,44100,reverseSixToFive},
                        Case{35903,5377,false,34400,48000,reverseSixToFive},
                        Case{37719,3081,true,51000,44100,reverseFourToFive},
                        Case{37719,3081,true,51000,48000,reverseFourToFive},
                        Case{34918,3082,false,47500,44100,reverseFourToFive},
                        Case{38118,3082,false,51500,48000,reverseFourToFive},
                        Case{31010,6622,true,26880,44100,reverseSevenToFive},
                        Case{34335,6622,true,29255,48000,reverseSevenToFive},
                        Case{31142,6623,false,26975,44100,reverseSevenToFive},
                        Case{34467,6623,false,29350,48000,reverseSevenToFive},
                        Case{31643,5857,true,30000,44100,reverseFiveToFour,"complexPro"},
                        Case{35103,5857,true,32768,48000,reverseFiveToFour,"complexPro"},
                        Case{32142,5858,false,30400,44100,reverseFiveToFour,"complexPro"},
                        Case{31010,6622,true,26880,44100,reverseSevenToFive,"complexPro"},
                        Case{34335,6622,true,29255,48000,reverseSevenToFive,"complexPro"},
                        Case{34467,6623,false,29350,48000,reverseSevenToFive,"complexPro"},
                        Case{32256,5376,true,31360,44100,reverseSixToFive,"complexPro"},
                        Case{35580,5376,true,34130,48000,reverseSixToFive,"complexPro"},
                        Case{32621,5377,false,31665,44100,reverseSixToFive,"complexPro"},
                        Case{37719,3081,true,51000,44100,reverseFourToFive,"complexPro"},
                        Case{37719,3081,true,51000,48000,reverseFourToFive,"complexPro"},
                        Case{38118,3082,false,51500,48000,reverseFourToFive,"complexPro"},
                        Case{38912,192,false,32768,48000,reverseFiveToFour,"complexPro",3},
                        Case{38912,192,false,32768,44100,reverseFiveToFour,"complexPro",0,3}}) {
        SavedReverseAudition fixture(c.offset,c.duration,c.sourceLength,0,false,c.rate,c.ratio,
                                     c.warpMode,c.transpose,c.formantShift);
        const auto pageFrames = fixture.pageFrames();
        const auto first = fixture.begin-8;
        const bool fullCrop = c.duration<pageFrames;
        const auto count = fullCrop ? static_cast<std::int32_t>(c.duration)+24 : 224;
        const auto firstBlock = std::min(count,reverseBlockFrames);
        Session reference;
        fixture.load(reference,first,true);
        reference.transport().play();
        const auto expected = renderReverseAudition(reference,count,true);
        check(reference.clips()->problems().size()==1 && !reference.clips()->readErrors() && !reference.clips()->underrunSamples(),
              "reverse audition comparison reads independently prepared full PCM");
        check(std::ranges::all_of(std::span(expected).first(8),silent),
              "reopened reverse audition is silent before its placed start");
        if (fullCrop) {
            const auto stop = static_cast<std::size_t>(c.duration)+8;
            check(!silent(expected[stop-1]) && std::ranges::all_of(std::span(expected).subspan(stop),silent),
                  "prepared comparison has an audible last sample and silence from the exclusive end");
        }

        ReversePageAudit pages;
        Session playback;
        struct ReleaseWorker {
            ReversePageAudit& pages;
            ~ReleaseWorker() { pages.release(); }
        } releaseWorker{pages};
        fixture.load(playback,first);
        pages.hold.store(true,std::memory_order_release);
        playback.clips()->setRequestSnapshotProbeForTest(&pages.probe);
        waitForReversePageWorker([&] { return pages.attached.load(std::memory_order_acquire); });
        const bool coldRefused = !reverseSourcesReady(playback,first,firstBlock);
        waitForReversePageWorker([&] { return pages.waitingPage.load(std::memory_order_acquire)>=0; });
        check(coldRefused && !reverseSourcesReady(playback,first,firstBlock) && !playback.transport().playing() &&
                  playback.transport().position()==first && pages.pages.load()==0 &&
                  pages.waitingPage.load()==c.offset/pageFrames,
              "the cold reverse audition stays parked while its actual page worker is held before claiming");
        pages.release();
        const auto lastPage = (c.offset+c.duration-1)/pageFrames;
        if (fullCrop && lastPage!=c.offset/pageFrames) {
            const auto seam = reverseOrigin+lastPage*pageFrames;
            waitForReverseSources(playback,seam-1,2);
        }
        waitForReverseSources(playback,first,firstBlock);
        playback.transport().play();
        const auto heard = renderReverseAudition(playback,count);
        check(std::equal(heard.begin(),heard.end(),expected.begin(),sameReverseStereo),
              "the saved reverse audition matches independent prepared stereo bit for bit");
        check(!playback.clips()->readErrors() && !playback.clips()->underrunSamples() && !playback.graph().renderedLatency(),
              "the reverse audition renders without a source fault, missing sample or graph delay");
        check(playback.clips()->problems().empty()==c.bounded,
              "the bounded route admits only the saved apertures within the certified prefix");
        const auto page = std::uint64_t{1}<<(c.offset/pageFrames);
        const auto claimedPages = pages.pages.load();
        check((claimedPages&page)!=0,"the reopened trim requests its real first page");
        if (!c.bounded) continue;
        check(pages.pages.load()==page,"the bounded audition holds only its one reachable page");

        const auto jump = fixture.end-13;
        constexpr std::int32_t jumpFrames = 19;
        playback.transport().play(false);
        playback.transport().locate(jump);
        check(reverseSourcesReady(playback,jump,jumpFrames),"stopped jump into the audition uses the resident page");
        playback.transport().play();
        const auto jumped = renderReverseAudition(playback,jumpFrames);
        check(std::equal(jumped.begin(),jumped.end(),heard.begin()+static_cast<std::ptrdiff_t>(jump-first),sameReverseStereo) &&
                  pages.pages.load()==page,"a stopped jump reuses the sole page and crosses the same exclusive end");

        ReversePageAudit coldPages;
        Session cold;
        const auto seek = fixture.end-17;
        constexpr std::int32_t seekFrames = 29;
        fixture.load(cold,seek);
        cold.clips()->setRequestSnapshotProbeForTest(&coldPages.probe);
        waitForReverseSources(cold,seek,seekFrames);
        cold.transport().play();
        const auto sought = renderReverseAudition(cold,seekFrames);
        check(std::equal(sought.begin(),sought.end(),heard.begin()+static_cast<std::ptrdiff_t>(seek-first),sameReverseStereo) &&
                  coldPages.pages.load()==page,"a fresh cold seek renders through the exclusive end using only the certified page");
    }
}

std::vector<ReverseStereo> renderReverseMailbox(Session& session, ui::TransportMailbox& mailbox, std::int32_t frames) {
    std::array<float,reverseBlockFrames> left{},right{};
    float* out[]{left.data(),right.data()};
    {
        auto block = session.beginRender();
        mailbox.drain(session.transport(),[](std::int64_t) noexcept {},[&](std::int64_t from) noexcept {
            return block.sourcesReadyAt(from,frames,true);
        });
        (void)block.process(AudioIo{out,nullptr,2,0,frames,0});
    }
    std::vector<ReverseStereo> pcm(static_cast<std::size_t>(frames));
    for (std::size_t index=0; index<pcm.size(); ++index) pcm[index] = {left[index],right[index]};
    return pcm;
}

void savedReverseAffineSeam() {
    struct Case {
        std::int64_t offset, count;
        std::uint32_t sourceFrames;
        int channelMode;
        std::uint32_t rate = 48000;
        ReverseRatio ratio = reverseFiveToFour;
        const char* warpMode = "complex";
    };
    constexpr auto firstPage = std::uint64_t{1}<<4;
    constexpr auto secondPage = std::uint64_t{1}<<5;
    constexpr auto pair = firstPage|secondPage;
    const auto silent = [](const ReverseStereo& sample) { return sample[0]==0 && sample[1]==0; };
    const auto same = [](std::span<const ReverseStereo> actual,std::span<const ReverseStereo> reference) {
        return std::ranges::equal(actual,reference,sameReverseStereo);
    };
    for (const auto& c : {Case{40832,256,33584,0},Case{40832,257,33584,0},Case{40704,512,33584,0},
                          Case{39202,2048,33000,0},Case{39201,2049,33000,0},
                          Case{35393,5857,33000,0},Case{40950,50,32800,0},
                          Case{40920,80,33584,1},Case{40920,80,33584,2},
                          Case{37507,257,30400,0,44100},Case{37235,512,30400,0,44100},
                          Case{35952,2048,30400,0,44100},Case{35951,2049,30400,0,44100},
                          Case{32143,5857,30400,0,44100},
                          Case{37500,257,31665,0,44100,reverseSixToFive},
                          Case{32622,5376,31665,0,44100,reverseSixToFive},
                          Case{35904,5376,34400,0,48000,reverseSixToFive},
                          Case{34919,3081,47500,0,44100,reverseFourToFive},
                          Case{38119,3081,51500,0,48000,reverseFourToFive},
                          Case{31143,6622,26975,0,44100,reverseSevenToFive},
                          Case{34468,6622,29350,0,48000,reverseSevenToFive},
                          Case{32143,5857,30400,0,44100,reverseFiveToFour,"complexPro"},
                          Case{35393,5857,33000,0,48000,reverseFiveToFour,"complexPro"},
                          Case{31143,6622,26975,0,44100,reverseSevenToFive,"complexPro"},
                          Case{34468,6622,29350,0,48000,reverseSevenToFive,"complexPro"},
                          Case{32622,5376,31665,0,44100,reverseSixToFive,"complexPro"},
                          Case{35904,5376,34400,0,48000,reverseSixToFive,"complexPro"},
                          Case{34919,3081,47500,0,44100,reverseFourToFive,"complexPro"},
                          Case{38119,3081,51500,0,48000,reverseFourToFive,"complexPro"}}) {
        SavedReverseAudition fixture(c.offset,c.count,c.sourceFrames,c.channelMode,false,c.rate,c.ratio,c.warpMode);
        const auto seam = reverseOrigin+fixture.pageFrames()*5;
        Session reference;
        fixture.load(reference,fixture.begin,true);
        reference.transport().play();
        const auto expected = renderReverseAudition(reference,static_cast<std::int32_t>(c.count)+4,true);
        const auto pcm = std::span<const ReverseStereo>(expected);
        const auto seamIndex = static_cast<std::size_t>(seam-fixture.begin);
        const auto endIndex = static_cast<std::size_t>(c.count);
        check(reference.clips()->problems().size()==1 && !reference.clips()->readErrors() && !reference.clips()->underrunSamples() &&
                  !silent(pcm[seamIndex-1]) && !silent(pcm[seamIndex]) &&
                  !silent(pcm[endIndex-1]) && std::ranges::all_of(pcm.subspan(endIndex),silent),
              "independent prepared playback is audible on both sides of the seam and silent from exclusive End");
        if (c.channelMode) {
            check(std::ranges::all_of(pcm,[](const auto& frame){ return frame[0]==frame[1]; }),
                  "Left and Right mono controls retain independent prepared output routing");
        }

        ReversePageAudit pages;
        Session playback;
        struct ReleaseWorker { ReversePageAudit& pages; ~ReleaseWorker(){ pages.release(); } } release{pages};
        fixture.load(playback,fixture.begin);
        pages.blockedPage = 5;
        pages.hold.store(true,std::memory_order_release);
        playback.clips()->setRequestSnapshotProbeForTest(&pages.probe);
        waitForReversePageWorker([&] { return pages.attached.load(std::memory_order_acquire); });
        ui::TransportMailbox mailbox;
        check(mailbox.post(ui::TransportMailbox::Command::Play),"post cold Arrangement Play");
        const auto beforeSeam = static_cast<std::int32_t>(seamIndex);
        const auto shortFrames = std::min(beforeSeam,reverseBlockFrames);
        check(std::ranges::all_of(renderReverseMailbox(playback,mailbox,shortFrames),silent),
              "cold Play holds while the actual physical pages are missing");
        waitForReversePageWorker([&] { return pages.waitingPage.load()==5; });
        check(pages.pages.load()==firstPage && !reverseSourcesReady(playback,fixture.begin,shortFrames),
              "the first page is published and the successor is required even for a short callback before the seam");
        const auto held = renderReverseMailbox(playback,mailbox,shortFrames);
        check(!playback.transport().playing() && playback.transport().position()==fixture.begin &&
                  std::ranges::all_of(held,silent),"cold successor keeps short Arrangement Play silent and parked");
        pages.release();
        waitForReverseSources(playback,fixture.begin,shortFrames);
        auto before = renderReverseMailbox(playback,mailbox,shortFrames);
        const auto remaining = renderReverseAudition(playback,beforeSeam-shortFrames);
        before.insert(before.end(),remaining.begin(),remaining.end());
        const auto onSeam = renderReverseAudition(playback,1);
        const auto after = renderReverseAudition(playback,static_cast<std::int32_t>(c.count-beforeSeam+3));
        check(same(before,pcm.first(seamIndex)) && same(onSeam,pcm.subspan(seamIndex,1)) &&
                  same(after,pcm.subspan(seamIndex+1)),"short Play and rolling across the seam match prepared stereo through End");
        check(pages.pages.load()==pair && playback.clips()->problems().empty() && !playback.clips()->readErrors() &&
                  !playback.clips()->underrunSamples() && !playback.graph().renderedLatency(),
              "the bounded two-page route has neither prepared fallback nor source faults or graph delay");
        if (c.channelMode) continue;

        ReversePageAudit seekPages;
        Session seek;
        ReleaseWorker seekRelease{seekPages};
        fixture.load(seek,seam);
        seekPages.blockedPage = 4;
        seekPages.hold.store(true,std::memory_order_release);
        seek.clips()->setRequestSnapshotProbeForTest(&seekPages.probe);
        waitForReversePageWorker([&] { return seekPages.attached.load(std::memory_order_acquire); });
        const auto seekFrames = static_cast<std::int32_t>(pcm.size()-seamIndex);
        waitForReverseSources(seek,seam,std::min(seekFrames,reverseBlockFrames));
        seek.transport().play();
        check(same(renderReverseAudition(seek,1),pcm.subspan(seamIndex,1)) && seekPages.pages.load()==secondPage,
              "a cold seek exactly at the seam needs only the second page");
        const auto stoppedAt = seek.transport().position();
        ui::TransportMailbox reseek;
        check(reseek.post(ui::TransportMailbox::Command::Stop) &&
                  std::ranges::all_of(renderReverseMailbox(seek,reseek,3),silent) &&
                  !seek.transport().playing() && seek.transport().position()==stoppedAt,
              "Stop silences the audible audition without moving its playhead");
        check(reseek.post(ui::TransportMailbox::Command::Locate,seam) &&
                  reseek.post(ui::TransportMailbox::Command::Play) &&
                  same(renderReverseMailbox(seek,reseek,1),pcm.subspan(seamIndex,1)) &&
                  same(renderReverseAudition(seek,seekFrames-1),pcm.subspan(seamIndex+1)) &&
                  seekPages.pages.load()==secondPage,
              "relocating and replaying the second page matches prepared PCM through exact End");
        seek.transport().play(false);
        seek.transport().locate(seam+5);
        seek.transport().loop(seam-3,seam+6);
        ui::TransportMailbox rollover;
        check(rollover.post(ui::TransportMailbox::Command::Play),"post cold loop restart from the second page");
        (void)renderReverseMailbox(seek,rollover,1);
        waitForReversePageWorker([&] { return seekPages.waitingPage.load()==4; });
        check(seekPages.pages.load()==secondPage && !seek.transport().playing() && seek.transport().position()==seam+5,
              "a one-frame start on the second page waits while loop rollover reaches the cold first page");
        seekPages.release();
        waitForReverseSources(seek,seam+5,1);
        check(same(renderReverseMailbox(seek,rollover,1),pcm.subspan(seamIndex+5,1)) &&
                  same(renderReverseAudition(seek,3),pcm.subspan(seamIndex-3,3)),
              "the reverse publication order preserves exact audio before and after the loop wraps");
        seek.transport().play(false);
        seek.transport().loop(0,0,false);
        seek.transport().locate(seam-1);
        waitForReverseSources(seek,seam-1,3);
        seek.transport().play();
        check(same(renderReverseAudition(seek,3),pcm.subspan(seamIndex-1,3)) && seekPages.pages.load()==pair &&
                  !seek.clips()->readErrors() && !seek.clips()->underrunSamples(),
              "a stopped backward seek reuses the two coherent pages across the exact seam");
    }
}

void savedReverseSelectedAffine() {
    struct Case {
        std::int64_t offset, duration;
        std::uint32_t sourceFrames;
        std::uint32_t rate = 48000;
        ReverseRatio ratio = reverseFiveToFour;
        const char* warpMode = "complex";
    };
    const auto same = [](std::span<const ReverseStereo> a, std::span<const ReverseStereo> b) {
        return std::ranges::equal(a,b,sameReverseStereo);
    };
    for (const auto& c : {Case{40897,63,32768},Case{38912,192,32768},
                          Case{40950,50,32800},Case{40920,80,33584},
                          Case{37595,75,30136,44100,reverseFiveToFour,"complexPro"},
                          Case{40950,140,29350,48000,reverseSevenToFive,"complexPro"},
                          Case{37595,205,31500,44100,reverseSixToFive,"complexPro"},
                          Case{40930,80,34175,48000,reverseSixToFive,"complexPro"},
                          Case{37600,60,47075,44100,reverseFourToFive,"complexPro"},
                          Case{40950,50,51250,48000,reverseFourToFive,"complexPro"}}) {
        const auto end = static_cast<std::size_t>(c.duration);
        const auto count = static_cast<std::int32_t>(c.duration+4);
        const auto pageFrames = (reversePageFrames*c.rate+47999)/48000;
        const auto firstPage = c.offset/pageFrames;
        const auto lastPage = (c.offset+c.duration-1)/pageFrames;
        const auto expectedPages = (std::uint64_t{1}<<firstPage)|(std::uint64_t{1}<<lastPage);
        for (const int mode : {0,1,2}) {
            const auto audition = [&](bool changed) {
                SavedReverseAudition fixture(c.offset,c.duration,c.sourceFrames,mode,changed,c.rate,c.ratio,c.warpMode);
                Session prepared;
                fixture.load(prepared,fixture.begin,true);
                prepared.transport().play();
                if (!prepared.clips()->prime(std::chrono::seconds(10)))
                    throw std::runtime_error("prime the complete selected reverse reference");
                const auto reference = renderReverseAudition(prepared,count);
                check(prepared.clips()->problems().size()==1 && !prepared.clips()->readErrors(),
                      "synchronous comparison takes the full prepared reverse route");

                ReversePageAudit pages;
                Session bounded;
                fixture.load(bounded,fixture.begin);
                bounded.clips()->setRequestSnapshotProbeForTest(&pages.probe);
                waitForReverseSources(bounded,fixture.begin,count);
                bounded.transport().play();
                const auto output = renderReverseAudition(bounded,count);
                check(same(output,reference) && bounded.clips()->problems().empty() &&
                      !bounded.clips()->readErrors() && !bounded.clips()->underrunSamples() &&
                      !bounded.graph().renderedLatency() && pages.pages.load()==expectedPages,
                      "selected bounded reverse matches the full prepared recipe on the exact page aperture");
                check((output[end-1][0]!=0 || output[end-1][1]!=0) &&
                       std::ranges::all_of(std::span(output).subspan(end),[](const auto& sample) {
                           return sample==ReverseStereo{};
                       }), "bounded reverse preserves audible last PCM and the exact exclusive End");
                return output;
            };
            const auto heard = audition(false);
            if (mode==0) {
                const auto hash = media::blake3Bytes(std::as_bytes(std::span(heard)));
                check(hash && std::ranges::any_of(heard,[](const auto& sample) { return sample[0]!=sample[1]; }),
                      "ordinary bounded Stereo preserves the two distinct source lanes");
                std::printf("bounded reverse Stereo %lld/%lld PCM %s\n",
                    static_cast<long long>(c.offset),static_cast<long long>(c.duration),hash.hex.c_str());
            } else {
                check(same(heard,audition(true)) && std::ranges::all_of(heard,[](const auto& sample) {
                          return std::bit_cast<std::uint32_t>(sample[0])==std::bit_cast<std::uint32_t>(sample[1]);
                      }), "discarded lane is inaudible in both outputs of the saved bounded selection");
            }
        }
    }
}

void timeSavedReverseAffineAudition(std::string_view shape) {
    const bool natural = shape=="natural";
    if (!natural && shape!="interior") throw std::runtime_error("unknown saved reverse timing shape");
    const auto duration = natural ? 63 : 192;
    SavedReverseAudition fixture(natural ? 40897 : 38912,duration,reverseSourceFrames);
    Session session;
    const auto first = fixture.begin-8;
    const auto count = duration+24;
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    fixture.load(session,first);
    const auto loaded = Clock::now();
    waitForReverseSources(session,first,count);
    const auto ready = Clock::now();
    session.transport().play();
    const auto pcm = renderReverseAudition(session,count);
    check(!session.clips()->readErrors() && !session.clips()->underrunSamples(),"cold timing audition renders exact available pages");
    std::uint64_t pcmHash = 14695981039346656037ull;
    for (const auto& sample : pcm)
        for (float channel : sample) pcmHash = (pcmHash^std::bit_cast<std::uint32_t>(channel))*1099511628211ull;
    const auto ms = [](Clock::duration elapsed) { return std::chrono::duration<double,std::milli>(elapsed).count(); };
    std::printf("AFFINE_TIMING %s %s %.4f %.4f %016llx\n",natural ? "natural" : "interior",
                session.clips()->problems().empty() ? "bounded" : "prepared",ms(loaded-started),ms(ready-loaded),
                static_cast<unsigned long long>(pcmHash));
}

void longWarpResponse(bool prepared = false) {
    constexpr std::uint32_t rate = 48000;
    const auto seconds = prepared ? 2u : 180u;
    const auto frames = rate * seconds;
    // Stretch 2 s to 6 s to require prepared Complex beyond the live R3 range.
    const auto length = q * (prepared ? 12 : 400);
    using Clock=std::chrono::steady_clock;
    test::TempDirectory temporary{"warp_playback",prepared ? "prepared_cache" : "long_beats"};
    const auto workerRoot = temporary.path() / "worker";
    const auto workFolder = workerRoot / "adi-warp";
    std::optional<ScopedWarpTemp> scopedTemp;
#if defined(_WIN32)
    std::optional<ScopedWarpTemp> scopedSystemTemp;
#endif
    if (prepared) {
        std::filesystem::create_directory(workerRoot);
#if defined(_WIN32)
        scopedTemp.emplace(L"TMP",workerRoot);
        // GetTempPath2 uses SystemTemp when the checker runs as SYSTEM.
        if (!std::filesystem::equivalent(workerRoot,std::filesystem::temp_directory_path()))
            scopedSystemTemp.emplace(L"SystemTemp",workerRoot);
#else
        scopedTemp.emplace("TMPDIR",workerRoot);
#endif
        if (!std::filesystem::equivalent(workerRoot,std::filesystem::temp_directory_path()))
            throw std::runtime_error("Warp test staging is outside its private temp folder");
    }
    const auto project=temporary.path()/"long.adi";
    const auto source=temporary.path()/"source.wav";
    std::vector<float> burst(rate*2);
    for(std::uint32_t frame=0;frame<rate;++frame) {
        // Distinct onsets over the whole sample give Beats material to align.
        const double envelope=(frame%(rate/2))<rate/8?0.25:0.0;
        burst[2*frame]=static_cast<float>(envelope*std::sin(2*std::numbers::pi*440*frame/rate));
        burst[2*frame+1]=static_cast<float>(envelope*std::sin(2*std::numbers::pi*660*frame/rate));
    }
    {
        audio::WavWriter writer(source,rate,2,audio::WavFormat::Float32);
        // The cold request must miss even if a previous test left a cache.
        const auto stamp=static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());
        for(std::size_t sample=0;sample<8;++sample)
            burst[burst.size()-1-sample]=static_cast<float>((stamp>>(8*sample))&255u)/65536.0f;
        for(std::uint32_t second=0;second<seconds;++second)writer.write(burst.data(),rate);
        writer.close();
    }
    const auto digest=media::blake3File(source);
    if(!digest)throw std::runtime_error("hash long warp fixture");
    StoreError error{};
    auto store=Store::createEmpty(project,error);
    if(!store)throw std::runtime_error(toString(error));
    {
        auto& db=store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Warp'),(2,'audio','Other'),(9,'master','Main')");
        SQLite::Statement media(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                                   "VALUES(1,?,'source.wav','wav',48000,2,?)");
        media.bind(1,digest.hex);media.bind(2,frames);media.exec();
        SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'audio',0,?)");
        clip.bind(1,length);clip.exec();
        const auto markers=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{frames,length}},frames);
        SQLite::Statement audio(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                                   "VALUES(7,1,?,1,?,?)");
        audio.bind(1,frames);
        audio.bind(2,prepared ? "complex" : "beats");
        audio.bind(3,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
        audio.exec();
    }
    const auto elapsed=[](Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();};
    const auto load=[&](Session& session) {
        session.graph().setFadeFrames(0);
        if(!session.load(*store,{},SessionSpec{2,rate,1024}))throw std::runtime_error(session.error());
    };
    double coldOwner=0,coldReady=0,renameOwner=0,renameReady=0;
    std::array<float,2048> original{};
    {
        Session session;
        const auto start=Clock::now();
        load(session);coldOwner=elapsed(start);
        std::stop_source cancelled;
        cancelled.request_stop();
        check(!session.clips()->waitForWarp(cancelled.get_token()),"an offline caller can cancel its Warp wait");
        original=hearWarpHead(session);coldReady=elapsed(start);
        check(std::any_of(original.begin(),original.end(),[](float sample){return std::abs(sample)>0.01f;}),
              "long warped PCM is audible after cold preparation");
        if (prepared) {
            // The complete cached WAV has left its private staging directory.
            // A cache miss on refresh or reopen would have to create a new
            // render here, which the regular file makes impossible.
            if (!std::filesystem::is_directory(workFolder) || !std::filesystem::remove(workFolder))
                throw std::runtime_error("cold Warp did not publish its prepared WAV");
            std::ofstream blocked(workFolder);
            if (!blocked) throw std::runtime_error("block private Warp staging");
        }
        OpRequest rename;rename.opType="track.rename";rename.payload={{"id",2},{"name","Renamed"}};
        const auto edit=Clock::now();
        if(!OpJournal(*store).commit(rename).ok || !session.refresh(*store))throw std::runtime_error("rename in warped song");
        renameOwner=elapsed(edit);
        const auto renamed=hearWarpHead(session);renameReady=elapsed(edit);
        check(renamed==original,prepared ? "an unrelated edit reuses prepared Warp with staging blocked"
                                         : "an unrelated edit preserves streamed Beats PCM");
    }
    store.reset();
    if (prepared) {
        // The worker may still own its last completed task after ready is
        // published. A distinct request drains it before testing disk reuse.
        audio::WarpRenderPlan miss;
        miss.source = source;
        miss.workFolder = workFolder;
        miss.sourceFrames = frames;
        miss.outputRate = rate;
        miss.anchors = {{0,0},{frames,frames}};
        miss.mode = audio::WarpMode::RePitch;
        const auto task = audio::requestWarp(std::move(miss));
        if (!task) throw std::runtime_error("queue uncached Warp control");
        const auto deadline = Clock::now() + std::chrono::seconds(60);
        auto outcome = task->result();
        while (!outcome && Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            outcome = task->result();
        }
        if (!outcome || outcome->error != audio::WarpError::Io)
            throw std::runtime_error("uncached Warp control must fail with staging blocked");
    }
    const auto reopen=Clock::now();
    store=Store::open(project,error);
    if(!store)throw std::runtime_error(toString(error));
    Session reopened;
    load(reopened);const auto reopenOwner=elapsed(reopen);
    const auto reopenedPcm=hearWarpHead(reopened);const auto reopenReady=elapsed(reopen);
    check(reopenedPcm==original,prepared ? "a reopened project reuses its prepared Warp WAV with staging blocked"
                                         : "a reopened project preserves streamed Beats PCM");
    std::printf("SC-194 %s, owner/first PCM ms: cold %.2f/%.2f, rename %.2f/%.2f, reopen %.2f/%.2f\n",
                prepared ? "prepared Complex" : "three-minute streamed Beats",
                coldOwner,coldReady,renameOwner,renameReady,reopenOwner,reopenReady);
}

void sharedBeatsOnsets() {
    constexpr std::uint32_t sourceRate = audio::kWarpAnalysisRate;
    constexpr std::uint32_t sourceFrames = 12000;
    constexpr std::uint64_t start = 1100, window = 8000, sharedOnset = 2200;
    test::TempDirectory temporary{"warp_playback", "shared_beats"};
    audio::WarpRenderPlan plan;
    plan.source = temporary.path() / "source.wav";
    plan.workFolder = temporary.path() / "work";
    plan.sourceStart = start;
    plan.sourceFrames = window;
    plan.outputRate = 48000;
    plan.anchors = {{0, 0}, {window, 24000}};
    plan.transientLoop = audio::TransientLoop::Off;
    std::vector<float> input(sourceFrames, 0.04f);
    std::fill(input.begin() + 5000, input.begin() + 5300, 0.5f);
    {
        audio::WavWriter writer(plan.source, sourceRate, 1, audio::WavFormat::Float32);
        writer.write(input.data(), sourceFrames);
        writer.close();
    }
    const auto hash = media::blake3File(plan.source);
    if (!hash) throw std::runtime_error("hash shared Beats onset fixture");
    const media::AnalysisIdentity identity{hash.hex, sourceRate, 1, sourceFrames};
    auto& analysis = media::defaultAnalysisCache();
    const auto wait = [](const std::shared_ptr<const audio::WarpTask>& task) {
        if (!task) throw std::runtime_error("request prepared Beats PCM");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        do {
            if (auto result = task->result()) {
                if (!*result) throw std::runtime_error(result->detail);
                return result;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("wait for prepared Beats PCM");
    };
    const auto pcm = [](const audio::WarpResult& result) {
        audio::WavReader reader(result.prepared->file);
        const auto frames = static_cast<std::uint32_t>(reader.frames());
        std::vector<float> values(frames);
        if (reader.read(values.data(), frames) != frames) throw std::runtime_error("read prepared Beats PCM");
        return values;
    };

    const audio::WarpTimingSettings settings{4, 61};
    const auto normalTask = audio::requestWarp(plan);
    const auto normal = wait(normalTask);
    const auto coldTask = audio::requestWarp(plan, settings);
    const auto cold = wait(coldTask);
    const auto legacyPcm = pcm(*cold);
    check(legacyPcm == pcm(*normal), "cache-aware Beats falls back to the incumbent after a miss");

    audio::WarpTimingAnalysis cached;
    cached.onsets = {{start - 90, .5f, -10.0f}, {start + sharedOnset, .5f, -10.0f},
                     {start + window + 90, .5f, -10.0f}};
    std::string diagnostic;
    check(audio::storeWarpTiming(analysis, identity, settings, cached, diagnostic) == media::AnalysisCacheProblem::None,
          "publish a shared onset map after the fallback render is already cached");
    const auto warmTask = audio::requestWarp(plan, settings);
    const auto warm = wait(warmTask);
    const auto measured = pcm(*warm);
    auto explicitPlan = plan;
    explicitPlan.transients = {sharedOnset};
    const auto explicitTask = audio::requestWarp(explicitPlan, settings);
    check(warmTask != coldTask && measured != legacyPcm && measured == pcm(*wait(explicitTask)),
          "live shared onset replaces the fallback and respects the source crop and resampling");
    double peakDifference = 0;
    for (std::size_t i = 0; i < std::min(measured.size(), legacyPcm.size()); ++i)
        peakDifference = std::max(peakDifference, std::abs(static_cast<double>(measured[i]) - legacyPcm[i]));
    std::printf("Shared Beats onset: peak PCM difference from the fallback %.6f, %zu frames\n",
                peakDifference, measured.size());
    check(audio::requestWarp(plan) == normalTask && audio::requestWarp(explicitPlan) == explicitTask,
          "one-argument and explicit-onset task memoization remain unchanged");
    check(pcm(*wait(audio::requestWarp(plan, {4, 62}))) == legacyPcm,
          "another sensitivity cannot borrow the cached onset map");

    cached.onsets.erase(cached.onsets.begin() + 1);
    check(audio::storeWarpTiming(analysis, identity, settings, cached, diagnostic) == media::AnalysisCacheProblem::None,
          "replace the shared onset map with a window containing no attacks");
    explicitPlan.transients = {0};
    const auto withoutInterior = pcm(*wait(audio::requestWarp(plan, settings)));
    check(withoutInterior != legacyPcm && withoutInterior != measured &&
          withoutInterior == pcm(*wait(audio::requestWarp(explicitPlan))),
          "a known empty onset window stays empty and invalidates prior prepared PCM");
}

void sourceRatesAndTempoBoundary() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f(44100);f.load(width);const auto output=f.render(24000,width);
        double power=0;for(const auto value:output)power+=value*value;
        check(f.session.problems().empty() && power>1 && f.session.clips()->underrunSamples()==0,"actual project warp converts source-rate audio before native output playback");
        // Tempo changes halfway through a bar must split a warp interval.
        f.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(2882880,60)");
        check(f.session.refresh(*f.store),"tempo edit rebuilds a prepared warp generation");
        f.session.transport().locate(0);const auto changed=f.render(38000,width);power=0;
        for(std::size_t frame=29000;frame<33000;++frame)power+=changed[frame*2]*changed[frame*2];
        check(power>1 && std::all_of(changed.begin()+72000,changed.end(),[](double value){return value==0;}),"project tempo inside a warp interval changes heard duration from 24000 to 36000 frames");
    }
    TempoMap tempo;tempo.events={{0,120,0},{q/2,60,0}};
    const std::vector<WarpMarker> map={{0,0},{12000,q}};
    const auto anchors=projectWarpAnchors(map,tempo,0,48000);
    check(anchors==std::vector<audio::WarpAnchor>{{0,0},{6000,12000},{12000,36000}},"tempo projection inserts its exact interior anchor instead of flattening a bar");
    check(warpSourceSamples(tempo,-q,q,48000)==24000 && warpSourceSamples(tempo,-q,2*q,48000)==60000,"trimmed source clock extends the initial tempo before the project origin");
}
void redundantTempoWarpBoundary() {
    const auto hear = [](const char* rows) {
        Fixture fixture;
        auto& db = fixture.store->db();
        db.exec("DELETE FROM tempo_map; UPDATE audio_clips SET warp_mode='re-pitch',formant_shift=1");
        db.exec(rows);
        const auto count = db.execAndGet("SELECT count(*) FROM tempo_map").getInt();
        StoreError error{};
        fixture.store.reset();
        fixture.store = Store::open(fixture.temporary.path()/"song.adi",error);
        if (!fixture.store) throw std::runtime_error(toString(error));
        fixture.load(Precision::Float32);
        auto output = fixture.render(36008,Precision::Float32);
        check(fixture.store->db().execAndGet("SELECT count(*) FROM tempo_map").getInt()==count,
              "Warp preparation leaves the authored project tempo rows intact after reopen");
        if (!fixture.session.problems().empty())
            std::printf("Prepared Warp clock: %s\n",fixture.session.problems().front().c_str());
        check(fixture.session.problems().empty() && fixture.session.clips()->underrunSamples()==0,
              "prepared Re-Pitch can reopen without a false tempo precision fault");
        return output;
    };
    const auto canonical = hear("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(2882880,60)");
    const auto late = hear("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(1,120),(2882880,60)");
    const auto repeated = hear("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(1,120),(2882880,60)");
    const auto onset = canonical.begin()+72000;
    check(std::any_of(canonical.begin()+48000,onset,[](double pcm){return pcm>.08;}) &&
              std::any_of(canonical.begin()+48000,onset,[](double pcm){return pcm<-.08;}) &&
              std::all_of(onset,canonical.end(),[](double pcm){return pcm==0;}),
          "the genuine half-quarter clock step retains signed stereo until the exclusive frame 36,000");
    check(late==canonical && repeated==canonical,
          "late first and repeated equal-BPM tempo rows preserve the prepared signed stereo PCM exactly");

    const std::array markers{WarpMarker{0,0},WarpMarker{12000,q}};
    const TempoMap lateStep{{{1,120,0},{q/2,60,0}}};
    const TempoMap rampStart{{{0,120,0},{q/4,120,2,.65},{q/2,60,0}}};
    const TempoMap rampEnd{{{0,90,1},{q/4,120,0},{q/2,60,0}}};
    try {
        check(projectWarpAnchors(markers,lateStep,0,48000)==
                  std::vector<audio::WarpAnchor>{{0,0},{6000,12000},{12000,36000}},
              "a redundant late first event inserts no marker next to the physical source head");
    } catch (const std::runtime_error& error) { check(false,error.what()); }
    const auto start = projectWarpAnchors(markers,rampStart,0,48000);
    const auto end = projectWarpAnchors(markers,rampEnd,0,48000);
    check(std::ranges::find(start,audio::WarpAnchor{3000,6000})!=start.end(),
          "an equal-BPM boundary remains an anchor when its outgoing ramp is active");
    const auto rampEndFrame = static_cast<std::uint64_t>(std::llround(48000*.25*60*std::log(120./90)/30));
    check(std::ranges::find(end,audio::WarpAnchor{3000,rampEndFrame})!=end.end(),
          "a genuine incoming ramp keeps its terminal anchor");
    try {
        const TempoMap subSampleStep{{{0,120,0},{1,121,0},{q/2,60,0}}};
        (void)projectWarpAnchors(markers,subSampleStep,0,48000);
        check(false,"genuine unrepresentable tempo boundaries still fail explicitly");
    } catch (const std::runtime_error&) {
        check(true,"genuine unrepresentable tempo boundaries still fail explicitly");
    }
}
void steppedPreparedWarpProjection() {
    constexpr std::uint32_t rate = 44'100, sourceFrames = 1500;
    constexpr std::int64_t origin = q, stepTick = 137'280, tie = 143'572;
    constexpr std::int64_t denominator = q*120*55;
    constexpr std::int64_t stepFrame = 525, start = rate/2;
    const auto numerator = [](std::int64_t tick, std::uint32_t sampleRate) {
        return (stepTick*55+(tick-stepTick)*120)*60*sampleRate;
    };
    const auto project = [&](std::int64_t tick, std::uint32_t sampleRate) {
        return (numerator(tick,sampleRate)+denominator/2)/denominator;
    };
    check(numerator(tie,rate)%denominator==denominator/2 && project(tie,rate)==578,
          "the independent source interval across a real tempo step is exactly 577.5 frames");
    const TempoMap tempo{{{0,120,0},{origin+stepTick,55,0}}};
    const WarpArrangementClock clock(tempo,rate);
    for (const auto delta : {-1,0,1}) {
        const auto tick=tie+delta, last=tick+q/32;
        const auto expected=project(tick,rate);
        const auto stepSource=(800*stepTick+tick/2)/tick;
        const std::array inserting{WarpMarker{0,0},WarpMarker{800,tick},WarpMarker{sourceFrames,last}};
        const std::vector<audio::WarpAnchor> inserted{{0,0},{static_cast<std::uint64_t>(stepSource),stepFrame},
            {800,static_cast<std::uint64_t>(expected)},{sourceFrames,static_cast<std::uint64_t>(project(last,rate))}};
        check(projectWarpAnchors(inserting,tempo,origin,rate)==inserted &&
                  projectWarpAnchors(inserting,tempo,clock,origin,rate)==inserted,
              "prepared Warp keeps exact mixed-step and user anchors on the relative clock");
        check(warpSourceSamples(tempo,origin,tick,rate)==expected &&
                  warpSourceSamples(clock,origin,tick,rate)==expected,
              "indexed and legacy Warp source clocks round the certified mixed step");

        for (const auto precision : {Precision::Float32,Precision::Float64}) {
            Fixture f(rate);
            std::vector<float> pcm(static_cast<std::size_t>(sourceFrames)*2);
            for (std::size_t sample=0;sample<sourceFrames;++sample) {
                pcm[sample*2]=0.32f+static_cast<float>(sample%43)/1024;
                pcm[sample*2+1]=-0.30f-static_cast<float>(sample%29)/1024;
            }
            {
                audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                writer.write(pcm.data(),sourceFrames);writer.close();
            }
            {
                auto& db=f.store->db();
                db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
                SQLite::Statement row(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,55)");
                row.bind(1,origin+stepTick);row.exec();
                SQLite::Statement clip(db,"UPDATE clips SET pos_ticks=?,length_ticks=? WHERE id=7");
                clip.bind(1,origin);clip.bind(2,last);clip.exec();
                const auto map=audio::writeWarpMap(inserting,sourceFrames);
                if (!map) throw std::runtime_error("write prepared step Warp map");
                SQLite::Statement audio(db,"UPDATE audio_clips SET warp_mode='re-pitch',formant_shift=1,src_len_frames=?,warp_markers=?");
                audio.bind(1,sourceFrames);
                audio.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));audio.exec();
                SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                end.bind(1,tick);end.exec();
            }
            audio::WarpRenderPlan reference;
            reference.source=f.temporary.path()/"source.wav";
            reference.workFolder=f.temporary.path();
            reference.sourceFrames=sourceFrames;
            reference.outputRate=rate;
            reference.anchors=inserted;
            reference.mode=audio::WarpMode::RePitch;
            reference.formantScale=std::exp2(1./12);
            const auto prepared=audio::prepareWarp(reference);
            if (!prepared) throw std::runtime_error(prepared.detail);
            audio::WavReader reader(prepared.prepared->file);
            std::array<float,8> expectedTail{};
            reader.seek(static_cast<std::uint64_t>(expected-4));
            if (reader.read(expectedTail.data(),4)!=4)throw std::runtime_error("read independent prepared Warp tail");
            StoreError error{};
            f.store.reset();
            f.store=Store::open(f.temporary.path()/"song.adi",error);
            if (!f.store)throw std::runtime_error(toString(error));
            SessionSpec spec{2,rate,64};
            spec.precision=precision;
            f.session.graph().setFadeFrames(0);
            if (!f.session.load(*f.store,{},spec))throw std::runtime_error(f.session.error());
            f.session.transport().locate(start+expected-4);
            f.session.transport().play();
            const auto heard=f.render(8,precision);
            check(expectedTail[6]>.1f && expectedTail[7]<-.1f &&
                      std::equal(expectedTail.begin(),expectedTail.end(),heard.begin(),[](float sample,double output){
                          return std::abs(sample-output)<1e-7;
                      }) && std::all_of(heard.begin()+8,heard.end(),[](double sample){return sample==0;}) &&
                      f.session.clips()->underrunSamples()==0 && f.session.problems().empty(),
                  "reopened prepared Re-Pitch matches independently anchored stereo before its exclusive mixed-step End");
        }
    }
    const std::array markers{WarpMarker{0,0},WarpMarker{800,tie}};
    check(warpSourceSamples(clock,origin,tie,48000)==project(tie,48000) &&
              projectWarpAnchors(markers,tempo,clock,origin,48000).back().outputFrame==
                  static_cast<std::uint64_t>(project(tie,48000)),
          "a differently rated index preserves source and anchor projection at the requested output rate");
    const TempoMap pickup{{{0,120,0},{q,60,0}}};
    const WarpArrangementClock pickupClock(pickup,rate);
    check(warpSourceSamples(pickup,-q,3*q,rate)==88200 && warpSourceSamples(pickupClock,-q,3*q,rate)==88200 &&
              warpSourceSamples(TempoMap{},0,q,rate)==0,
          "trimmed negative and empty legacy source clocks retain their existing projection");
    const std::array rampMarkers{WarpMarker{0,0},WarpMarker{12000,q}};
    for (const bool bezier : {false,true}) {
        const TempoMap ramp{{{0,120,bezier ? 2 : 1,bezier ? 1. : 0.},{q,60,0}}};
        const WarpArrangementClock rampClock(ramp,rate);
        const auto integrated = [&](double fraction) {
            if (!bezier) return -static_cast<double>(rate)*std::log1p(-fraction/2);
            // Tension +1 follows tick fraction 2s-s² and tempo 120-60s².
            const auto fractionAtParameter=1-std::sqrt(1-fraction), root=std::sqrt(2.);
            return 2*rate*(std::atanh(fractionAtParameter/root)/root+
                std::log1p(-fractionAtParameter*fractionAtParameter/2)/2);
        };
        const auto midpoint=static_cast<std::uint64_t>(std::llround(integrated(.5)));
        const auto end=static_cast<std::uint64_t>(std::llround(integrated(1)));
        const auto anchors=projectWarpAnchors(rampMarkers,ramp,rampClock,0,rate);
        check(!rampClock.exactSampleDistance(0,q) && anchors.size()>3 &&
                  anchors.back()==audio::WarpAnchor{12000,end} &&
                  std::ranges::find(anchors,audio::WarpAnchor{6000,midpoint})!=anchors.end(),
              "active linear and Bézier ramps retain adaptive anchors on their independently integrated positions");
    }
    const auto refuses = [&](std::int64_t sourceOrigin,std::int64_t tick) {
        try { (void)warpSourceSamples(clock,sourceOrigin,tick,rate);return false; }
        catch (const std::runtime_error&) { return true; }
    };
    check(refuses(origin,-1) && refuses(std::numeric_limits<std::int64_t>::max()-1,2) &&
              refuses(origin,std::int64_t{1}<<61),
          "prepared projection still refuses negative ticks, signed overflow and excessive sample distance");
}

void zeroOriginBezierEndpoint() {
    constexpr auto sourceFrames = 24000u;
    constexpr auto tailTicks = q/1024;
    struct Reading { std::uint32_t rate; double bpm; std::int64_t before, end; };
    // With +1 tension from b to 2b, x=2s-s² and F(s)=60*rate*(2*atan(s)-log(1+s²))/b.
    // The preterminal marker uses s=1-sqrt(tailTicks/q); the exclusive End uses s=1.
    constexpr std::array readings{Reading{44100,0x1.a4d2b64890dfbp+6,22061,22073},
                                  Reading{48000,0x1.a535cd49f7b30p+6,23990,24003},
                                  Reading{96000,0x1.a54228329711cp+6,47974,48001}};
    constexpr std::array markers{WarpMarker{0,0},WarpMarker{sourceFrames-16,q-tailTicks},WarpMarker{sourceFrames,q}};
    for (const auto& reading : readings) {
        Fixture f(reading.rate);
        std::vector<float> pcm(static_cast<std::size_t>(sourceFrames)*2);
        for(std::size_t i=0; i<sourceFrames; ++i) {
            pcm[i*2]=.375f+static_cast<float>(i%73)/1024;
            pcm[i*2+1]=-.25f-static_cast<float>(i%37)/1024;
        }
        {
            audio::WavWriter writer(f.temporary.path()/"source.wav",reading.rate,2,audio::WavFormat::Float32);
            writer.write(pcm.data(),sourceFrames);
            writer.close();
        }
        {
            auto& db=f.store->db();
            db.exec("DELETE FROM tempo_map; UPDATE clips SET length_ticks=6126120 WHERE id=7");
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,?,2,1),(?,?,0,0)");
            tempo.bind(1,reading.bpm);
            tempo.bind(2,q);
            tempo.bind(3,2*reading.bpm);
            tempo.exec();
            const auto map=audio::writeWarpMap(markers,sourceFrames);
            if(!map) throw std::runtime_error("write the Bézier Warp terminal map");
            SQLite::Statement audioRow(db,"UPDATE audio_clips SET warp_mode='re-pitch',src_len_frames=?,"
                                         "warp_markers=?,formant_shift=1 WHERE clip_id=7");
            audioRow.bind(1,sourceFrames);
            audioRow.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
            audioRow.exec();
            SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
            end.bind(1,q);
            end.exec();
        }
        const auto path=f.store->path();
        if (!f.store->close()) throw std::runtime_error("close saved Warp terminal");
        f.store.reset();
        StoreError error{};
        f.store=Store::open(path,error);
        if(!f.store) throw std::runtime_error(toString(error));
        const auto tempo=TempoMap::fromRows(rows::readModel(*f.store).tempo);
        const WarpArrangementClock clock(tempo,reading.rate);
        const auto legacy=projectWarpAnchors(markers,tempo,0,reading.rate);
        auto anchors=projectWarpAnchors(markers,tempo,clock,0,reading.rate);
        const auto anchor=anchors.back().outputFrame;
        const auto duration=warpSourceSamples(clock,0,q,reading.rate);
        check(legacy==anchors && anchor==static_cast<std::uint64_t>(reading.end) &&
                  duration==reading.end && warpSourceSamples(tempo,0,q,reading.rate)==reading.end,
              "zero-origin saved Warp duration and terminal anchor share the Arrangement sample");
        const auto penultimate=anchors[anchors.size()-2];
        check(penultimate==audio::WarpAnchor{sourceFrames-16,static_cast<std::uint64_t>(reading.before)},
              "the rounded endpoint retains the independent preterminal anchor and chord subdivision");

        constexpr auto audibleFrames=4;
        audio::WarpRenderPlan reference;
        reference.source=f.temporary.path()/"source.wav";
        reference.workFolder=f.temporary.path();
        reference.sourceFrames=sourceFrames;
        reference.outputRate=reading.rate;
        // Keep the earlier adaptive anchors. The tail's two seed anchors are
        // the independent integral, with no subdivision below the 1/4-frame budget.
        anchors.back().outputFrame=static_cast<std::uint64_t>(reading.end);
        anchors[anchors.size()-2].outputFrame=static_cast<std::uint64_t>(reading.before);
        reference.anchors=std::move(anchors);
        reference.mode=audio::WarpMode::RePitch;
        reference.formantScale=std::exp2(1./12);
        const auto prepared=audio::prepareWarp(reference);
        if(!prepared) throw std::runtime_error(prepared.detail);
        audio::WavReader reader(prepared.prepared->file);
        std::array<float,2*audibleFrames> expected{};
        reader.seek(static_cast<std::uint64_t>(reading.end-audibleFrames));
        if(reader.read(expected.data(),audibleFrames)!=audibleFrames)
            throw std::runtime_error("read independent Bézier Warp terminal PCM");

        SessionSpec spec{2,static_cast<double>(reading.rate),64};
        f.session.graph().setFadeFrames(0);
        if(!f.session.load(*f.store,{},spec)) throw std::runtime_error(f.session.error());
        const auto driver=f.session.beginRender().sampleAtTick(q);
        f.session.transport().locate(reading.end-audibleFrames);
        f.session.transport().play();
        const auto output=f.render(8,Precision::Float32);
        std::printf("Zero-origin Bézier %u Hz: driver %lld, Warp anchor %llu, duration %lld, exclusive PCM %+.6f/%+.6f\n",
                    static_cast<unsigned>(reading.rate),static_cast<long long>(driver),
                    static_cast<unsigned long long>(anchor),static_cast<long long>(duration),output[8],output[9]);
        check(driver==reading.end && expected[6]>.1f && expected[7]<-.1f &&
                  std::equal(expected.begin(),expected.end(),output.begin()) &&
                  std::all_of(output.begin()+8,output.end(),[](double x) {return x==0;}) &&
                  f.session.problems().empty() && f.session.clips()->underrunSamples()==0,
              "reopened Warp emits the independent signed tail and is silent from the driver endpoint");

        if(reading.rate==48000) {
            // Elapsed window 55.69407578... rounds to 56 although subtracting
            // the two absolute placements would give 55.
            constexpr auto width=q/256;
            const std::array relative{WarpMarker{0,0},WarpMarker{64,width}};
            check(clock.nearestSampleAtTick(q-width)==23948 &&
                      warpSourceSamples(clock,q-width,width,reading.rate)==56 &&
                      projectWarpAnchors(relative,tempo,clock,q-width,reading.rate).back().outputFrame==56,
                  "the nonzero-origin Warp window keeps independent elapsed rounding");
        }
    }
}

void relativeWarpAfterLongLead(bool crossesBoundary=false) {
    constexpr auto leadSeconds=std::int64_t{65536};
    constexpr auto leadTick=q*leadSeconds;
    constexpr auto width=q/256;
    constexpr auto heldWidth=q/1024;
    constexpr auto sourceFrames=128u;
    enum class Boundary { WithinRamp, IntoRamp, OutOfRamp };
    struct Reading {
        std::uint32_t rate;
        int curve;
        double bpm;
        std::int64_t skip, onset, end;
        Boundary boundary=Boundary::WithinRamp;
        std::int64_t seam=0;
    };
    // Elapsed frames are (60*rate*width)/(PPQ*bpm) times
    // log(1+x) for linear or (2*atan(s)-log(1+s*s)) for Bézier,
    // subtracting the independent parameter value at skip/width.
    // The results lie 2e-8 below the half after end.
    constexpr std::array readings{
        Reading{44100,1,0x1.d1f64a7e87768p+6,0,0,61},
        Reading{48000,1,0x1.c75790d515bc6p+6,0,0,68},
        Reading{96000,1,0x1.c9028d9b8c7aep+6,0,0,136},
        Reading{44100,2,0x1.26fef6525f00ep+7,0,0,61},
        Reading{48000,2,0x1.2045c3ab6ffbdp+7,0,0,68},
        Reading{96000,2,0x1.215415f750bf6p+7,0,0,136},
        Reading{48000,1,0x1.4fb8dc46f6783p+7,5630,15,31},
        Reading{48000,2,0x1.4563632bdf555p+7,5630,17,43},
        // Across a seam, add the independent integral and held duration
        // before rounding. For the 48 kHz Linear IntoRamp control, the
        // two pieces are 46.86979686979687 and 44.63020311020313 frames.
        Reading{44100,1,0x1.59c646b8f0fa5p+7,0,0,84,Boundary::IntoRamp,43},
        Reading{48000,1,0x1.5d6ffe24cf485p+7,0,0,91,Boundary::IntoRamp,47},
        Reading{96000,1,0x1.5b7db03ceaacap+7,0,0,183,Boundary::IntoRamp,94},
        Reading{44100,2,0x1.4d431d902acf8p+7,0,0,97,Boundary::IntoRamp,43},
        Reading{48000,2,0x1.5cb1ea0d0b7a7p+7,0,0,103,Boundary::IntoRamp,47},
        Reading{96000,2,0x1.5b29928eef6ddp+7,0,0,207,Boundary::IntoRamp,94},
        Reading{44100,1,0x1.9048e660a8aa9p+6,0,0,84,Boundary::OutOfRamp,72},
        Reading{48000,1,0x1.96cc88f2e8d6fp+6,0,0,90,Boundary::OutOfRamp,77},
        Reading{96000,1,0x1.95ada57bb64d8p+6,0,0,181,Boundary::OutOfRamp,154},
        Reading{44100,2,0x1.ea8e13ae53285p+6,0,0,84,Boundary::OutOfRamp,74},
        Reading{48000,2,0x1.e7c24fe89c26bp+6,0,0,92,Boundary::OutOfRamp,81},
        Reading{96000,2,0x1.f12a33d3872c1p+6,0,0,181,Boundary::OutOfRamp,159}};
    for(const auto& reading : readings) {
        if(crossesBoundary!=(reading.boundary!=Boundary::WithinRamp))continue;
        const bool intoRamp=reading.boundary==Boundary::IntoRamp;
        const auto rampStart=leadTick+(intoRamp ? heldWidth : 0);
        const auto origin=leadTick+reading.skip;
        const auto duration=width-reading.skip+(crossesBoundary ? heldWidth : 0);
        const auto start=leadSeconds*reading.rate+reading.onset;
        const auto seamTick=intoRamp ? heldWidth : width;
        std::vector<WarpMarker> markers{{0,0}};
        if(crossesBoundary)markers.push_back({sourceFrames/2,seamTick});
        markers.push_back({sourceFrames,duration});
        Fixture f(reading.rate);
        std::vector<float> input(sourceFrames*2);
        for(std::size_t i=0;i<sourceFrames;++i) {
            input[i*2]=.375f+static_cast<float>(i%73)/1024;
            input[i*2+1]=-.25f-static_cast<float>(i%37)/1024;
        }
        {
            audio::WavWriter writer(f.temporary.path()/"source.wav",reading.rate,2,audio::WavFormat::Float32);
            writer.write(input.data(),sourceFrames);
            writer.close();
        }
        {
            auto& db=f.store->db();
            db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,0)");
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(?,?,?,1),(?,?,0,0)");
            tempo.bind(1,rampStart);
            tempo.bind(2,reading.bpm);
            tempo.bind(3,reading.curve);
            tempo.bind(4,rampStart+width);
            tempo.bind(5,2*reading.bpm);
            tempo.exec();
            SQLite::Statement clip(db,"UPDATE clips SET pos_ticks=?,length_ticks=? WHERE id=7");
            clip.bind(1,origin);
            clip.bind(2,duration+width);
            clip.exec();
            const auto map=audio::writeWarpMap(markers,sourceFrames);
            if(!map)throw std::runtime_error("write long-prefix Warp map");
            SQLite::Statement audioRow(db,"UPDATE audio_clips SET warp_mode='re-pitch',src_len_frames=?,"
                                         "warp_markers=?,formant_shift=1 WHERE clip_id=7");
            audioRow.bind(1,sourceFrames);
            audioRow.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
            audioRow.exec();
            SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
            end.bind(1,duration);
            end.exec();
        }
        const auto path=f.store->path();
        if(!f.store->close())throw std::runtime_error("close long-prefix Warp project");
        f.store.reset();
        StoreError error{};
        f.store=Store::open(path,error);
        if(!f.store)throw std::runtime_error(toString(error));

        const auto tempo=TempoMap::fromRows(rows::readModel(*f.store).tempo);
        const WarpArrangementClock clock(tempo,reading.rate);
        const auto raw=projectWarpAnchors(markers,tempo,origin,reading.rate);
        auto indexed=projectWarpAnchors(markers,tempo,clock,origin,reading.rate);
        if(crossesBoundary) {
            check(std::ranges::find(indexed,audio::WarpAnchor{sourceFrames/2,static_cast<std::uint64_t>(reading.seam)})
                      !=indexed.end() && warpSourceSamples(clock,origin,seamTick,reading.rate)==reading.seam,
                  "the authored seam keeps its own independently integrated anchor");
        }
        const auto anchor=indexed.back().outputFrame;
        const auto end=warpSourceSamples(clock,origin,duration,reading.rate);
        check(raw==indexed && anchor==static_cast<std::uint64_t>(reading.end) && end==reading.end &&
                  warpSourceSamples(tempo,origin,duration,reading.rate)==reading.end,
              "relative Warp duration and saved anchors retain the locally integrated endpoint");

        audio::WarpRenderPlan reference;
        reference.source=f.temporary.path()/"source.wav";
        reference.workFolder=f.temporary.path();
        reference.sourceFrames=sourceFrames;
        reference.outputRate=reading.rate;
        // The endpoint is independent. Keep the ordinary earlier adaptive chord.
        indexed.back().outputFrame=static_cast<std::uint64_t>(reading.end);
        reference.anchors=std::move(indexed);
        reference.mode=audio::WarpMode::RePitch;
        reference.formantScale=std::exp2(1./12);
        const auto prepared=audio::prepareWarp(reference);
        if(!prepared)throw std::runtime_error(prepared.detail);
        audio::WavReader wav(prepared.prepared->file);
        std::array<float,8> expected{};
        wav.seek(static_cast<std::uint64_t>(reading.end-4));
        if(wav.read(expected.data(),4)!=4)throw std::runtime_error("read independent relative PCM tail");

        SessionSpec spec{2,static_cast<double>(reading.rate),64};
        f.session.graph().setFadeFrames(0);
        if(!f.session.load(*f.store,{},spec))throw std::runtime_error(f.session.error());
        f.session.transport().locate(start+reading.end-4);
        f.session.transport().play();
        const auto heard=f.render(8,Precision::Float32);
        std::printf("Relative Warp %u Hz curve %d, boundary %d, skipped %lld: anchor %llu duration %lld expected %lld; exclusive %+.7f/%+.7f\n",
                    static_cast<unsigned>(reading.rate),reading.curve,static_cast<int>(reading.boundary),
                    static_cast<long long>(reading.skip),
                    static_cast<unsigned long long>(anchor),static_cast<long long>(end),static_cast<long long>(reading.end),
                    heard[8],heard[9]);
        check(f.session.beginRender().sampleAtTick(origin)==start && expected[6]>.1f && expected[7]<-.1f &&
                  std::equal(expected.begin(),expected.end(),heard.begin()) &&
                  std::all_of(heard.begin()+8,heard.end(),[](double x){return x==0;}) &&
                  f.session.problems().empty() && f.session.clips()->underrunSamples()==0,
              "reopened Warp keeps exact signed PCM before its locally integrated exclusive end");
    }
}

void sourceRelativeHalfFrame() {
    steppedPreparedWarpProjection();
    struct Case { std::uint32_t rate; std::int64_t bpm,origin,tick,offset; };
    const std::array cases{
        Case{48000,120,233*2*q,46129083,0},
        Case{44100,160,q,46144384,q}
    };
    for (const auto& c : cases) {
        const auto bpm=static_cast<double>(c.bpm), rate=static_cast<double>(c.rate);
        const auto denominator=q*c.bpm;
        const auto round=[&](std::int64_t tick) {
            return (tick*60*c.rate+denominator/2)/denominator;
        };
        check((c.tick*60*c.rate)%denominator==denominator/2,
              "relative Warp fixture places the saved marker exactly on a half frame");
        const TempoMap flat{{{0,bpm,0}}};
        const auto interior=c.origin+11*q;
        const TempoMap mixed{{{0,90,2,0.4},{10*q,bpm,0},{interior+c.tick+q,105,0}}};
        for (const auto delta : {-1,0,1}) {
            const auto tick=c.tick+delta;
            const std::array markers{WarpMarker{0,0},WarpMarker{9000,tick}};
            const auto project=[&](const TempoMap& tempo,std::int64_t origin) {
                const WarpArrangementClock clock(tempo,rate);
                return warpSourceSamples(tempo,origin,tick,rate)==round(tick) &&
                       warpSourceSamples(clock,origin,tick,rate)==round(tick) &&
                       projectWarpAnchors(markers,tempo,origin,rate).back().outputFrame==
                           static_cast<std::uint64_t>(round(tick)) &&
                       projectWarpAnchors(markers,tempo,clock,origin,rate).back().outputFrame==
                           static_cast<std::uint64_t>(round(tick));
            };
            check(project(flat,c.origin) && project(flat,-q/2) &&
                      project(flat,-2*c.tick) && project(mixed,interior),
                  "Warp source windows and prepared anchors round relative ticks independently of placement");
        }
        const auto expectedEnd=round(c.origin+c.tick);
        check(round(c.origin+c.offset)-round(c.offset)+round(c.tick)==expectedEnd,
              "the fixture's rounded placement and relative source clocks agree at End");
        for (const bool prepared : {false,true}) {
            Fixture f(c.rate);
            const auto sourceFrames=c.rate/4;
            const std::vector<float> pcm(static_cast<std::size_t>(sourceFrames)*2,0.45f);
            {
                audio::WavWriter writer(f.temporary.path()/"source.wav",c.rate,2,audio::WavFormat::Float32);
                writer.write(pcm.data(),sourceFrames);writer.close();
            }
            {
                auto& db=f.store->db();
                db.exec("DELETE FROM tempo_map;");
                SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,?)");
                tempo.bind(1,c.bpm);tempo.exec();
                SQLite::Statement clip(db,"UPDATE clips SET pos_ticks=?,length_ticks=?,content_offset_ticks=?");
                clip.bind(1,c.origin+c.offset);clip.bind(2,c.tick+q);clip.bind(3,c.offset);clip.exec();
                const auto map=audio::writeWarpMap(std::vector<WarpMarker>{
                    {0,0},{sourceFrames*3/4,c.tick},{sourceFrames,c.tick+2*q}},sourceFrames);
                // A nonzero formant setting selects the prepared reader.
                SQLite::Statement audio(db,"UPDATE audio_clips SET warp_mode='re-pitch',warp_markers=?,formant_shift=?");
                audio.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));
                audio.bind(2,prepared?1:0);audio.exec();
                SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                end.bind(1,c.tick);end.exec();
            }
            StoreError error{};
            f.store.reset();
            f.store=Store::open(f.temporary.path()/"song.adi",error);
            if(!f.store)throw std::runtime_error(toString(error));
            const SessionSpec spec{2,rate,64};
            f.session.graph().setFadeFrames(0);
            if(!f.session.load(*f.store,{},spec))throw std::runtime_error(f.session.error());
            f.session.transport().locate(expectedEnd-4);f.session.transport().play();
            const auto heard=f.render(8,Precision::Float32);
            check(std::abs(heard[6])>0.1 && heard[8]==0 && f.session.clips()->underrunSamples()==0,
                  prepared ? "reopened prepared Warp plays the final frame before musical End"
                           : "reopened native Warp plays the final frame before musical End");
        }
    }
}
void nativeEndAtHeldHalfFrame() {
    constexpr std::uint32_t rate = 44100;
    struct Case { std::int64_t bpm, tie; std::uint32_t sourceAtEnd; };
    constexpr std::array cases{Case{120,196768,753},Case{55,6292,70}};
    static_assert(cases[0].tie * 60 * rate * 2 == 1505 * q * cases[0].bpm);
    static_assert(cases[1].tie * 60 * rate * 2 == 105 * q * cases[1].bpm);
    for (const auto& [bpm,tie,sourceAtEnd] : cases) {
        for (const bool cropped : {false,true}) {
            const auto frames = sourceAtEnd + (cropped ? 147U : 0U);
            for (const int delta : {-1,0,1}) {
                const auto tick = tie + delta;
                const auto end = (tick*60*rate + q*bpm/2) / (q*bpm);
                Fixture f(rate);
                std::vector<float> pcm(static_cast<std::size_t>(frames)*2);
                for (std::size_t i=0;i<pcm.size();i+=2) {
                    pcm[i]=.40f;
                    pcm[i+1]=-.30f;
                }
                {
                    audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                    writer.write(pcm.data(),frames);
                    writer.close();
                }
                {
                    auto& db=f.store->db();
                    db.exec("DELETE FROM tempo_map");
                    SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,?)");
                    tempo.bind(1,bpm);
                    tempo.exec();
                    std::vector<WarpMarker> markers{{0,0},{sourceAtEnd,tick}};
                    if (cropped) markers.push_back({frames,tick+q/8});
                    const auto map=audio::writeWarpMap(markers,frames);
                    if (!map) throw std::runtime_error("write fixed native Warp end");
                    SQLite::Statement row(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='re-pitch',warp_markers=?");
                    row.bind(1,frames);
                    row.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                    row.exec();
                    if (cropped) {
                        SQLite::Statement trim(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                        trim.bind(1,tick);
                        trim.exec();
                    }
                }
                StoreError error{};
                f.store.reset();
                f.store=Store::open(f.temporary.path()/"song.adi",error);
                if (!f.store) throw std::runtime_error(toString(error));
                f.session.graph().setFadeFrames(0);
                if (!f.session.load(*f.store,{}, {2,rate,64})) throw std::runtime_error(f.session.error());
                {
                    auto block=f.session.beginRender();
                    check(block.sampleAtTick(tick)==end,"held clock places the authored Warp end on the independent sample");
                }
                f.session.transport().locate(end-4);
                f.session.transport().play();
                const auto heard=f.render(8,Precision::Float32);
                std::printf("Held native Warp %lld BPM end %lld (delta %d, cropped %d): final %.6f/%.6f, next %.6f/%.6f\n",
                            static_cast<long long>(bpm),static_cast<long long>(end),delta,cropped,
                            heard[6],heard[7],heard[8],heard[9]);
                check(f.session.problems().empty() && f.session.clips()->underrunSamples()==0 &&
                      heard[6]>.15 && heard[7]<-.1 &&
                      std::all_of(heard.begin()+8,heard.end(),[](double value) { return value==0; }),
                      "reopened native Warp sounds the final signed stereo frame and stops at its exact end");
            }
        }
    }
}
enum class SteppedNativeEnd {
    Crop, ReverseCrop, ReverseNatural, ReverseNaturalAcrossStep, ForwardNatural, ForwardNaturalAcrossStep
};

void nativeEndAfterIntegralTempoStep(SteppedNativeEnd kind, Precision width = Precision::Float32) {
    constexpr std::uint32_t rate = 44100, trimmedSourceFrames = 217, cropSourceFrame = 70;
    constexpr std::int64_t step = 137280, stepFrame = 525, tie = 6292;
    constexpr std::int64_t denominator = q * 55;
    static_assert(step * 60 * rate == stepFrame * q * 120);
    static_assert(tie * 60 * rate * 2 == 105 * denominator);
    const bool crossesStep = kind == SteppedNativeEnd::ReverseNaturalAcrossStep ||
        kind == SteppedNativeEnd::ForwardNaturalAcrossStep;
    const bool natural = kind == SteppedNativeEnd::ReverseNatural ||
        kind == SteppedNativeEnd::ForwardNatural || crossesStep;
    const bool reflected = kind == SteppedNativeEnd::ReverseCrop || kind == SteppedNativeEnd::ReverseNatural ||
        kind == SteppedNativeEnd::ReverseNaturalAcrossStep;
    const auto origin = crossesStep ? 0 : step;
    const std::uint32_t signalFrames = crossesStep ? 768 : natural ? cropSourceFrame : trimmedSourceFrames;
    for (const int delta : {-1,0,1}) {
        const auto localEnd = step-origin+tie+delta;
        const auto end = stepFrame + ((tie+delta) * 60 * rate + denominator/2) / denominator;
        const auto render = [&](bool tested) {
            const bool reverse = tested && reflected;
            const auto frames = natural && !tested ? 2*signalFrames : signalFrames;
            Fixture f(rate);
            {
                std::vector<float> stereo(frames * 2,0.0f);
                for (std::uint32_t frame = 0; frame < signalFrames; ++frame) {
                    const auto position = reverse ? signalFrames-1-frame : frame;
                    stereo[frame*2] = .32f + static_cast<float>((position*11)%61)/1024;
                    stereo[frame*2+1] = -.24f - static_cast<float>((position*13)%53)/1024;
                }
                audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                writer.write(stereo.data(),frames);
                writer.close();
            }
            {
                auto& db = f.store->db();
                db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(137280,55)");
                SQLite::Statement position(db,"UPDATE clips SET pos_ticks=? WHERE id=7");
                position.bind(1,origin);
                position.exec();
                const auto middle = natural ? WarpMarker{signalFrames,localEnd} :
                    reverse ? WarpMarker{frames-cropSourceFrame,q/8} : WarpMarker{cropSourceFrame,localEnd};
                std::vector<WarpMarker> markers{{0,0},middle};
                if (!natural) markers.push_back({frames,localEnd+q/8});
                else if (!tested) markers.push_back({frames,2*localEnd});
                const auto map = audio::writeWarpMap(markers,frames);
                if (!map) throw std::runtime_error("write stepped native Re-Pitch source markers");
                SQLite::Statement media(db,"UPDATE audio_clips SET warp_mode='re-pitch',src_len_frames=?,"
                                           "warp_markers=?,reverse=? WHERE clip_id=7");
                media.bind(1,frames);
                media.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                media.bind(3,reverse ? 1 : 0);
                media.exec();
                if (tested && !natural) {
                    SQLite::Statement crop(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                    crop.bind(1,localEnd);
                    crop.exec();
                }
            }
            StoreError error{};
            f.store.reset();
            f.store = Store::open(f.temporary.path()/"song.adi",error);
            if (!f.store) throw std::runtime_error(toString(error));
            const auto load = [&](Session& session) {
                session.graph().setFadeFrames(0);
                SessionSpec spec{2,rate,1024};
                spec.precision = width;
                if (!session.load(*f.store,{},spec)) throw std::runtime_error(session.error());
            };
            load(f.session);
            check(f.session.beginRender().sampleAtTick(origin+localEnd)==end,
                  "the Arrangement clock owns the independently calculated stepped End");
            f.session.transport().play();
            const auto allocations = callbackAllocations.load();
            const auto reads = audio::callbackFileIo.load();
            constexpr std::int32_t seekFrames = 6;
            const auto pcm = f.render(static_cast<std::size_t>(end+seekFrames+1),width);
            check(f.session.graph().renderedLatency()==0 && f.session.problems().empty() &&
                      !f.session.clips()->underrunSamples(),
                  "the saved stepped Re-Pitch has no processor delay or source faults");
            if (tested) {
                bool seeksMatch = true;
                for (const int seek : {-1,0,1}) {
                    Session cold;
                    load(cold);
                    cold.transport().locate(end+seek);
                    cold.transport().play();
                    if (!cold.clips()->prime(std::chrono::seconds(5)))
                        throw std::runtime_error("prime the cold saved End boundary");
                    std::array<float,seekFrames> left{},right{};
                    std::array<double,seekFrames> left64{},right64{};
                    float* out[]{left.data(),right.data()};
                    double* out64[]{left64.data(),right64.data()};
                    AudioIo io;
                    io.frames=seekFrames;io.numOut=2;
                    if (width==Precision::Float32) io.out=out; else io.out64=out64;
                    {audio::CallbackScope scope;cold.process(io);}
                    const auto first = static_cast<std::size_t>(end+seek)*2;
                    for (std::size_t i = 0; i < left.size(); ++i) {
                        const auto a = width==Precision::Float32 ? left[i] : left64[i];
                        const auto b = width==Precision::Float32 ? right[i] : right64[i];
                        seeksMatch = seeksMatch && a==pcm[first+i*2] && b==pcm[first+i*2+1];
                    }
                    seeksMatch = seeksMatch && cold.problems().empty() && !cold.clips()->underrunSamples();
                }
                check(seeksMatch,"cold seeks before, at, and after the stepped native End agree with rolling stereo");
            }
            check(callbackAllocations.load()==allocations && audio::callbackFileIo.load()==reads,
                  "stepped Re-Pitch allocates and reads only away from the callback");
            return pcm;
        };
        auto reference = render(false);
        const auto result = render(true);
        const auto sample = static_cast<std::size_t>(end)*2;
        const auto minimum = natural ? .05 : .15;
        check(reference[sample-2]>minimum && reference[sample-1]<-minimum &&
                  (natural || (reference[sample]>.15 && reference[sample+1]<-.15)),
              "the independent reference has signed stereo on the final frame");
        std::printf("Stepped native End kind %d, delta %d, exclusive %lld: last %.7f/%.7f, reference %.7f/%.7f\n",
                    static_cast<int>(kind),delta,static_cast<long long>(end),result[sample-2],result[sample-1],reference[sample-2],reference[sample-1]);
        std::fill(reference.begin()+static_cast<std::ptrdiff_t>(sample),reference.end(),0.0);
        check(result==reference,"the saved native route retains matching signed stereo through the exact exclusive End");
    }
}

void nativeOneShotAfterIntegralTempoStep(bool cropped, bool reflected) {
    constexpr std::uint32_t rate = 44100, frames = 105;
    constexpr std::int64_t step = 137280, stepFrame = 525, tie = 6292, denominator = q*55;
    constexpr auto sourceEnd = 2*tie;
    static_assert(step*60*rate==stepFrame*q*120);
    static_assert(tie*60*rate*2==105*denominator);
    const auto heldFrame = [](std::int64_t tick) {
        return (tick*60*rate + denominator/2)/denominator;
    };
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        for (const int delta : {-1,0,1}) {
            const auto start = heldFrame(tie+delta), end = heldFrame(tie+delta+sourceEnd);
            const auto hear = [&](bool stepped) {
                Fixture f(rate);
                const bool reverse = stepped && reflected;
                const auto sourceFrames = cropped ? 2*frames : frames;
                {
                    std::vector<float> stereo(sourceFrames*2);
                    const auto sample = [&](std::uint32_t frame) {
                        return (reverse ? sourceFrames-1-frame : frame)*2;
                    };
                    for (std::uint32_t frame=0; frame<sourceFrames; ++frame) {
                        stereo[sample(frame)] = .32f + static_cast<float>((frame*11)%61)/1024;
                        stereo[sample(frame)+1] = -.24f - static_cast<float>((frame*13)%53)/1024;
                    }
                    stereo[sample(0)]=.6f; stereo[sample(0)+1]=-.47f;
                    stereo[sample(1)]=-.36f; stereo[sample(1)+1]=.28f;
                    audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                    writer.write(stereo.data(),sourceFrames);
                    writer.close();
                }
                const auto shift = stepped ? stepFrame : 0;
                const auto tick = (stepped ? step : 0)+tie+delta;
                {
                    auto& db = f.store->db();
                    db.exec(stepped ?
                        "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(137280,55)" :
                        "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,55)");
                    SQLite::Statement row(db,"UPDATE clips SET pos_ticks=?,length_ticks=? WHERE id=7");
                    row.bind(1,tick); row.bind(2,sourceEnd+q/64); row.exec();
                    std::vector<WarpMarker> markers{{0,0},{frames,sourceEnd}};
                    if (cropped) markers.push_back({sourceFrames,2*sourceEnd});
                    const auto map = audio::writeWarpMap(markers,sourceFrames);
                    if (!map) throw std::runtime_error("write the saved native one-shot map");
                    SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='re-pitch',"
                                               "warp_markers=?,reverse=? WHERE clip_id=7");
                    media.bind(1,sourceFrames); media.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                    media.bind(3,reverse ? 1 : 0); media.exec();
                    if (cropped) {
                        SQLite::Statement crop(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                        crop.bind(1,sourceEnd); crop.exec();
                    }
                }
                StoreError error{};
                f.store.reset();
                f.store = Store::open(f.temporary.path()/"song.adi",error);
                if (!f.store) throw std::runtime_error(toString(error));
                f.session.graph().setFadeFrames(0);
                SessionSpec spec{2,rate,1024};
                spec.precision=width;
                if (!f.session.load(*f.store,{},spec)) throw std::runtime_error(f.session.error());
                {
                    auto block=f.session.beginRender();
                    check(block.sampleAtTick(tick)==shift+start && block.sampleAtTick(tick+sourceEnd)==shift+end,
                          "the saved one-shot has the independently rounded Start and End");
                }
                f.session.transport().play();
                constexpr std::int32_t tail = 8;
                auto pcm = f.render(static_cast<std::size_t>(shift+end+tail),width);
                const auto noErrors = [&] {
                    return f.session.graph().renderedLatency()==0 && f.session.problems().empty() &&
                        f.session.clips()->underrunSamples()==0;
                };
                check(noErrors(),"the reopened native one-shot rolls without source faults");
                if (stepped) {
                    bool seeksMatch = true;
                    for (const auto boundary : {start,end}) {
                        for (const int offset : {-1,0,1}) {
                            const auto at = shift+boundary+offset;
                            f.session.transport().locate(at);
                            const auto sought=f.render(tail-1,width);
                            seeksMatch = seeksMatch && std::ranges::equal(sought,
                                std::span(pcm).subspan(static_cast<std::size_t>(at*2),sought.size()));
                        }
                    }
                    check(seeksMatch && noErrors(),"one-shot seeks around Start and End match rolling stereo");
                }
                pcm.erase(pcm.begin(),pcm.begin()+static_cast<std::ptrdiff_t>(shift*2));
                return pcm;
            };
            const auto reference=hear(false), actual=hear(true);
            const auto first=static_cast<std::size_t>(start*2), exclusive=static_cast<std::size_t>(end*2);
            const auto signedBoundaries = [&](const std::vector<double>& pcm) {
                return pcm[first]>.45 && pcm[first+1]<-.35 && pcm[first+2]<-.20 && pcm[first+3]>.15 &&
                    pcm[exclusive-2]>.2 && pcm[exclusive-1]<-.15 &&
                    std::all_of(pcm.begin(),pcm.begin()+static_cast<std::ptrdiff_t>(first),[](double sample){return sample==0;}) &&
                    std::all_of(pcm.begin()+static_cast<std::ptrdiff_t>(exclusive),pcm.end(),[](double sample){return sample==0;});
            };
            std::printf("Native one-shot after step delta %d width %d crop %d reverse %d [%lld,%lld): "
                        "head %.8f/%.8f, reference %.8f/%.8f; tail %.8f then %.8f, reference %.8f then %.8f\n",
                        delta,static_cast<int>(width),cropped,reflected,
                        static_cast<long long>(stepFrame+start),static_cast<long long>(stepFrame+end),
                        actual[first],actual[first+1],reference[first],reference[first+1],
                        actual[exclusive-2],actual[exclusive],reference[exclusive-2],reference[exclusive]);
            check(signedBoundaries(reference),"the held reference sounds the signed Start and last frame with exact silence outside");
            check(signedBoundaries(actual) && actual==reference,
                  "the saved one-shot after the tempo step matches the shifted held stereo reference through its End");
        }
    }
}

void steppedNativeOneShots() {
    for (const auto cropped : {false,true})
        for (const auto reflected : {false,true})
            nativeOneShotAfterIntegralTempoStep(cropped,reflected);
}

void steppedNativeBeatsAndTexture(bool cropped, bool reverse = false) {
    constexpr std::uint32_t rate = 44100, frames = 6000;
    constexpr std::int64_t step = 137280, stepFrame = 525, tie = 6292, denominator = q*55;
    const auto headTick = (reverse ? 61 : 41)*tie;
    constexpr auto sourceEnd = 40*tie;
    const auto audibleEnd = cropped ? 24*tie : sourceEnd;
    static_assert(step*60*rate==stepFrame*q*120);
    static_assert(tie*60*rate*2==105*denominator);
    const auto heldFrame = [](std::int64_t tick) {
        return (tick*60*rate + denominator/2)/denominator;
    };
    for (const std::string_view mode : {"beats","texture"}) {
        for (const auto width : {Precision::Float32,Precision::Float64}) {
            for (const int delta : {-1,0,1}) {
                const auto start = heldFrame(headTick+delta), end = heldFrame(headTick+delta+audibleEnd);
                const auto hear = [&](bool stepped) {
                    Fixture f(rate);
                    {
                        std::vector<float> stereo(frames*2);
                        for (std::uint32_t frame=0; frame<frames; ++frame) {
                            stereo[frame*2] = .35f + static_cast<float>((frame*11)%61)/1024;
                            stereo[frame*2+1] = -.25f - static_cast<float>((frame*13)%53)/1024;
                        }
                        stereo[0]=.65f; stereo[1]=-.51f;
                        stereo[2]=-.38f; stereo[3]=.27f;
                        audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                        writer.write(stereo.data(),frames);
                        writer.close();
                    }
                    const auto shift = stepped ? stepFrame : 0;
                    const auto tick = (stepped ? step : 0)+headTick+delta;
                    {
                        auto& db = f.store->db();
                        db.exec(stepped ?
                            "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(137280,55)" :
                            "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,55)");
                        SQLite::Statement row(db,"UPDATE clips SET pos_ticks=?,length_ticks=? WHERE id=7");
                        row.bind(1,tick); row.bind(2,sourceEnd+q/64); row.exec();
                        if (cropped) {
                            SQLite::Statement crop(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                            crop.bind(1,audibleEnd); crop.exec();
                        }
                        const auto map = audio::writeWarpMap(std::array{
                            WarpMarker{0,0},WarpMarker{3000,21*tie},WarpMarker{frames,sourceEnd}},frames);
                        if (!map) throw std::runtime_error("write the saved native Warp map");
                        SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode=?,"
                                                   "warp_markers=?,reverse=? WHERE clip_id=7");
                        media.bind(1,frames); media.bind(2,mode.data());
                        media.bind(3,map.bytes.data(),static_cast<int>(map.bytes.size()));
                        media.bind(4,reverse ? 1 : 0); media.exec();
                    }
                    StoreError error{};
                    f.store.reset();
                    f.store = Store::open(f.temporary.path()/"song.adi",error);
                    if (!f.store) throw std::runtime_error(toString(error));
                    const auto load = [&](Session& session) {
                        session.graph().setFadeFrames(0);
                        SessionSpec spec{2,rate,1024};
                        spec.precision=width;
                        if (!session.load(*f.store,{},spec)) throw std::runtime_error(session.error());
                    };
                    const auto native = [&](Session& session) {
                        return session.graph().renderedLatency()==0 && session.problems().empty() &&
                            session.clips()->underrunSamples()==0;
                    };
                    load(f.session);
                    {
                        auto block=f.session.beginRender();
                        check(block.sampleAtTick(tick)==shift+start && block.sampleAtTick(tick+audibleEnd)==shift+end,
                              "the reopened native mode owns the rounded Arrangement Start and End");
                    }
                    f.session.transport().play();
                    constexpr std::int32_t seekFrames=8;
                    auto pcm=f.render(static_cast<std::size_t>(shift+end+seekFrames+1),width);
                    check(native(f.session),"the saved native mode renders without delay, preparation notices or source faults");
                    if (stepped) {
                        bool seeksMatch=true;
                        for (const auto boundary : {start,end}) for (const int offset : {-1,0,1}) {
                            Session cold;
                            load(cold);
                            const auto at=shift+boundary+offset;
                            cold.transport().locate(at);
                            cold.transport().play();
                            if (!cold.clips()->prime(std::chrono::seconds(5)))
                                throw std::runtime_error("prime the cold native one-shot");
                            std::array<float,seekFrames> left{},right{};
                            std::array<double,seekFrames> left64{},right64{};
                            float* out[]{left.data(),right.data()};
                            double* out64[]{left64.data(),right64.data()};
                            AudioIo io;
                            io.frames=seekFrames; io.numOut=2;
                            if (width==Precision::Float32) io.out=out; else io.out64=out64;
                            {audio::CallbackScope scope;cold.process(io);}
                            const auto first=static_cast<std::size_t>(at)*2;
                            for (std::size_t frame=0; frame<seekFrames; ++frame) {
                                const auto a=width==Precision::Float32 ? left[frame] : left64[frame];
                                const auto b=width==Precision::Float32 ? right[frame] : right64[frame];
                                seeksMatch=seeksMatch && a==pcm[first+frame*2] && b==pcm[first+frame*2+1];
                            }
                            seeksMatch=seeksMatch && native(cold);
                        }
                        check(seeksMatch,"cold native seeks around both boundaries match rolling stereo");
                    }
                    pcm.erase(pcm.begin(),pcm.begin()+static_cast<std::ptrdiff_t>(shift*2));
                    return pcm;
                };
                const auto reference=hear(false), actual=hear(true);
                const auto first=static_cast<std::size_t>(start)*2, exclusive=static_cast<std::size_t>(end)*2;
                const auto exact=[&](const std::vector<double>& pcm) {
                    const auto from=pcm.begin()+static_cast<std::ptrdiff_t>(first);
                    const auto to=pcm.begin()+static_cast<std::ptrdiff_t>(exclusive);
                    return pcm[first]>.03 && pcm[first+1]<-.02 && pcm[exclusive-2]>.03 && pcm[exclusive-1]<-.02 &&
                        std::all_of(pcm.begin(),from,[](double sample){return sample==0;}) &&
                        std::all_of(to,pcm.end(),[](double sample){return sample==0;});
                };
                std::printf("Native %s reverse %d crop %d delta %d width %d [%lld,%lld): head %.8f/%.8f, held %.8f/%.8f; "
                            "tail %.8f then %.8f, held %.8f then %.8f\n",mode.data(),reverse,cropped,delta,static_cast<int>(width),
                            static_cast<long long>(stepFrame+start),static_cast<long long>(stepFrame+end),
                            actual[first],actual[first+1],reference[first],reference[first+1],
                            actual[exclusive-2],actual[exclusive],reference[exclusive-2],reference[exclusive]);
                check(exact(reference),"the independent held native reference preserves signed boundaries and outside silence");
                check(exact(actual) && actual==reference,
                      "native Beats and Texture inside a held interval match the shifted constant-tempo waveform");
            }
        }
    }
}

void steppedHeldNativeLoops(int control = 0, bool trimmed = false) {
    constexpr std::uint32_t rate = 44100;
    constexpr std::size_t loopBeginFrame = 7000;
    const std::uint32_t frames = trimmed ? 24000 : 6000;
    constexpr std::int64_t step = 137280, stepFrame = 525, tie = 6292, denominator = q*55;
    const auto sourceTick=(control==2 ? 13 : 41)*tie + (trimmed ? tie : 0);
    constexpr auto sourceEnd=40*tie;
    constexpr auto loopTicks=21*tie;
    const auto loopBegin=trimmed ? 7*tie : 0;
    const auto contentOffset=trimmed ? 9*tie : 0;
    const auto headTick=sourceTick+contentOffset;
    const auto audibleEnd=loopBegin+4*loopTicks-contentOffset;
    const auto futureTempoOffset=(control==3 ? 13 : 4)*tie;
    const std::array markers{WarpMarker{0,0},
        trimmed ? WarpMarker{loopBeginFrame,loopBegin} : WarpMarker{3000,loopTicks},
        WarpMarker{frames,sourceEnd}};
    static_assert(step*60*rate==stepFrame*q*120);
    static_assert(tie*60*rate*2==105*denominator);
    const auto heldFrame = [](std::int64_t tick) {
        return (tick*60*rate + denominator/2)/denominator;
    };
    for (const std::string_view mode : {"beats","texture"}) {
        for (const auto width : {Precision::Float32,Precision::Float64}) {
            for (const int delta : {-1,0,1}) {
                if (control != 0 && (delta != 0 || width != Precision::Float32)) continue;
                if ((control==2 && mode=="beats") || (control==3 && mode=="texture")) continue;
                const auto start = heldFrame(headTick+delta), end = heldFrame(headTick+delta+audibleEnd);
                const auto hear = [&](bool stepped) {
                    Fixture f(rate);
                    std::vector<float> stereo(frames*2);
                    {
                        for (std::uint32_t frame=0; frame<frames; ++frame) {
                            stereo[frame*2] = .35f + static_cast<float>((frame*11)%61)/1024;
                            stereo[frame*2+1] = -.25f - static_cast<float>((frame*13)%53)/1024;
                        }
                        stereo[0]=.65f; stereo[1]=-.51f;
                        stereo[2]=-.38f; stereo[3]=.27f;
                        if (trimmed) {
                            stereo[loopBeginFrame*2]=.65f; stereo[loopBeginFrame*2+1]=-.51f;
                            stereo[loopBeginFrame*2+2]=-.38f; stereo[loopBeginFrame*2+3]=.27f;
                        }
                        audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                        writer.write(stereo.data(),frames);
                        writer.close();
                    }
                    const auto shift = stepped ? stepFrame : 0;
                    const auto tick = (stepped ? step : 0)+headTick+delta;
                    {
                        auto& db = f.store->db();
                        db.exec(stepped ?
                            "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(137280,55)" :
                            "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,55)");
                        SQLite::Statement row(db,"UPDATE clips SET pos_ticks=?,length_ticks=?,loop_enabled=1,"
                                                  "loop_start_ticks=?,loop_len_ticks=?,content_offset_ticks=? WHERE id=7");
                        row.bind(1,tick); row.bind(2,audibleEnd); row.bind(3,loopBegin);
                        row.bind(4,loopTicks); row.bind(5,contentOffset); row.exec();
                        if (stepped && (control==1 || control==3)) {
                            SQLite::Statement future(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,110)");
                            future.bind(1,tick+audibleEnd+futureTempoOffset);
                            future.exec();
                        }
                        const auto map = audio::writeWarpMap(markers,frames);
                        if (!map) throw std::runtime_error("write the saved native Warp map");
                        SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode=?,"
                                                   "warp_markers=? WHERE clip_id=7");
                        media.bind(1,frames); media.bind(2,mode.data());
                        media.bind(3,map.bytes.data(),static_cast<int>(map.bytes.size())); media.exec();
                    }
                    StoreError error{};
                    f.store.reset();
                    f.store = Store::open(f.temporary.path()/"song.adi",error);
                    if (!f.store) throw std::runtime_error(toString(error));
                    const auto load = [&](Session& session) {
                        session.graph().setFadeFrames(0);
                        SessionSpec spec{2,rate,1024};
                        spec.precision=width;
                        if (!session.load(*f.store,{},spec)) throw std::runtime_error(session.error());
                    };
                    const auto native = [&](Session& session) {
                        return session.graph().renderedLatency()==0 && session.problems().empty() &&
                            session.clips()->underrunSamples()==0;
                    };
                    load(f.session);
                    {
                        auto block=f.session.beginRender();
                        check(block.sampleAtTick(tick)==shift+start && block.sampleAtTick(tick+audibleEnd)==shift+end,
                              "the reopened native mode owns the rounded Arrangement Start and End");
                    }
                    f.session.transport().play();
                    constexpr std::int32_t seekFrames=8;
                    auto pcm=f.render(static_cast<std::size_t>(shift+end+seekFrames+1),width);
                    check(native(f.session),"the saved native mode renders without delay, preparation notices or source faults");
                    if (stepped) {
                        bool seeksMatch=true;
                        const auto wrapTick=sourceTick+delta+loopBegin;
                        const auto firstWrap=heldFrame(wrapTick+loopTicks);
                        const auto secondWrap=heldFrame(wrapTick+2*loopTicks);
                        const auto thirdWrap=heldFrame(wrapTick+3*loopTicks);
                        for (const auto boundary : {start,firstWrap,secondWrap,thirdWrap,end}) for (const int offset : {-1,0,1}) {
                            Session cold;
                            load(cold);
                            const auto at=shift+boundary+offset;
                            cold.transport().locate(at);
                            cold.transport().play();
                            if (!cold.clips()->prime(std::chrono::seconds(5)))
                                throw std::runtime_error("prime the cold native loop");
                            std::array<float,seekFrames> left{},right{};
                            std::array<double,seekFrames> left64{},right64{};
                            float* out[]{left.data(),right.data()};
                            double* out64[]{left64.data(),right64.data()};
                            AudioIo io;
                            io.frames=seekFrames; io.numOut=2;
                            if (width==Precision::Float32) io.out=out; else io.out64=out64;
                            {audio::CallbackScope scope;cold.process(io);}
                            const auto first=static_cast<std::size_t>(at)*2;
                            for (std::size_t frame=0; frame<seekFrames; ++frame) {
                                const auto a=width==Precision::Float32 ? left[frame] : left64[frame];
                                const auto b=width==Precision::Float32 ? right[frame] : right64[frame];
                                seeksMatch=seeksMatch && a==pcm[first+frame*2] && b==pcm[first+frame*2+1];
                            }
                            seeksMatch=seeksMatch && native(cold);
                        }
                        check(seeksMatch,"cold native seeks around Start, all three wraps and End match rolling stereo");
                    }
                    if (stepped && (control==1 || control==2)) {
                        TempoMap map;
                        map.events = {{0,120,0},{step,55,0}};
                        if (control==1) map.events.push_back({tick+audibleEnd+futureTempoOffset,110,0});
                        const WarpArrangementClock clock(map,rate);
                        audio::WarpRenderPlan plan;
                        plan.source=f.temporary.path()/"source.wav";
                        plan.sourceFrames=frames;
                        plan.outputRate=rate;
                        plan.mode=mode=="beats" ? audio::WarpMode::Beats : audio::WarpMode::Texture;
                        // Independent projection through the dynamic processor.
                        // This reader receives no held Arrangement certificate.
                        WarpClipPlayer dynamic(clock,std::move(plan),{markers.begin(),markers.end()},rate,2,
                                               static_cast<double>(tick-contentOffset),static_cast<double>(sourceEnd),
                                               static_cast<double>(loopBegin),static_cast<double>(loopTicks));
                        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                        while (!dynamic.prepare()) {
                            if (std::chrono::steady_clock::now()>=deadline)
                                throw std::runtime_error("prepare dynamic reference onset data");
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }
                        const audio::WarpStreamInput input{&stereo,[](void* context,std::int64_t frame,
                                                                     std::uint16_t channel) noexcept {
                            const auto& samples=*static_cast<const std::vector<float>*>(context);
                            if (frame<0 || static_cast<std::size_t>(frame)>=samples.size()/2) return 0.0f;
                            return samples[static_cast<std::size_t>(frame)*2+channel];
                        }};
                        bool same=true;
                        for (auto at=shift+start;at<shift+end;++at) {
                            std::array<float,2> output{};
                            const auto index=static_cast<std::size_t>(at)*2;
                            same=same && dynamic.renderFrame(at,input,output) &&
                                pcm[index]==output[0] && pcm[index+1]==output[1];
                        }
                        check(same,"a Beats slice or Texture grain touching another tempo keeps the full dynamic waveform");
                    }
                    pcm.erase(pcm.begin(),pcm.begin()+static_cast<std::ptrdiff_t>(shift*2));
                    return pcm;
                };
                const auto reference=hear(false), actual=hear(true);
                const auto first=static_cast<std::size_t>(start)*2, exclusive=static_cast<std::size_t>(end)*2;
                const auto mismatch=std::mismatch(actual.begin(),actual.end(),reference.begin());
                const auto differing=static_cast<std::size_t>(mismatch.first-actual.begin());
                const auto reset=static_cast<std::size_t>(heldFrame(sourceTick+delta+loopBegin+3*loopTicks))*2;
                if (mismatch.first!=actual.end())
                    std::printf("Loop %s delta %d width %d first difference at %zu.%zu: %.8f vs %.8f\n",
                                mode.data(),delta,static_cast<int>(width),differing/2,differing%2,
                                *mismatch.first,*mismatch.second);
                std::printf("Loop %s delta %d width %d third wrap %zu: %.8f/%.8f (reference %.8f/%.8f)\n",
                            mode.data(),delta,static_cast<int>(width),reset/2+static_cast<std::size_t>(stepFrame),
                            actual[reset],actual[reset+1],reference[reset],reference[reset+1]);
                const auto exact=[&](const std::vector<double>& pcm) {
                    const auto from=pcm.begin()+static_cast<std::ptrdiff_t>(first);
                    const auto to=pcm.begin()+static_cast<std::ptrdiff_t>(exclusive);
                    return pcm[first]>.03 && pcm[first+1]<-.02 && pcm[exclusive-2]>.03 && pcm[exclusive-1]<-.02 &&
                        std::all_of(pcm.begin(),from,[](double sample){return sample==0;}) &&
                        std::all_of(to,pcm.end(),[](double sample){return sample==0;});
                };
                std::printf("Native %s delta %d width %d [%lld,%lld): head %.8f/%.8f, held %.8f/%.8f; "
                            "tail %.8f then %.8f, held %.8f then %.8f\n",mode.data(),delta,static_cast<int>(width),
                            static_cast<long long>(stepFrame+start),static_cast<long long>(stepFrame+end),
                            actual[first],actual[first+1],reference[first],reference[first+1],
                            actual[exclusive-2],actual[exclusive],reference[exclusive-2],reference[exclusive]);
                check(exact(reference),"the independent held native reference preserves signed boundaries and outside silence");
                if (control==0 || control==3)
                    check(exact(actual) && actual==reference,
                          "the stepped native loop consumes the same full waveform as the shifted 55 BPM reference");
            }
        }
    }
}

void savedNativeLoopCrossesStep(int stepLap,bool trimmed) {
    constexpr std::uint32_t rate=44100, sourceFrames=49152;
    constexpr std::int64_t step=137280, stepFrame=525, tie=6292, denominator=q*55;
    constexpr std::int64_t pageFrames=(8192*std::int64_t{rate}+47999)/48000;
    static_assert(step*60*rate==stepFrame*q*120 && tie*60*rate*2==105*denominator);
    constexpr std::int64_t sourceTail=150*q/100;
    const std::int64_t loopBegin=trimmed ? 9100 : 0, trimmedOffset=trimmed ? 12111 : 0;
    TempoMap map;
    map.events={{0,120,0},{step,55,0}};
    const WarpArrangementClock clock(map,rate);
    struct ScalarClock {
        const WarpArrangementClock& clock;
        double originTick, originFrame;
        audio::WarpStreamClock view() const noexcept {
            return {this,[](const void* context,double frame) noexcept {
                const auto& self=*static_cast<const ScalarClock*>(context);
                return self.clock.tickAtFrame(frame+self.originFrame)-self.originTick;
            },[](const void* context,double tick) noexcept {
                const auto& self=*static_cast<const ScalarClock*>(context);
                return self.clock.frameAtTick(tick+self.originTick)-self.originFrame;
            },clock.maxTicksPerFrame()};
        }
    };
    struct LoggedSource {
        const std::vector<float>& pcm;
        std::uint64_t pages=0;
        audio::WarpStreamInput view() noexcept {
            return {this,[](void* context,std::int64_t frame,std::uint16_t channel) noexcept {
                auto& self=*static_cast<LoggedSource*>(context);
                if (frame<0 || frame>=sourceFrames) return 0.0f;
                self.pages|=std::uint64_t{1}<<(frame/pageFrames);
                return self.pcm[static_cast<std::size_t>(frame)*2+channel];
            }};
        }
    };
    for (const auto mode : {audio::WarpMode::Beats,audio::WarpMode::Texture})
        for (const auto width : {Precision::Float32,Precision::Float64})
            for (const int delta : {-1,0,1}) {
                const auto lapTicks=(step+tie-loopBegin)/stepLap+delta;
                const auto project=[&](std::int64_t tick) {
                    return tick<=step ? (tick*60*rate+q*120/2)/(q*120) :
                        stepFrame+((tick-step)*60*rate+denominator/2)/denominator;
                };
                const auto wrap=[&](std::int64_t lap) { return project(loopBegin+lap*lapTicks); };
                const auto start=project(trimmedOffset), end=wrap(3);
                const auto firstWrap=wrap(1), secondWrap=wrap(2), crossing=wrap(stepLap);
                const auto beforeStep=step-(stepLap-1)*lapTicks-917;
                const std::array markers{WarpMarker{0,0},WarpMarker{pageFrames+17,beforeStep},
                    WarpMarker{2*pageFrames+5,loopBegin+lapTicks},WarpMarker{sourceFrames,sourceTail}};
                ReversePageAudit rollingPages;
                Fixture f(rate);
                std::vector<float> stereo(sourceFrames*2);
                for (std::uint32_t i=0;i<sourceFrames;++i) {
                    const auto side=i<static_cast<std::uint32_t>(pageFrames) ? 1.0f : -1.0f;
                    stereo[i*2]=side*(.38f + static_cast<float>((i*11)%71)/1024);
                    stereo[i*2+1]=-side*(.25f + static_cast<float>((i*13)%53)/1024);
                }
                {
                    audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                    writer.write(stereo.data(),sourceFrames);writer.close();
                }
                {
                    auto& db=f.store->db();
                    db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
                    SQLite::Statement row(db,"UPDATE clips SET pos_ticks=?,content_offset_ticks=?,length_ticks=?,"
                                                 "loop_enabled=1,loop_start_ticks=?,loop_len_ticks=? WHERE id=7");
                    row.bind(1,trimmedOffset);row.bind(2,trimmedOffset);
                    row.bind(3,loopBegin+3*lapTicks-trimmedOffset);row.bind(4,loopBegin);row.bind(5,lapTicks);row.exec();
                    const auto blob=audio::writeWarpMap(markers,sourceFrames);
                    if (!blob) throw std::runtime_error("write the forward crossing loop map");
                    SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode=?,warp_markers=? WHERE clip_id=7");
                    media.bind(1,sourceFrames);media.bind(2,audio::warpModeName(mode));
                    media.bind(3,blob.bytes.data(),static_cast<int>(blob.bytes.size()));media.exec();
                }
                OpRequest edit;
                edit.opType="project.insertTempoEvent";
                edit.payload={{"pos",step},{"bpm",55},{"curve",0}};
                if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author the real tempo step");
                const auto saved=f.temporary.path()/"saved.adi";
                if (!f.store->saveAs(saved).ok) throw std::runtime_error("save the forward crossing loop");
                f.store.reset();
                StoreError error{};
                f.store=Store::open(saved,error);
                if (!f.store) throw std::runtime_error(toString(error));
                const auto load=[&](Session& session) {
                    SessionSpec spec{2,rate,1024};spec.precision=width;
                    session.graph().setFadeFrames(0);
                    if (!session.load(*f.store,{},spec)) throw std::runtime_error(session.error());
                };
                audio::WarpRenderPlan plan;
                plan.source=f.temporary.path()/"source.wav";plan.sourceFrames=sourceFrames;plan.outputRate=rate;plan.mode=mode;
                if (mode==audio::WarpMode::Beats) {
                    audio::WavReader reader(plan.source);
                    const auto onsets=audio::detectTransients(reader,0,sourceFrames,50);
                    if (!onsets) throw std::runtime_error("read the independent Beats onsets");
                    plan.transients=onsets.frames;
                }
                const audio::StreamingWarp scalar(plan,markers,rate,2);
                const auto expected=[&](std::int64_t first,std::size_t count,LoggedSource& source) {
                    std::vector<double> output(count*2);
                    for (auto at=first;at<end && at<first+static_cast<std::int64_t>(count);++at) {
                        if (at<start) continue;
                        const auto lap=at<firstWrap ? 0 : at<secondWrap ? 1 : 2;
                        const auto processorOrigin=project(lap*lapTicks);
                        const ScalarClock view{clock,static_cast<double>(lap*lapTicks),static_cast<double>(processorOrigin)};
                        std::array<float,2> sample{};
                        if (!scalar.renderFrame(at-processorOrigin,source.view(),view.view(),sample))
                            throw std::runtime_error("stage the independent scalar waveform");
                        const auto i=static_cast<std::size_t>(at-first)*2;
                        output[i]=sample[0];output[i+1]=sample[1];
                    }
                    return output;
                };
                load(f.session);
                f.session.clips()->setRequestSnapshotProbeForTest(&rollingPages.probe);
                {
                    auto block=f.session.beginRender();
                    check(block.sampleAtTick(step)==stepFrame && block.bpmAtTick(step-1)==120 &&
                              block.bpmAtTick(step)==55 && block.sampleAtTick(loopBegin+lapTicks)==firstWrap &&
                              block.sampleAtTick(loopBegin+2*lapTicks)==secondWrap &&
                              block.sampleAtTick(loopBegin+3*lapTicks)==end && block.sampleAtTick(trimmedOffset)==start &&
                              wrap(stepLap-1)<stepFrame && stepFrame<crossing,
                          "the reopened clock changes BPM within a lap before its exact wrap");
                }
                f.session.transport().play();
                const auto pcm=f.render(static_cast<std::size_t>(end+12),width);
                LoggedSource rollingInput{stereo};
                const auto truth=expected(0,pcm.size()/2,rollingInput);
                const auto first=std::mismatch(pcm.begin(),pcm.end(),truth.begin());
                const auto difference=static_cast<std::size_t>(first.first-pcm.begin());
                const auto before=static_cast<std::size_t>(crossing-1)*2, after=before+2;
                if (first.first!=pcm.end()) std::printf("cross %s width %d step lap %d delta %+d wrap %lld end %lld mismatch %lld.%zu "
                    "wrap before %.9f/%.9f expected %.9f/%.9f after %.9f/%.9f expected %.9f/%.9f raw %#llx claimed %#llx\n",
                    audio::warpModeName(mode),static_cast<int>(width),stepLap,delta,static_cast<long long>(crossing),
                    static_cast<long long>(end),first.first==pcm.end() ? -1 : static_cast<long long>(difference/2),difference%2,
                    pcm[before],pcm[before+1],truth[before],truth[before+1],pcm[after],pcm[after+1],truth[after],truth[after+1],
                    static_cast<unsigned long long>(rollingInput.pages),static_cast<unsigned long long>(rollingPages.pages.load()));
                check(pcm==truth,"rolling signed stereo matches scalar DSP with independently rounded exact lap boundaries");
                check((rollingInput.pages&rollingPages.pages.load())==rollingInput.pages &&
                          std::popcount(rollingInput.pages)>=2 && !(rollingPages.pages.load()&(std::uint64_t{1}<<(sourceFrames/pageFrames))),
                      "the real worker claims all raw pages read by the scalar DSP and no distant last page");
                check(!f.session.graph().renderedLatency() && f.session.problems().empty() &&
                          !f.session.clips()->readErrors() && !f.session.clips()->underrunSamples(),
                      "native rolling across the tempo step requires zero latency with no source faults");
                for (const auto seek : {std::max(std::int64_t{0},start-2),stepFrame-3,firstWrap-3,secondWrap-3,end-3}) {
                    ReversePageAudit coldPages;
                    Session cold;
                    load(cold);
                    cold.transport().locate(seek);
                    cold.clips()->setRequestSnapshotProbeForTest(&coldPages.probe);
                    constexpr std::int32_t count=12;
                    waitForReverseSources(cold,seek,count);
                    cold.transport().play();
                    std::array<float,count> left{},right{};
                    std::array<double,count> left64{},right64{};
                    float* out[]{left.data(),right.data()};
                    double* out64[]{left64.data(),right64.data()};
                    AudioIo io;io.frames=count;io.numOut=2;
                    if (width==Precision::Float32) io.out=out; else io.out64=out64;
                    {audio::CallbackScope scope;cold.process(io);}
                    LoggedSource coldInput{stereo};
                    const auto sought=expected(seek,count,coldInput);
                    bool equal=true;
                    for (std::size_t i=0;i<count;++i)
                        equal=equal && (width==Precision::Float32 ? left[i] : left64[i])==sought[i*2] &&
                            (width==Precision::Float32 ? right[i] : right64[i])==sought[i*2+1];
                    if (!equal || (coldInput.pages&coldPages.pages.load())!=coldInput.pages)
                        std::printf("Cold %s width %d step lap %d delta %+d at %lld: PCM %d, raw %#llx, claimed %#llx\n",
                            audio::warpModeName(mode),static_cast<int>(width),stepLap,delta,static_cast<long long>(seek),equal,
                            static_cast<unsigned long long>(coldInput.pages),static_cast<unsigned long long>(coldPages.pages.load()));
                    check(equal,"the cold signed window agrees across the real step, each wrap and exclusive End");
                    check((coldInput.pages&coldPages.pages.load())==coldInput.pages &&
                              !cold.clips()->readErrors() && !cold.clips()->underrunSamples(),
                          "stopped readiness supplies every raw page actually read by the subsequent callback");
                }
            }
}

void nativeLongMiddleLapPages(audio::WarpMode mode, bool secondStep, int completeLaps) {
    constexpr std::uint32_t rate=44100, sourceFrames=49152;
    constexpr std::int64_t common=1320;
    constexpr std::int64_t pageFrames=(8192*std::int64_t{rate}+47999)/48000;
    const auto divisor=completeLaps>4 ? 3 : 1;
    const std::int64_t lapTicks=137280/divisor, step=329472/divisor, next=7*lapTicks/2;
    const auto clipEnd=completeLaps*lapTicks+lapTicks/10;
    const auto project=[&](std::int64_t tick) {
        const auto change=secondStep ? std::min(tick,next) : tick;
        const auto numerator=(std::min(tick,step)*(common/120)+std::max(std::int64_t{0},change-step)*(common/55)+
            (tick-change)*(common/110))*60*rate;
        return (numerator+(q*common)/2)/(q*common);
    };
    const auto wrap=[&](std::int64_t lap) { return project(lap*lapTicks); };
    const auto audition=static_cast<std::int32_t>(project(clipEnd));
    Fixture f(rate);
    const std::array markers{WarpMarker{0,0},WarpMarker{pageFrames-400/divisor,lapTicks/2},
        WarpMarker{pageFrames+2000,lapTicks},WarpMarker{sourceFrames,q}};
    std::vector<float> stereo(sourceFrames*2);
    for (std::uint32_t i=0;i<sourceFrames;++i) {
        stereo[i*2]=.3f+static_cast<float>((i*11)%13)/1024;
        stereo[i*2+1]=-.2f-static_cast<float>((i*13)%11)/1024;
    }
    {
        audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
        writer.write(stereo.data(),sourceFrames);writer.close();
    }
    {
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        SQLite::Statement row(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=? WHERE id=7");
        row.bind(1,clipEnd);row.bind(2,lapTicks);row.exec();
        const auto blob=audio::writeWarpMap(markers,sourceFrames);
        if (!blob) throw std::runtime_error("write the middle-lap guard map");
        SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode=?,warp_markers=? WHERE clip_id=7");
        media.bind(1,sourceFrames);media.bind(2,audio::warpModeName(mode));
        media.bind(3,blob.bytes.data(),static_cast<int>(blob.bytes.size()));media.exec();
    }
    OpRequest edit;
    edit.opType="project.insertTempoEvent";
    edit.payload={{"pos",step},{"bpm",55},{"curve",0}};
    if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author the middle-lap tempo step");
    if (secondStep) {
        edit.payload={{"pos",next},{"bpm",110},{"curve",0}};
        if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author the second middle-lap tempo step");
    }
    const auto saved=f.temporary.path()/"saved.adi";
    if (!f.store->saveAs(saved).ok) throw std::runtime_error("save the middle-lap guard");
    f.store.reset();
    StoreError error{};
    f.store=Store::open(saved,error);
    if (!f.store) throw std::runtime_error(toString(error));
    const auto load=[&](Session& session,int block) {
        session.graph().setFadeFrames(0);
        if (!session.load(*f.store,{}, {2,rate,block})) throw std::runtime_error(session.error());
    };
    const auto length=static_cast<std::size_t>(audition+12);
    load(f.session,256);
    f.session.transport().play();
    const auto rolling=f.render(length,Precision::Float32,256);
    check(!f.session.clips()->underrunSamples() && !f.session.clips()->readErrors(),
          "short rolling blocks cover the true raw page support");

    // Independent integer lap boundaries drive the same source algorithm
    // with an in-memory reader. Track the raw support the DSP touches.
    TempoMap tempo;
    tempo.events={{0,120,0},{step,55,0}};
    if (secondStep) tempo.events.push_back({next,110,0});
    const WarpArrangementClock clock(tempo,rate);
    struct LocalClock {
        const WarpArrangementClock& clock;
        double originTick, originFrame;
        audio::WarpStreamClock view() const noexcept {
            return {this,[](const void* context,double frame) noexcept {
                const auto& self=*static_cast<const LocalClock*>(context);
                return self.clock.tickAtFrame(frame+self.originFrame)-self.originTick;
            },[](const void* context,double tick) noexcept {
                const auto& self=*static_cast<const LocalClock*>(context);
                return self.clock.frameAtTick(tick+self.originTick)-self.originFrame;
            },clock.maxTicksPerFrame()};
        }
    };
    struct Input {
        const std::vector<float>& stereo;
        std::uint64_t pages=0;
        audio::WarpStreamInput view() noexcept {
            return {this,[](void* context,std::int64_t frame,std::uint16_t channel) noexcept {
                auto& self=*static_cast<Input*>(context);
                if (frame<0 || static_cast<std::size_t>(frame)>=self.stereo.size()/2) return 0.0f;
                self.pages|=std::uint64_t{1}<<(frame/pageFrames);
                return self.stereo[static_cast<std::size_t>(frame)*2+channel];
            }};
        }
    };
    audio::WarpRenderPlan plan;
    plan.source=f.temporary.path()/"source.wav";
    plan.outputRate=rate;plan.sourceFrames=sourceFrames;plan.mode=mode;
    if (mode==audio::WarpMode::Beats) {
        audio::WavReader reader(plan.source);
        const auto onsets=audio::detectTransients(reader,0,sourceFrames,50);
        if (!onsets) throw std::runtime_error("read the independent middle-lap onset map");
        plan.transients=onsets.frames;
    }
    const audio::StreamingWarp scalar(plan,markers,rate,2);
    Input input{stereo};
    std::vector<double> truth(length*2);
    std::vector<std::uint64_t> support(static_cast<std::size_t>(audition));
    auto lap=std::int64_t{0};
    for (std::int64_t at=0;at<audition;++at) {
        if (at==wrap(lap+1)) ++lap;
        const LocalClock local{clock,static_cast<double>(lap*lapTicks),static_cast<double>(wrap(lap))};
        std::array<float,2> sample{};
        input.pages=0;
        if (!scalar.renderFrame(at-wrap(lap),input.view(),local.view(),sample))
            throw std::runtime_error("render the independent middle-lap waveform");
        const auto i=static_cast<std::size_t>(at);
        support[i]=input.pages;
        truth[i*2]=sample[0];truth[i*2+1]=sample[1];
    }
    const auto expectedPages=std::accumulate(support.begin(),support.end(),std::uint64_t{0},std::bit_or<>{});
    check(rolling==truth && (mode==audio::WarpMode::Beats ? expectedPages==0x3 : expectedPages!=0),
          "rolling stereo matches the independent step clock and its raw pages");

    for (const auto seek : {std::int64_t{0},wrap(1)-3,wrap(4)-3}) {
        ReversePageAudit pages;
        Session cold;
        load(cold,4096);
        cold.transport().locate(seek);
        cold.clips()->setRequestSnapshotProbeForTest(&pages.probe);
        const auto count=static_cast<std::int32_t>(audition+12-seek);
        waitForReverseSources(cold,seek,count);
        const auto claimed=pages.pages.load();
        const auto from=support.begin()+seek;
        const auto required=std::accumulate(from,support.end(),std::uint64_t{0},std::bit_or<>{});
        cold.transport().play();
        std::vector<float> left(static_cast<std::size_t>(count)),right(left.size());
        float* out[]{left.data(),right.data()};
        const auto allocations=callbackAllocations.load(), reads=audio::callbackFileIo.load();
        {audio::CallbackScope scope;cold.process(AudioIo{out,nullptr,2,0,count,0});}
        auto difference=left.size();
        for (std::size_t i=0;i<left.size();++i) {
            const auto at=static_cast<std::size_t>(seek)+i;
            if (left[i]!=truth[at*2] || right[i]!=truth[at*2+1]) { difference=i; break; }
        }
        if ((claimed&required)!=required || difference!=left.size())
            std::printf("%s long %d laps second step %d seek %lld block %d raw %#llx claimed %#llx "
                    "mismatch %lld underruns %u errors %u\n",audio::warpModeName(mode),completeLaps,secondStep,
                    static_cast<long long>(seek),count,
                    static_cast<unsigned long long>(required),static_cast<unsigned long long>(claimed),
                    difference==left.size() ? -1 : static_cast<long long>(seek+static_cast<std::int64_t>(difference)),
                    cold.clips()->underrunSamples(),cold.clips()->readErrors());
        const auto sourceMask=(std::uint64_t{1}<<((sourceFrames-1)/pageFrames+1))-1;
        check((claimed&required)==required && (completeLaps>=8 ? claimed==sourceMask :
              mode==audio::WarpMode::Beats ? claimed==required : claimed<sourceMask),
              "stopped readiness reserves every raw page used by the actual dynamic laps");
        check(difference==left.size() && !cold.clips()->underrunSamples() && !cold.clips()->readErrors() &&
              !cold.graph().renderedLatency() && callbackAllocations.load()==allocations &&
              audio::callbackFileIo.load()==reads,
              "large rolling and cold-seek blocks match signed stereo with zero callback allocation or I/O");
    }
}

void nativeLongMiddleLapPaging() {
    for (const auto mode : {audio::WarpMode::Beats,audio::WarpMode::Texture}) {
        nativeLongMiddleLapPages(mode,false,4);
        nativeLongMiddleLapPages(mode,true,4);
        nativeLongMiddleLapPages(mode,true,11);
    }
}

void savedSparseNativePageUnion(int spreadPages, audio::WarpMode mode = audio::WarpMode::Beats,
                                int sourcePages=12, int completeLaps=4) {
    const bool spread=spreadPages>0;
    constexpr bool secondStep=true;
    constexpr std::uint32_t rate=44100;
    constexpr std::int64_t common=1320;
    constexpr std::int64_t pageFrames=(8192*std::int64_t{rate}+47999)/48000;
    const auto sourceFrames=static_cast<std::uint32_t>(sourcePages*pageFrames);
    const auto divisor=completeLaps>4 ? 3 : 1;
    const std::int64_t lapTicks=137280/divisor, step=329472/divisor, next=7*lapTicks/2;
    const auto clipEnd=completeLaps*lapTicks+lapTicks/10;
    const auto project=[&](std::int64_t tick) {
        const auto change=secondStep ? std::min(tick,next) : tick;
        const auto numerator=(std::min(tick,step)*(common/120)+std::max(std::int64_t{0},change-step)*(common/55)+
            (tick-change)*(common/110))*60*rate;
        return (numerator+(q*common)/2)/(q*common);
    };
    const auto wrap=[&](std::int64_t lap) { return project(lap*lapTicks); };
    const auto braceEnd=spread ? lapTicks : clipEnd;
    const auto audition=static_cast<std::int32_t>(project(braceEnd));
    Fixture f(rate);
    std::vector<WarpMarker> markers{{0,0}};
    if (spread) {
        for (std::int64_t page=1;page<spreadPages;++page)
            markers.push_back({page*pageFrames+17,page*lapTicks/spreadPages});
    } else {
        markers.push_back({pageFrames-400/divisor,lapTicks/2});
        markers.push_back({pageFrames+2000,lapTicks});
    }
    markers.push_back({sourceFrames,q});
    std::vector<float> stereo(sourceFrames*2);
    for (std::uint32_t i=0;i<sourceFrames;++i) {
        stereo[i*2]=.3f+static_cast<float>((i*11)%13)/1024;
        stereo[i*2+1]=-.2f-static_cast<float>((i*13)%11)/1024;
    }
    {
        audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
        writer.write(stereo.data(),sourceFrames);writer.close();
    }
    {
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        SQLite::Statement row(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=? WHERE id=7");
        row.bind(1,clipEnd);row.bind(2,lapTicks);row.exec();
        const auto blob=audio::writeWarpMap(markers,sourceFrames);
        if (!blob) throw std::runtime_error("write the middle-lap guard map");
        SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode=?,warp_markers=? WHERE clip_id=7");
        media.bind(1,sourceFrames);media.bind(2,audio::warpModeName(mode));
        media.bind(3,blob.bytes.data(),static_cast<int>(blob.bytes.size()));media.exec();
    }
    OpRequest edit;
    edit.opType="project.insertTempoEvent";
    edit.payload={{"pos",step},{"bpm",55},{"curve",0}};
    if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author the middle-lap tempo step");
    if (secondStep) {
        edit.payload={{"pos",next},{"bpm",110},{"curve",0}};
        if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author the second middle-lap tempo step");
    }
    edit.opType="transport.setLoop";
    edit.payload={{"on",true},{"start",0},{"end",braceEnd}};
    if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("set the saved project Loop brace");
    if (spreadPages==12 && sourcePages==12) {
        auto& db=f.store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(2,'audio','Earlier reader');"
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(6,2,'audio',11531520,1441440);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled) VALUES(6,1,7527,0)");
    }
    const auto saved=f.temporary.path()/"saved.adi";
    if (!f.store->saveAs(saved).ok) throw std::runtime_error("save the middle-lap guard");
    f.store.reset();
    StoreError error{};
    f.store=Store::open(saved,error);
    if (!f.store) throw std::runtime_error(toString(error));
    const auto load=[&](Session& session,int block) {
        session.graph().setFadeFrames(0);
        if (!session.load(*f.store,{}, {2,rate,block})) throw std::runtime_error(session.error());
    };
    // Independent integer lap boundaries drive the same source algorithm
    // with an in-memory reader. Track the raw support the DSP touches.
    TempoMap tempo;
    tempo.events={{0,120,0},{step,55,0}};
    if (secondStep) tempo.events.push_back({next,110,0});
    const WarpArrangementClock clock(tempo,rate);
    struct LocalClock {
        const WarpArrangementClock& clock;
        double originTick, originFrame;
        audio::WarpStreamClock view() const noexcept {
            return {this,[](const void* context,double frame) noexcept {
                const auto& self=*static_cast<const LocalClock*>(context);
                return self.clock.tickAtFrame(frame+self.originFrame)-self.originTick;
            },[](const void* context,double tick) noexcept {
                const auto& self=*static_cast<const LocalClock*>(context);
                return self.clock.frameAtTick(tick+self.originTick)-self.originFrame;
            },clock.maxTicksPerFrame()};
        }
    };
    struct Input {
        const std::vector<float>& stereo;
        std::uint64_t pages=0;
        audio::WarpStreamInput view() noexcept {
            return {this,[](void* context,std::int64_t frame,std::uint16_t channel) noexcept {
                auto& self=*static_cast<Input*>(context);
                if (frame<0 || static_cast<std::size_t>(frame)>=self.stereo.size()/2) return 0.0f;
                self.pages|=std::uint64_t{1}<<(frame/pageFrames);
                return self.stereo[static_cast<std::size_t>(frame)*2+channel];
            }};
        }
    };
    audio::WarpRenderPlan plan;
    plan.source=f.temporary.path()/"source.wav";
    plan.outputRate=rate;plan.sourceFrames=sourceFrames;plan.mode=mode;
    if (mode==audio::WarpMode::Beats) {
        audio::WavReader reader(plan.source);
        const auto onsets=audio::detectTransients(reader,0,sourceFrames,50);
        if (!onsets) throw std::runtime_error("read the independent middle-lap onset map");
        plan.transients=onsets.frames;
    }
    const audio::StreamingWarp scalar(plan,markers,rate,2);
    Input input{stereo};
    std::vector<double> truth(static_cast<std::size_t>(audition)*2);
    std::vector<std::uint64_t> support(static_cast<std::size_t>(audition));
    auto lap=std::int64_t{0};
    for (std::int64_t at=0;at<audition;++at) {
        if (at==wrap(lap+1)) ++lap;
        const LocalClock local{clock,static_cast<double>(lap*lapTicks),static_cast<double>(wrap(lap))};
        std::array<float,2> sample{};
        input.pages=0;
        if (!scalar.renderFrame(at-wrap(lap),input.view(),local.view(),sample))
            throw std::runtime_error("render the independent middle-lap waveform");
        const auto i=static_cast<std::size_t>(at);
        support[i]=input.pages;
        truth[i*2]=sample[0];truth[i*2+1]=sample[1];
    }
    const auto pagesFor=[&](std::int64_t first,std::int64_t last) {
        return std::accumulate(support.begin()+first,support.begin()+last,std::uint64_t{0},std::bit_or<>{});
    };
    const auto hear=[&](Session& cold,std::int64_t seek,std::int32_t count) {
        const auto allocations=callbackAllocations.load(), reads=audio::callbackFileIo.load();
        std::vector<float> left(static_cast<std::size_t>(count)),right(left.size());
        float* out[]{left.data(),right.data()};
        cold.transport().play();
        {audio::CallbackScope scope;cold.process(AudioIo{out,nullptr,2,0,count,0});}
        auto difference=left.size();
        for (std::size_t i=0;i<left.size();++i) {
            const auto at=static_cast<std::size_t>((seek+static_cast<std::int64_t>(i))%audition);
            if (left[i]!=truth[at*2] || right[i]!=truth[at*2+1]) { difference=i; break; }
        }
        check(!cold.graph().renderedLatency() && callbackAllocations.load()==allocations &&
              audio::callbackFileIo.load()==reads,
              "the native callback uses zero delay, file I/O and allocation");
        return static_cast<std::int64_t>(difference);
    };
    if (completeLaps>8) {
        ReversePageAudit pages;
        Session cold;
        load(cold,4096);
        cold.clips()->setRequestSnapshotProbeForTest(&pages.probe);
        if (!cold.clips()->waitForWarp()) throw std::runtime_error("finish the unproved lap control");
        bool admitted=false;
        for (int attempt=0;attempt<25 && !admitted;++attempt) {
            admitted=reverseSourcesReady(cold,0,audition);
            if (!admitted) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check(!admitted && pages.pages.load()==0 && !cold.clips()->readErrors(),
              "an unproved whole-lap bound cannot publish an output request");
        waitForReverseSources(cold,0,16);
        const auto shortRun=hear(cold,0,16);
        check(shortRun==16 && !(pages.pages.load()&(std::uint64_t{1}<<63)) &&
                  !cold.clips()->underrunSamples(),
              "a proven subset of the same unproved range continues on raw pages");
        return;
    }
    if (!spread) {
        for (const auto seek : {static_cast<std::int64_t>(audition)-64,wrap(4)-3}) {
            ReversePageAudit pages;
            Session cold;
            load(cold,4096);
            cold.transport().locate(seek);
            cold.clips()->setRequestSnapshotProbeForTest(&pages.probe);
            constexpr std::int32_t count=2100;
            const auto first=audition-seek;
            const auto pastWrap=count-first;
            const auto tail=pagesFor(seek,audition), head=pagesFor(0,pastWrap);
            {auto block=cold.beginRender();
             check(block.loopBeginTick()==0 && block.loopEndTick()==braceEnd &&
                       cold.transport().sampleAt(0)==seek && cold.transport().loopEnd()==audition,
                   "the reopen restores the typed loop and stopped seek sample");}
            waitForReverseSources(cold,seek,count);
            const auto claimed=pages.pages.load();
            check(!cold.transport().playing() && cold.transport().position()==seek &&
                      (claimed&(tail|head))==(tail|head) && std::popcount(tail|head)<=8 &&
                      tail!=0 && head!=0 && (claimed>>5)==0,
                  "cold readiness reserves both physical window arms without loading the full aperture");
            const auto mismatch=hear(cold,seek,count);
            std::printf("sparse %s at %lld arms %lld/%lld pages %#llx/%#llx claimed %#llx "
                        "mismatch %lld underruns %u errors %u\n",audio::warpModeName(mode),
                        static_cast<long long>(seek),static_cast<long long>(first),static_cast<long long>(pastWrap),
                        static_cast<unsigned long long>(tail),static_cast<unsigned long long>(head),
                        static_cast<unsigned long long>(claimed),
                        mismatch==count ? -1 : static_cast<long long>(mismatch),cold.clips()->underrunSamples(),
                        cold.clips()->readErrors());
            check(mismatch==count && !cold.clips()->underrunSamples() && !cold.clips()->readErrors(),
                  "a real callback after a stopped seek reproduces both signed window arms");
        }
        ReversePageAudit pages;
        Session candidate;
        load(candidate,4096);
        const auto current=static_cast<std::int64_t>(audition)-64;
        candidate.transport().locate(current);
        {auto block=candidate.beginRender();}
        candidate.clips()->setRequestSnapshotProbeForTest(&pages.probe);
        auto requested=candidate.transport();requested.play();
        auto alternate=requested;alternate.locate(0);
        const auto primed=candidate.clips()->primeAt(requested,alternate,std::chrono::seconds(3));
        std::printf("sparse %s candidate current %lld and alternate 0 ready %d pages %#llx\n",
                    audio::warpModeName(mode),static_cast<long long>(current),primed,
                    static_cast<unsigned long long>(pages.pages.load()));
        check(primed && !candidate.transport().playing() &&
                  (pages.pages.load()&pagesFor(0,audition))==pagesFor(0,audition),
              "both prepared adoption snapshots share one complete resident union");
        auto source=candidate.clips()->sourcesFor(1);
        if (source.size()!=1) throw std::runtime_error("find the saved native source window");
        const std::array alternatives{alternate};
        {
            audio::CallbackScope callback;
            const bool reserved=ClipPlayback::reserveSource(*source.front(),requested,2100,true,alternatives,2100);
            check(reserved,"companion source-window reservation keeps both sparse adoption arms");
            if (reserved) ClipPlayback::releaseSource(*source.front());
        }
        return;
    }

    const auto seek=project(lapTicks/2);
    const auto first=audition-seek;
    const auto tail=pagesFor(seek,audition),head=pagesFor(0,seek);
    check(std::popcount(tail)==spreadPages/2 && std::popcount(head)==spreadPages/2 && !(tail&head),
          "the two physical arms have equal, disjoint raw support");
    ReversePageAudit pages;
    Session cold;
    load(cold,audition);
    cold.transport().locate(seek);
    cold.clips()->setRequestSnapshotProbeForTest(&pages.probe);
    if (!cold.clips()->waitForWarp()) throw std::runtime_error("finish oversized Beats onset preparation");
    if (spreadPages==12 && sourcePages==12) {
        const auto& model=cold.model();
        const auto plain=std::ranges::find(model.clips,6,&rows::Clip::id);
        const auto loop=std::ranges::find(model.clips,7,&rows::Clip::id);
        check(plain!=model.clips.end() && loop!=model.clips.end() && plain<loop &&
                  cold.clips()->problems().empty(),
              "the reopened ordinary placement opens this same WAV before the native loop");
        constexpr auto outputPage=std::numeric_limits<std::int64_t>::max();
        constexpr auto outputBit=std::uint64_t{1}<<63;
        auto requested=cold.transport();requested.loop(0,audition);requested.play();
        auto alternate=requested;alternate.locate(0);
        struct ReleaseOutputWorker {
            ReversePageAudit& pages;
            ~ReleaseOutputWorker() { pages.release(); }
        } release{pages};
        pages.blockedPage=outputPage;
        pages.hold.store(true,std::memory_order_release);
        const bool before=cold.clips()->primeAt(requested,alternate,std::chrono::milliseconds(0));
        waitForReversePageWorker([&] { return pages.waitingPage.load(std::memory_order_acquire)==outputPage; });
        const auto held=!reverseSourcesReady(cold,seek,audition);
        check(!before && held && pages.pages.load()==0 && !cold.transport().playing() &&
                  cold.transport().position()==seek && !cold.clips()->readErrors(),
              "the complete owner and driver plans wait for a genuinely cold worker output");
        pages.release();
        const bool primed=cold.clips()->primeAt(requested,alternate,std::chrono::seconds(5));
        waitForReverseSources(cold,seek,audition);
        const auto selected=pages.pages.load();
        const auto difference=hear(cold,seek,audition);
        std::printf("overflow owned wrap: required %#llx/%#llx worker tag %#llx signed exact %d misses %u errors %u\n",
                    static_cast<unsigned long long>(tail),static_cast<unsigned long long>(head),
                    static_cast<unsigned long long>(selected),difference==audition,
                    cold.clips()->underrunSamples(),cold.clips()->readErrors());
        check(primed && selected==outputBit && std::popcount(head|tail)==12 && difference==audition &&
                  !cold.clips()->underrunSamples() && !cold.clips()->readErrors(),
              "one worker-rendered output page preserves the exact twelve-raw-page wrapped callback");

        const auto nodes=cold.clips()->sourcesFor(1);
        if (nodes.size()!=1) throw std::runtime_error("find the native output source node");
        cold.transport().play(false);
        cold.transport().locate(seek);
        waitForReverseSources(cold,seek,audition);
        cold.transport().play();
        std::array<float,525> splitLeft{}, splitRight{};
        float* splitOutputs[]{splitLeft.data(),splitRight.data()};
        NodeIo split;
        split.out=splitOutputs;split.channels=2;split.sampleRate=rate;
        split.frames=static_cast<std::int32_t>(first);
        const auto splitAllocations=callbackAllocations.load(),splitReads=audio::callbackFileIo.load();
        bool alternateReserved;
        {
            audio::CallbackScope scope;
            const std::array alternates{alternate};
            alternateReserved=ClipPlayback::reserveSource(*nodes.front(),requested,static_cast<std::int32_t>(first),
                                                           true,alternates,static_cast<std::int32_t>(seek));
            nodes.front()->process(split);
            split.blockOffset=split.frames;
            split.frames=audition-split.frames;
            nodes.front()->process(split);
            if (alternateReserved) ClipPlayback::releaseSource(*nodes.front());
        }
        check(alternateReserved,"two fitting six-page source windows share one certified output on union overflow");
        bool splitMatches=true;
        for (std::size_t i=0;i<splitLeft.size();++i) {
            const auto at=static_cast<std::size_t>((seek+static_cast<std::int64_t>(i))%audition);
            splitMatches=splitMatches && splitLeft[i]==truth[at*2] && splitRight[i]==truth[at*2+1];
        }
        check(splitMatches && !cold.clips()->underrunSamples() &&
                  callbackAllocations.load()==splitAllocations && audio::callbackFileIo.load()==splitReads,
              "two real node segments retain the single output lease across the physical wrap");

        // A fitting smaller request still uses raw paging on the same source.
        ReversePageAudit narrowPages;
        Session narrowSession;
        load(narrowSession,audition);
        narrowSession.transport().locate(seek);
        narrowSession.clips()->setRequestSnapshotProbeForTest(&narrowPages.probe);
        waitForReverseSources(narrowSession,seek,static_cast<std::int32_t>(first));
        const auto narrowOutput=hear(narrowSession,seek,static_cast<std::int32_t>(first));
        check(narrowOutput==first && !(narrowPages.pages.load()&outputBit) &&
                  (narrowPages.pages.load()&tail)==tail && !narrowSession.clips()->underrunSamples(),
              "the same eligible aperture retains resident raw pages when its mandatory union fits");

        ReversePageAudit rollingPages;
        Session rolling;
        ReleaseOutputWorker releaseRolling{rollingPages};
        load(rolling,audition);
        rolling.transport().locate(seek);
        rollingPages.blockedPage=outputPage;
        rollingPages.hold.store(true,std::memory_order_release);
        rolling.clips()->setRequestSnapshotProbeForTest(&rollingPages.probe);
        if (!rolling.clips()->waitForWarp()) throw std::runtime_error("finish rolling Beats preparation");
        check(!rolling.clips()->primeAt(requested,std::chrono::milliseconds(0)),
              "a genuinely cold rolling output remains pending before playback");
        waitForReversePageWorker([&] { return rollingPages.waitingPage.load(std::memory_order_acquire)==outputPage; });
        rolling.transport().play();
        const auto allocations=callbackAllocations.load(), reads=audio::callbackFileIo.load();
        std::array<float,525> left{},right{};
        float* out[]{left.data(),right.data()};
        {audio::CallbackScope scope;rolling.process(AudioIo{out,nullptr,2,0,audition,0});}
        check(rolling.clips()->underrunSamples()==static_cast<std::uint32_t>(audition) &&
                  !rolling.clips()->readErrors() && callbackAllocations.load()==allocations &&
                  audio::callbackFileIo.load()==reads && rolling.transport().position()==seek &&
                  rolling.transport().streamedFrames()==audition &&
                  std::ranges::all_of(left,[](float x) { return x==0; }) &&
                  std::ranges::all_of(right,[](float x) { return x==0; }),
              "advancing before output publication counts only the genuinely missing physical samples");
        rollingPages.release();
        waitForReverseSources(rolling,seek,audition);
        const auto recovered=hear(rolling,seek,audition);
        std::printf("overflow rolling wrap: cold misses %u recovered exact %d claims %#llx\n",
                    rolling.clips()->underrunSamples(),recovered==audition,
                    static_cast<unsigned long long>(rollingPages.pages.load()));
        check(recovered==audition && rolling.clips()->underrunSamples()==static_cast<std::uint32_t>(audition) &&
                  !rolling.clips()->readErrors(),
              "output publication resumes exact signed playback without new underruns");

        struct FailedOutputPageAudit final : ReversePageAudit {
            std::atomic<bool> serviced{false};
            FailedOutputPageAudit() {
                probe.afterService=[](void* context) noexcept {
                    auto& audit=static_cast<FailedOutputPageAudit&>(*static_cast<ReversePageAudit*>(context));
                    if ((audit.pages.load(std::memory_order_acquire)&(std::uint64_t{1}<<63))!=0)
                        audit.serviced.store(true,std::memory_order_release);
                };
            }
        } rejectedPages;
        Session rejected;
        ReleaseOutputWorker releaseRejected{rejectedPages};
        load(rejected,audition);
        rejected.transport().locate(seek);
        if (!rejected.clips()->waitForWarp()) throw std::runtime_error("finish the failure control onset preparation");
        rejectedPages.blockedPage=outputPage;
        rejectedPages.hold.store(true,std::memory_order_release);
        rejected.clips()->setRequestSnapshotProbeForTest(&rejectedPages.probe);
        check(!rejected.clips()->primeAt(requested,std::chrono::milliseconds(0)),
              "the optional output worker is pending before the source revision changes");
        waitForReversePageWorker([&] {
            return rejectedPages.waitingPage.load(std::memory_order_acquire)==outputPage;
        });
        const auto path=f.temporary.path()/"source.wav";
        const auto timestamp=std::filesystem::last_write_time(path);
        std::filesystem::last_write_time(path,timestamp+std::chrono::seconds(7));
        rejectedPages.release();
        waitForReversePageWorker([&] { return rejectedPages.serviced.load(std::memory_order_acquire); });
        check(!reverseSourcesReady(rejected,seek,audition) && !rejected.clips()->readErrors() &&
                  !rejected.transport().playing() && rejected.transport().position()==seek,
              "changed media metadata retires the optional output without reporting source corruption");
        rejected.transport().play();
        std::array<float,525> failedLeft{},failedRight{};
        float* failedOutput[]{failedLeft.data(),failedRight.data()};
        const auto failedAllocations=callbackAllocations.load(),failedReads=audio::callbackFileIo.load();
        {
            audio::CallbackScope scope;
            rejected.process(AudioIo{failedOutput,nullptr,2,0,audition,0});
        }
        check(rejected.clips()->underrunSamples()==static_cast<std::uint32_t>(audition) &&
                  !rejected.clips()->readErrors() && rejected.transport().streamedFrames()==audition &&
                  callbackAllocations.load()==failedAllocations && audio::callbackFileIo.load()==failedReads &&
                  std::ranges::all_of(failedLeft,[](float sample) { return sample==0; }) &&
                  std::ranges::all_of(failedRight,[](float sample) { return sample==0; }),
              "an active over-capacity block counts all missing output after optional production fails");
        rejected.transport().play(false);
        rejected.transport().locate(seek);
        waitForReverseSources(rejected,seek,static_cast<std::int32_t>(first));
        const auto afterRejection=hear(rejected,seek,static_cast<std::int32_t>(first));
        check(afterRejection==first && rejected.clips()->underrunSamples()==static_cast<std::uint32_t>(audition) &&
                  !rejected.clips()->readErrors(),
              "the same opened raw reader continues exact narrower playback after optional output failure");
        return;
    }
    if (spreadPages==10) {
        // Hold the tenth raw page at the worker boundary. The exact
        // request must remain parked until the last required page exists.
        struct ReleaseLastPage {
            ReversePageAudit& worker;
            ~ReleaseLastPage() { worker.release(); }
        } release{pages};
        pages.blockedPage=9;
        pages.hold.store(true,std::memory_order_release);
        const bool firstReady=reverseSourcesReady(cold,seek,audition);
        waitForReversePageWorker([&] { return pages.waitingPage.load(std::memory_order_acquire)==9; });
        check(!firstReady && !reverseSourcesReady(cold,seek,audition) &&
                  !cold.transport().playing() && cold.transport().position()==seek,
              "ten-page admission waits on the actual final cold source page");
        pages.release();
        waitForReverseSources(cold,seek,audition);
        const auto raw=pages.pages.load();
        const auto mismatch=hear(cold,seek,audition);
        check(raw==(tail|head) && std::popcount(raw)==10 && mismatch==audition &&
              !cold.clips()->underrunSamples() && !cold.clips()->readErrors(),
              "ten real raw pages retain exactly the two signed stereo arms");
        const auto source=cold.clips()->sourcesFor(1);
        if (source.size()!=1) throw std::runtime_error("find the ten-page native source window");
        auto requested=cold.transport();requested.locate(seek);requested.play();
        auto alternate=requested;alternate.locate(0);
        const std::array alternatives{alternate};
        const std::array forecasts{requested,alternate};
        const bool primed=cold.clips()->primeTrackWindow(1,requested,audition,std::chrono::seconds(3));
        bool reserved;
        {
            audio::CallbackScope callback;
            ClipPlayback::prefetchSource(*source.front(),forecasts);
            reserved=ClipPlayback::reserveSource(*source.front(),requested,static_cast<std::int32_t>(first),
                                                  true,alternatives,static_cast<std::int32_t>(seek));
            if (reserved) ClipPlayback::releaseSource(*source.front());
        }
        const auto payload=10*static_cast<std::uint64_t>(pageFrames)*2*sizeof(float);
        check(primed && reserved && cold.clips()->pageBytesCeiling()==payload,
              "companion source windows and PCM ceiling include both expanded pages");
        return;
    }
    if (spreadPages<=8) {
        waitForReverseSources(cold,seek,audition);
        const auto raw=pages.pages.load();
        const auto mismatch=hear(cold,seek,audition);
        std::printf("exactly eight across wrap: arms %#llx/%#llx claimed %#llx mismatch %lld\n",
                    static_cast<unsigned long long>(tail),static_cast<unsigned long long>(head),
                    static_cast<unsigned long long>(raw),
                    mismatch==audition ? -1 : static_cast<long long>(mismatch));
        check(raw==(tail|head) && mismatch==audition && !cold.clips()->readErrors() &&
                  !cold.clips()->underrunSamples(),"four distinct pages per arm fill exactly eight resident slots");
        return;
    }
    waitForReversePageWorker([&] { return pages.attached.load(std::memory_order_acquire); });
    bool ready=false;
    for (int attempt=0;attempt<25 && !ready;++attempt) {
        ready=reverseSourcesReady(cold,seek,audition);
        if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    auto requested=cold.transport();requested.play();
    auto alternate=requested;alternate.locate(0);
    const auto primed=cold.clips()->primeAt(requested,alternate,std::chrono::milliseconds(400));
    const auto source=cold.clips()->sourcesFor(1);
    if (source.size()!=1) throw std::runtime_error("find the oversized native source window");
    const std::array alternatives{alternate};
    const std::array candidates{requested,alternate};
    bool sourceWide;
    {
        audio::CallbackScope callback;
        ClipPlayback::prefetchSource(*source.front(),candidates);
        sourceWide=ClipPlayback::reserveSource(*source.front(),requested,audition,true,alternatives);
        if (sourceWide) ClipPlayback::releaseSource(*source.front());
    }
    const auto trackWide=cold.clips()->primeTrackWindow(1,requested,audition,std::chrono::milliseconds(100));
    check(!sourceWide && !trackWide,"companion source-window and track prime reject actual excess support");
    const auto claimed=pages.pages.load();
    std::printf("capacity arms %lld/%lld pages %#llx/%#llx ready %d prime %d claimed %#llx position %lld "
                "underruns %u errors %u\n",static_cast<long long>(first),static_cast<long long>(seek),
                static_cast<unsigned long long>(tail),static_cast<unsigned long long>(head),ready,primed,
                static_cast<unsigned long long>(claimed),static_cast<long long>(cold.transport().position()),
                cold.clips()->underrunSamples(),cold.clips()->readErrors());
    check(!ready && !primed && claimed==0 && !cold.transport().playing() &&
              cold.transport().position()==seek && !cold.clips()->readErrors() &&
              !cold.clips()->underrunSamples(),
          "an unreservable complete union refuses play before any partial publication");
    const auto narrow=static_cast<std::int32_t>(first);
    const auto trackNarrow=cold.clips()->primeTrackWindow(1,requested,narrow,std::chrono::seconds(3));
    bool sourceNarrow;
    {
        audio::CallbackScope callback;
        sourceNarrow=ClipPlayback::reserveSource(*source.front(),requested,narrow,true);
        if (sourceNarrow) ClipPlayback::releaseSource(*source.front());
    }
    check(trackNarrow && sourceNarrow,"companion track-window and source reserve recover at fitting width");
    constexpr std::int32_t offset=11,directCount=24;
    cold.transport().locate(seek-offset);
    cold.transport().play();
    std::array<float,offset+directCount> directLeft{},directRight{};
    float* directOut[]{directLeft.data(),directRight.data()};
    NodeIo direct;
    direct.out=directOut;direct.channels=2;direct.frames=directCount;
    direct.blockOffset=offset;direct.sampleRate=rate;
    waitForReversePageWorker([&] {
        audio::CallbackScope callback;
        return ClipPlayback::reserveSource(*source.front(),requested,directCount,true,alternatives);
    });
    bool leasePreserved;
    {
        audio::CallbackScope callback;
        source.front()->process(direct);
        leasePreserved=!ClipPlayback::reserveSource(*source.front(),requested,directCount,false);
        ClipPlayback::releaseSource(*source.front());
    }
    bool directMatches=leasePreserved;
    for (std::int32_t i=0;i<directCount;++i) {
        const auto at=static_cast<std::size_t>(seek+i)*2;
        const auto to=static_cast<std::size_t>(offset+i);
        directMatches=directMatches && directLeft[to]==truth[at] && directRight[to]==truth[at+1];
    }
    check(directMatches && !cold.clips()->underrunSamples() && !cold.clips()->readErrors(),
          "the direct companion source can start at a nonzero offset with its alternate cue lease");
    cold.transport().play(false);
    cold.transport().locate(seek);
    waitForReverseSources(cold,seek,narrow);
    const auto mismatch=hear(cold,seek,static_cast<std::int32_t>(first));
    std::printf("capacity narrower arm at %lld ready %d claimed %#llx mismatch %lld underruns %u errors %u\n",
                static_cast<long long>(seek),mismatch==first,static_cast<unsigned long long>(pages.pages.load()),
                mismatch==first ? -1 : static_cast<long long>(mismatch),cold.clips()->underrunSamples(),
                cold.clips()->readErrors());
    check(mismatch==first && !cold.clips()->underrunSamples() && !cold.clips()->readErrors(),
          "the same stopped source can subsequently admit and render a fitting physical arm");
    // Keep the first page warm and hold its successor while rolling.
    ReversePageAudit rollingPages;
    Session rolling;
    struct ReleaseRollingWorker {
        ReversePageAudit& worker;
        ~ReleaseRollingWorker() { worker.release(); }
    } release{rollingPages};
    load(rolling,audition);
    rolling.transport().locate(seek);
    const auto residentPage=spreadPages/2;
    rollingPages.blockedPage=residentPage+1;
    rollingPages.hold.store(true,std::memory_order_release);
    rolling.clips()->setRequestSnapshotProbeForTest(&rollingPages.probe);
    waitForReverseSources(rolling,seek,16);
    waitForReversePageWorker([&] { return rollingPages.waitingPage.load(std::memory_order_acquire)==residentPage+1; });
    const auto resident=rollingPages.pages.load();
    const auto segmentCount=static_cast<std::int32_t>(first);
    std::vector<float> left(static_cast<std::size_t>(segmentCount)),right(left.size());
    float* out[]{left.data(),right.data()};
    const auto allocations=callbackAllocations.load(),reads=audio::callbackFileIo.load();
    rolling.transport().play();
    {audio::CallbackScope scope;rolling.process(AudioIo{out,nullptr,2,0,segmentCount,0});}
    std::uint32_t missing=0,audible=0;
    bool partialMatches=true;
    for (std::size_t i=0;i<left.size();++i) {
        const auto at=static_cast<std::size_t>(seek)+i;
        if ((support[at]&resident)!=support[at]) {
            ++missing;
            partialMatches=partialMatches && left[i]==0 && right[i]==0;
        } else {
            if (truth[at*2]!=0 && truth[at*2+1]!=0) ++audible;
            partialMatches=partialMatches && left[i]==truth[at*2] && right[i]==truth[at*2+1];
        }
    }
    std::printf("rolling cold sparse mask %#llx audible %u expected misses %u actual misses %u\n",
                static_cast<unsigned long long>(resident),audible,missing,rolling.clips()->underrunSamples());
    check(resident==(std::uint64_t{1}<<residentPage) && missing>0 && audible>0 && partialMatches &&
              rolling.clips()->underrunSamples()==missing && !rolling.clips()->readErrors() &&
              callbackAllocations.load()==allocations && audio::callbackFileIo.load()==reads,
          "a fitting rolling segment preserves resident stereo and counts only the genuinely cold frames");

}

void savedNativeTextureTenPages() {
    constexpr std::uint32_t rate=44100;
    constexpr std::int64_t pageFrames=(8192*std::int64_t{rate}+47999)/48000;
    constexpr auto frames=static_cast<std::uint32_t>(12*pageFrames);
    constexpr std::int32_t block=4080;
    constexpr std::int64_t step=137280, stepFrame=525;
    static_assert(step*60*rate==stepFrame*q*120);
    const auto tickAt=[](std::int64_t frame) {
        return frame<=stepFrame ? (frame*q*120+30*rate)/(60*rate) :
            step+((frame-stepFrame)*q*55+30*rate)/(60*rate);
    };
    constexpr std::array centers{0,11500,19500,30108,39000,47000,56000,69400};
    std::vector<WarpMarker> markers;
    for (std::size_t grain=0;grain<centers.size();++grain)
        markers.push_back({centers[grain],tickAt(static_cast<std::int64_t>(grain)*716)});
    markers.push_back({72000,tickAt(5530)});
    markers.push_back({frames,tickAt(10000)});
    Fixture f(rate);
    std::vector<float> stereo(static_cast<std::size_t>(frames)*2);
    for (std::uint32_t frame=0;frame<frames;++frame) {
        stereo[frame*2]=.34f+static_cast<float>((frame*17)%113)/512;
        stereo[frame*2+1]=-.26f-static_cast<float>((frame*13)%83)/512;
    }
    {
        audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
        writer.write(stereo.data(),frames);writer.close();
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        SQLite::Statement clip(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=? WHERE id=7");
        clip.bind(1,tickAt(11000));clip.bind(2,tickAt(7200));clip.exec();
        const auto blob=audio::writeWarpMap(markers,frames);
        if (!blob) throw std::runtime_error("write the ten-page Texture markers");
        SQLite::Statement src(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='texture',warp_markers=? WHERE clip_id=7");
        src.bind(1,frames);src.bind(2,blob.bytes.data(),static_cast<int>(blob.bytes.size()));src.exec();
    }
    OpRequest edit;
    edit.opType="project.insertTempoEvent";
    edit.payload={{"pos",step},{"bpm",55},{"curve",0}};
    if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author Texture's actual clock change");
    const auto saved=f.temporary.path()/"saved.adi";
    if (!f.store->saveAs(saved).ok) throw std::runtime_error("save the ten-page Texture project");
    f.store.reset();
    StoreError error{};
    f.store=Store::open(saved,error);
    if (!f.store) throw std::runtime_error(toString(error));
    TempoMap warpTempo;
    warpTempo.events={{0,120,0},{step,55,0}};
    const WarpArrangementClock clock(warpTempo,rate);
    const audio::WarpStreamClock view{&clock,
        [](const void* context,double frame) noexcept { return static_cast<const WarpArrangementClock*>(context)->tickAtFrame(frame); },
        [](const void* context,double tick) noexcept { return static_cast<const WarpArrangementClock*>(context)->frameAtTick(tick); },
        clock.maxTicksPerFrame()};
    struct Input {
        const std::vector<float>& pcm;
        std::uint64_t pages=0;
    } logged{stereo};
    const audio::WarpStreamInput input{&logged,[](void* context,std::int64_t raw,std::uint16_t channel) noexcept {
        auto& samples=*static_cast<Input*>(context);
        if (raw<0 || static_cast<std::size_t>(raw)>=samples.pcm.size()/2) return 0.0f;
        samples.pages|=std::uint64_t{1}<<(raw/pageFrames);
        return samples.pcm[static_cast<std::size_t>(raw)*2+channel];
    }};
    audio::WarpRenderPlan plan;
    plan.sourceFrames=frames;plan.outputRate=rate;plan.mode=audio::WarpMode::Texture;
    const audio::StreamingWarp scalar(plan,markers,rate,2);
    std::vector<std::array<float,2>> ref(static_cast<std::size_t>(block));
    for (std::int32_t frame=0;frame<block;++frame)
        if (!scalar.renderFrame(frame,input,view,ref[static_cast<std::size_t>(frame)]))
            throw std::runtime_error("render independently scheduled scalar Texture");
    const auto required=logged.pages;
    const auto support=scalar.sourceRange(0,block-1,view);
    check(required==0x3ff && support.first==0 && support.last<=10*pageFrames,
          "actual Texture grains cross ten raw pages within one bounded conservative range");

    ReversePageAudit pages;
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*f.store,{}, {2,rate,block})) throw std::runtime_error(session.error());
    session.clips()->setRequestSnapshotProbeForTest(&pages.probe);
    waitForReverseSources(session,0,block);
    const auto claimed=pages.pages.load();
    bool waveform;
    {
        session.transport().play();
        std::vector<float> left(static_cast<std::size_t>(block)),right(left.size());
        float* out[]{left.data(),right.data()};
        const auto allocations=callbackAllocations.load(),reads=audio::callbackFileIo.load();
        {audio::CallbackScope scope;session.process(AudioIo{out,nullptr,2,0,block,0});}
        waveform=callbackAllocations.load()==allocations && audio::callbackFileIo.load()==reads;
        for (std::size_t i=0;i<left.size();++i)
            waveform=waveform && left[i]==ref[i][0] && right[i]==ref[i][1];
    }
    check(waveform && claimed==required && !session.clips()->underrunSamples() &&
              !session.clips()->readErrors() && !session.graph().renderedLatency(),
          "ten required Texture pages reproduce every signed frame through the physical tempo step");
}

void savedNativeLoopCacheBudget() {
    constexpr std::uint32_t rate=48000, pageFrames=8192, sourceFrames=12*pageFrames;
    constexpr int clips=16;
    Fixture f(rate);
    std::vector<float> stereo(sourceFrames*2,.25f);
    {
        audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
        writer.write(stereo.data(),sourceFrames);writer.close();
    }
    const auto map=audio::writeWarpMap(std::array{WarpMarker{0,0},WarpMarker{sourceFrames,q}},sourceFrames);
    if (!map) throw std::runtime_error("write the shared native cache budget map");
    {
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        db.exec("DELETE FROM clip_playback_details WHERE clip_id=7; DELETE FROM audio_clips WHERE clip_id=7; DELETE FROM clips WHERE id=7");
        SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,loop_enabled,loop_start_ticks,loop_len_ticks)"
                                  " VALUES(?,1,'audio',0,?,1,0,?)");
        SQLite::Statement audioRow(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers)"
                                      " VALUES(?,1,?,1,'texture',?)");
        for (int index=0;index<clips;++index) {
            clip.bind(1,7+index);clip.bind(2,q);clip.bind(3,q/2);clip.exec();clip.reset();
            audioRow.bind(1,7+index);audioRow.bind(2,sourceFrames);
            audioRow.bind(3,map.bytes.data(),static_cast<int>(map.bytes.size()));audioRow.exec();audioRow.reset();
        }
    }
    OpRequest edit;
    edit.opType="project.insertTempoEvent";
    edit.payload={{"pos",q/4},{"bpm",55},{"curve",0}};
    if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author the shared cache budget tempo step");
    const auto saved=f.temporary.path()/"saved.adi";
    if (!f.store->saveAs(saved).ok) throw std::runtime_error("save the native cache budget project");
    f.store.reset();
    StoreError error{};
    f.store=Store::open(saved,error);
    if (!f.store) throw std::runtime_error(toString(error));
    f.session.graph().setFadeFrames(0);
    if (!f.session.load(*f.store,{}, {2,rate,256})) throw std::runtime_error(f.session.error());
    // Sixteen two-page stereo extensions would spend the whole 2 MiB on
    // PCM alone. With metadata charged, the last clip keeps eight slots.
    constexpr auto payload=(15*10+8)*static_cast<std::uint64_t>(pageFrames)*2*sizeof(float);
    check(f.session.clips()->pageBytesCeiling()==payload &&
              f.session.problems().empty() && !f.session.clips()->readErrors(),
          "the generation charges metadata to the optional budget and keeps the final clip on eight pages");
}

void savedNativeTextureOutputPage(bool unproved) {
    constexpr auto rate=std::uint32_t{44100};
    constexpr auto pageFrames=(8192*std::int64_t{rate}+47999)/48000;
    constexpr auto sourceFrames=static_cast<std::uint32_t>(12*pageFrames);
    constexpr auto block=std::int32_t{4080};
    const auto seek=unproved ? 0 : 1700;
    constexpr auto step=std::int64_t{137280},stepFrame=std::int64_t{525};
    static_assert(step*60*rate==stepFrame*q*120);
    const auto tickAt=[](std::int64_t frame) {
        return frame<=stepFrame ? (frame*q*120+30*rate)/(60*rate) :
            step+((frame-stepFrame)*q*55+30*rate)/(60*rate);
    };
    const auto sampleAt=[](std::int64_t tick) {
        const auto ticks=tick<step ? tick : step;
        constexpr auto common=1320;
        return ((ticks*(common/120)+(tick-ticks)*(common/55))*60*rate+q*common/2)/(q*common);
    };
    const auto lapTicks=tickAt(unproved ? 150 : 3890);
    // The six grain pivots put each grain straddling a different pair of raw
    // pages during the first audible lap, including a pivot past the lap End.
    constexpr std::array offsets{-550,100,680,-675,565,835};
    std::vector<WarpMarker> markers{{0,0}};
    for (std::size_t grain=0;grain<offsets.size();++grain) {
        const auto pivot=static_cast<std::int64_t>(grain);
        markers.push_back({(2*pivot+1)*pageFrames+offsets[grain],tickAt((pivot+1)*716)});
    }
    markers.push_back({sourceFrames,tickAt(10000)});
    Fixture f(rate);
    std::vector<float> stereo(static_cast<std::size_t>(sourceFrames)*2);
    for (std::uint32_t frame=0;frame<sourceFrames;++frame) {
        stereo[frame*2]=.34f+static_cast<float>((frame*17)%113)/512;
        stereo[frame*2+1]=-.26f-static_cast<float>((frame*13)%83)/512;
    }
    {
        audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
        writer.write(stereo.data(),sourceFrames);writer.close();
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        SQLite::Statement clip(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=? WHERE id=7");
        clip.bind(1,tickAt(block));clip.bind(2,lapTicks);clip.exec();
        const auto blob=audio::writeWarpMap(markers,sourceFrames);
        if (!blob) throw std::runtime_error("write the twelve-page Texture markers");
        SQLite::Statement src(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='texture',warp_markers=? WHERE clip_id=7");
        src.bind(1,sourceFrames);src.bind(2,blob.bytes.data(),static_cast<int>(blob.bytes.size()));src.exec();
    }
    OpRequest edit;
    edit.opType="project.insertTempoEvent";
    edit.payload={{"pos",step},{"bpm",55},{"curve",0}};
    if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("author the Texture tempo step");
    edit.opType="transport.setLoop";
    edit.payload={{"on",true},{"start",0},{"end",tickAt(block)}};
    if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("set the Texture output project Loop");
    const auto saved=f.temporary.path()/"saved.adi";
    if (!f.store->saveAs(saved).ok) throw std::runtime_error("save the Texture output project");
    f.store.reset();
    StoreError error{};
    f.store=Store::open(saved,error);
    if (!f.store) throw std::runtime_error(toString(error));

    TempoMap tempo;
    tempo.events={{0,120,0},{step,55,0}};
    const WarpArrangementClock clock(tempo,rate);
    struct LocalClock {
        const WarpArrangementClock& clock;
        double originTick,originFrame;
        audio::WarpStreamClock view() const noexcept {
            return {this,[](const void* context,double frame) noexcept {
                const auto& self=*static_cast<const LocalClock*>(context);
                return self.clock.tickAtFrame(frame+self.originFrame)-self.originTick;
            },[](const void* context,double tick) noexcept {
                const auto& self=*static_cast<const LocalClock*>(context);
                return self.clock.frameAtTick(tick+self.originTick)-self.originFrame;
            },clock.maxTicksPerFrame()};
        }
    };
    struct Input {
        const std::vector<float>& pcm;
        std::uint64_t pages=0;
    } input{stereo};
    const audio::WarpStreamInput reader{&input,[](void* context,std::int64_t frame,std::uint16_t channel) noexcept {
        auto& src=*static_cast<Input*>(context);
        if (frame<0 || static_cast<std::size_t>(frame)>=src.pcm.size()/2) return 0.0f;
        src.pages|=std::uint64_t{1}<<(frame/pageFrames);
        return src.pcm[static_cast<std::size_t>(frame)*2+channel];
    }};
    audio::WarpRenderPlan plan;
    plan.mode=audio::WarpMode::Texture;plan.sourceFrames=sourceFrames;plan.outputRate=rate;
    const audio::StreamingWarp scalar(plan,markers,rate,2);
    std::vector<std::array<float,2>> reference(block);
    auto lap=std::int64_t{0};
    std::uint64_t head=0,tail=0;
    for (std::int64_t frame=0;frame<block;++frame) {
        if (frame==sampleAt((lap+1)*lapTicks)) ++lap;
        const auto tick=lap*lapTicks;
        const auto start=sampleAt(tick);
        const LocalClock local{clock,static_cast<double>(tick),static_cast<double>(start)};
        input.pages=0;
        if (!scalar.renderFrame(frame-start,reader,local.view(),reference[static_cast<std::size_t>(frame)]))
            throw std::runtime_error("render independent native Texture grains");
        (frame<seek ? head : tail)|=input.pages;
    }
    std::printf("Texture output: unsupported %d first lap frames %lld last lap %lld arms %#llx/%#llx count %d\n",
                unproved,static_cast<long long>(sampleAt(lapTicks)),static_cast<long long>(lap),
                static_cast<unsigned long long>(tail),
                static_cast<unsigned long long>(head),std::popcount(head|tail));

    ReversePageAudit pages;
    Session session;
    struct ReleaseOutput {
        ReversePageAudit& pages;
        ~ReleaseOutput() { pages.release(); }
    } release{pages};
    session.graph().setFadeFrames(0);
    if (!session.load(*f.store,{}, {2,rate,block})) throw std::runtime_error(session.error());
    session.transport().locate(seek);
    constexpr auto outputPage=std::numeric_limits<std::int64_t>::max();
    constexpr auto outputBit=std::uint64_t{1}<<63;
    if (!unproved) {
        pages.blockedPage=outputPage;
        pages.hold.store(true,std::memory_order_release);
    }
    session.clips()->setRequestSnapshotProbeForTest(&pages.probe);
    auto requested=session.transport();
    requested.loop(0,block);requested.play();
    if (unproved) {
        const auto primed=session.clips()->primeAt(requested,std::chrono::milliseconds(0));
        const auto ready=reverseSourcesReady(session,seek,block);
        std::printf("Texture unproved: owner %d driver %d claimed %#llx\n",primed,ready,
                    static_cast<unsigned long long>(pages.pages.load()));
        check(lap>8 && !primed && !ready && pages.pages.load()==0 && !session.transport().playing() &&
                  session.transport().position()==seek && !session.clips()->readErrors(),
              "uncertified Texture laps refuse both owner and driver readiness without claiming pages");
        return;
    }

    check(sampleAt(lapTicks)==3890 && lap==1 && std::popcount(head|tail)==12 && reference[stepFrame][0]>.1f &&
              reference[stepFrame][1]<-.1f,
          "independently scheduled Texture grains actually reach twelve raw pages across the tempo step and native lap");
    const auto early=session.clips()->primeAt(requested,std::chrono::milliseconds(0));
    waitForReversePageWorker([&] { return pages.waitingPage.load(std::memory_order_acquire)==outputPage; });
    const auto cold=!reverseSourcesReady(session,seek,block);
    check(!early && cold && pages.pages.load()==0 && !session.transport().playing() &&
              session.transport().position()==seek && !session.clips()->readErrors(),
          "a cold Texture output keeps the owner and driver parked at the requested position");
    pages.release();
    const auto primed=session.clips()->primeAt(requested,std::chrono::seconds(5));
    waitForReverseSources(session,seek,block);
    const auto claimed=pages.pages.load();
    const auto nodes=session.clips()->sourcesFor(1);
    if (nodes.size()!=1) throw std::runtime_error("find the prepared native Texture node");
    session.transport().play();
    std::array<float,block> left{},right{};
    float* out[]{left.data(),right.data()};
    NodeIo io;
    io.out=out;io.channels=2;io.sampleRate=rate;io.frames=block-seek;
    const auto allocations=callbackAllocations.load(),reads=audio::callbackFileIo.load();
    {
        audio::CallbackScope callback;
        nodes.front()->process(io);
        io.blockOffset=io.frames;
        io.frames=block-io.frames;
        nodes.front()->process(io);
    }
    std::int32_t different=0;
    for (std::int32_t i=0;i<block;++i) {
        const auto at=static_cast<std::size_t>((seek+i)%block), sample=static_cast<std::size_t>(i);
        different+=!sameReverseStereo({left[sample],right[sample]},reference[at]);
    }
    std::printf("Texture worker: split %d/%d claimed %#llx mismatches %d misses %u errors %u\n",
                block-seek,seek,static_cast<unsigned long long>(claimed),different,
                session.clips()->underrunSamples(),session.clips()->readErrors());
    check(primed && claimed==outputBit && !different && !session.clips()->underrunSamples() &&
              !session.clips()->readErrors() && !session.graph().renderedLatency() &&
              callbackAllocations.load()==allocations && audio::callbackFileIo.load()==reads,
          "one Texture worker page reproduces signed PCM through tempo, native lap and split physical wrap");
}

void reverseNativeEndAtHeldHalfFrame() {
    constexpr std::uint32_t rate = 44100;
    constexpr std::int64_t bpm = 55, tie = 6292;
    constexpr std::uint32_t sourceInCue = 70, excess = 147;
    static_assert(tie*60*rate*2==105*q*bpm);
    for (const bool cropped : {false,true}) {
        for (const int delta : {-1,0,1}) {
            const auto tick = tie+delta;
            const auto boundary = (tick*60*rate+q*bpm/2)/(q*bpm);
            const auto frames = sourceInCue+(cropped ? excess : 0);
            const auto hear = [&](bool reverse) {
                Fixture f(rate);
                std::vector<float> pcm(static_cast<std::size_t>(frames)*2);
                for (std::uint32_t frame=0;frame<frames;++frame) {
                    const auto source = reverse ? frame : frames-1-frame;
                    const bool start = source>=(frames-sourceInCue/2);
                    pcm[frame*2]=start ? .40f : -.37f;
                    pcm[frame*2+1]=start ? -.26f : .31f;
                }
                {
                    audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                    writer.write(pcm.data(),frames);
                    writer.close();
                }
                {
                    auto& db=f.store->db();
                    db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,55)");
                    std::vector<WarpMarker> markers{{0,0}};
                    if (cropped) markers.push_back(reverse ? WarpMarker{excess,q/8} : WarpMarker{sourceInCue,tick});
                    markers.push_back({frames,tick+(cropped ? q/8 : 0)});
                    const auto map=audio::writeWarpMap(markers,frames);
                    if (!map) throw std::runtime_error("write a reflected Re-Pitch map");
                    SQLite::Statement audio(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='re-pitch',warp_markers=?,reverse=?");
                    audio.bind(1,frames);
                    audio.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                    audio.bind(3,reverse ? 1 : 0);
                    audio.exec();
                    if (cropped) {
                        SQLite::Statement trim(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                        trim.bind(1,tick);
                        trim.exec();
                    }
                }
                StoreError error{};
                f.store.reset();
                f.store=Store::open(f.temporary.path()/"song.adi",error);
                if (!f.store) throw std::runtime_error(toString(error));
                f.session.graph().setFadeFrames(0);
                if (!f.session.load(*f.store,{}, {2,rate,64})) throw std::runtime_error(f.session.error());
                f.session.transport().play();
                auto output = f.render(static_cast<std::size_t>(boundary+8),Precision::Float32);
                check(f.session.problems().empty() && f.session.clips()->underrunSamples()==0,
                      "reopened reflected and physical Re-Pitch readers have no source faults");
                return output;
            };
            const auto physical = hear(false);
            const auto reverse = hear(true);
            const auto last = static_cast<std::size_t>(boundary-1)*2;
            std::printf("Reflected native Re-Pitch delta %d, crop %d: final %.7f/%.7f, physical %.7f/%.7f\n",
                        delta,cropped,reverse[last],reverse[last+1],physical[last],physical[last+1]);
            check(physical.front()>.1 && physical[1]<-.1 && physical[last]<-.1 && physical[last+1]>.1 &&
                      std::all_of(physical.begin()+static_cast<std::ptrdiff_t>(last+2),physical.end(),
                                  [](double pcm) { return pcm==0; }),
                  "the physically reversed reference includes the final signed stereo frame and exact silence");
            check(reverse==physical,"reflected native Re-Pitch matches the physically reversed source through its exclusive End");
        }
    }
}
void nativeWrapAfterIntegralTempoStep(bool reflected, std::int64_t placement, bool croppedStart) {
    constexpr std::uint32_t rate = 44100, lapFrames = 72;
    const std::uint32_t sourceLoopStart = croppedStart ? 24u : 0u;
    const auto frames = sourceLoopStart + 2*lapFrames;
    const std::int64_t loopStart = croppedStart ? 6292 : 0;
    const std::int64_t sourceStart = croppedStart ? 3380 : 0;
    constexpr std::int64_t step = 137280, stepFrame = 525, tie = 6292, denominator = q*55;
    static_assert(step*60*rate==stepFrame*q*120);
    static_assert(tie*60*rate*2==105*denominator);
    const auto atTick = [&](std::int64_t tick) { return (tick*60*rate+denominator/2)/denominator; };
    const auto placedFrame = atTick(placement+sourceStart);
    for (const auto width : {Precision::Float32,Precision::Float64}) {
        for (const int delta : {-1,0,1}) {
            const auto loop = tie + delta;
            const auto wrap = [&](std::int64_t lap) {
                return atTick(placement+loopStart+lap*loop)-placedFrame;
            };
            const auto hear = [&](bool stepped) {
                Fixture f(rate);
                const bool reverse = stepped && reflected;
                {
                    std::vector<float> stereo(frames*2);
                    for (std::uint32_t frame = 0; frame < frames; ++frame) {
                        const auto source = reverse ? frames-1-frame : frame;
                        const bool head = croppedStart ? source>=18 && source<34 : source==0;
                        stereo[frame*2] = head ? .55f : !croppedStart && source==1 ? .25f :
                            -.31f - static_cast<float>((source*11)%61)/1024;
                        stereo[frame*2+1] = head ? -.37f : !croppedStart && source==1 ? -.21f :
                            .24f + static_cast<float>((source*13)%53)/1024;
                    }
                    audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                    writer.write(stereo.data(),frames);
                    writer.close();
                }
                const auto origin = (stepped ? step : 0) + placement + sourceStart;
                const auto first = (stepped ? stepFrame : 0) + placedFrame;
                {
                    auto& db = f.store->db();
                    db.exec(stepped ?
                        "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(137280,55)" :
                        "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,55)");
                    SQLite::Statement row(db,"UPDATE clips SET pos_ticks=?,length_ticks=?,content_offset_ticks=?,"
                                              "loop_enabled=1,loop_start_ticks=?,loop_len_ticks=? WHERE id=7");
                    row.bind(1,origin);row.bind(2,loopStart+5*loop-sourceStart);
                    row.bind(3,sourceStart);row.bind(4,loopStart);row.bind(5,loop);row.exec();
                    const auto tail = loopStart+2*loop;
                    std::vector<WarpMarker> markers{{0,0}};
                    if (croppedStart) markers.push_back({sourceLoopStart,loopStart});
                    markers.push_back({sourceLoopStart+lapFrames,loopStart+loop});
                    markers.push_back({frames,tail});
                    if (reverse) {
                        std::reverse(markers.begin(),markers.end());
                        for (auto& marker : markers)
                            marker = {frames-marker.sourceFrame,tail-marker.tick};
                    }
                    const auto map = audio::writeWarpMap(markers,frames);
                    if (!map) throw std::runtime_error("write the stepped native loop map");
                    SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='re-pitch',"
                                                "warp_markers=?,reverse=? WHERE clip_id=7");
                    media.bind(1,frames);media.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                    media.bind(3,reverse ? 1 : 0);media.exec();
                }
                StoreError error{};
                f.store.reset();
                f.store = Store::open(f.temporary.path()/"song.adi",error);
                if (!f.store) throw std::runtime_error(toString(error));
                const auto load = [&](Session& session) {
                    session.graph().setFadeFrames(0);
                    SessionSpec spec{2,rate,1024};
                    spec.precision=width;
                    if (!session.load(*f.store,{},spec)) throw std::runtime_error(session.error());
                };
                load(f.session);
                f.session.transport().play();
                constexpr auto seekFrames = 8;
                const auto pcm = f.render(static_cast<std::size_t>(first+wrap(5)+seekFrames),width);
                check(f.session.clips()->underrunSamples()==0 && f.session.problems().empty(),
                      "saved native loop rolling has no source faults");
                if (stepped) {
                    bool seeksMatch = true;
                    for (const int lap : {1,3,5}) {
                        for (const int offset : {-1,0,1}) {
                            Session cold;
                            load(cold);
                            const auto at = first+wrap(lap)+offset;
                            cold.transport().locate(at);
                            cold.transport().play();
                            if (!cold.clips()->prime(std::chrono::seconds(5)))
                                throw std::runtime_error("prime the cold stepped native loop");
                            std::array<float,seekFrames> left{},right{};
                            std::array<double,seekFrames> left64{},right64{};
                            float* out[]{left.data(),right.data()};
                            double* out64[]{left64.data(),right64.data()};
                            AudioIo io;
                            io.frames = seekFrames;io.numOut = 2;
                            if (width == Precision::Float32) io.out=out; else io.out64=out64;
                            {audio::CallbackScope scope;cold.process(io);}
                            for (std::size_t i=0; i<seekFrames && at+static_cast<std::int64_t>(i)<first+wrap(5)+seekFrames; ++i) {
                                const auto index=static_cast<std::size_t>(at)*2+i*2;
                                const auto a = width==Precision::Float32 ? left[i] : left64[i];
                                const auto b = width==Precision::Float32 ? right[i] : right64[i];
                                seeksMatch = seeksMatch && a==pcm[index] && b==pcm[index+1];
                            }
                            seeksMatch = seeksMatch && cold.problems().empty() && !cold.clips()->underrunSamples();
                        }
                    }
                    check(seeksMatch,"cold loop boundary seeks match rolling stereo through the saved End");
                }
                return std::vector<double>(pcm.begin()+static_cast<std::ptrdiff_t>(first*2),pcm.end());
            };
            const auto reference = hear(false);
            const auto actual = hear(true);
            for (const int lap : {1,2,3,4}) {
                const auto index=static_cast<std::size_t>(wrap(lap))*2;
                std::printf("Stepped Re-Pitch loop reverse %d, placement %lld, delta %d lap %d at %lld: %.9f/%.9f from %.9f/%.9f\n",
                    reflected,static_cast<long long>(placement),delta,lap,static_cast<long long>(stepFrame+placedFrame+wrap(lap)),
                    actual[index],actual[index+1],reference[index],reference[index+1]);
                check(reference[index-2]<-.25 && reference[index-1]>.2 &&
                    reference[index]>.45 && reference[index+1]<-.30,
                    "reference independently rounds to a signed source reset after the previous lap");
            }
            const auto end = static_cast<std::size_t>(wrap(5))*2;
            check(reference[end-2]<-.25 && reference[end-1]>.2 &&
                  std::all_of(reference.begin()+static_cast<std::ptrdiff_t>(end),reference.end(),
                              [](double sample) { return sample==0; }),
                  "the independent clock renders five complete laps and then silence at the exclusive End");
            check(actual==reference,"the local held clock after a genuine step retains exact rolling stereo and End");
        }
    }
}

void steppedNativeWarpLoops() {
    for (const bool reverse : {false,true})
        for (const bool cropped : {false,true}) {
            nativeWrapAfterIntegralTempoStep(reverse,0,cropped);
            nativeWrapAfterIntegralTempoStep(reverse,6292,cropped);
        }
}

void nativeWarpLoopCrossesStep(bool reverse) {
    constexpr std::uint32_t rate=44100, frames=1536;
    constexpr std::int64_t step=137280, stepFrame=525, tie=6292, denominator=q*55;
    static_assert(step*60*rate==stepFrame*q*120 && tie*60*rate*2==105*denominator);
    for (const auto width : {Precision::Float32,Precision::Float64}) {
        for (const int delta : {-1,0,1}) {
            const auto loop=step+tie+delta;
            const auto frameAt = [&](std::int64_t lap) {
                return stepFrame+((lap*loop-step)*60*rate+denominator/2)/denominator;
            };
            Fixture f(rate);
            {
                std::vector<float> stereo(frames*2);
                for (std::uint32_t i=0;i<frames;++i) {
                    const auto source = reverse ? frames-1-i : i;
                    stereo[i*2]=source<16 ? .62f : -.34f;
                    stereo[i*2+1]=source<16 ? -.47f : .25f;
                }
                audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                writer.write(stereo.data(),frames);writer.close();
            }
            {
                auto& db=f.store->db();
                db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(137280,55)");
                SQLite::Statement row(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=? WHERE id=7");
                row.bind(1,3*loop);row.bind(2,loop);row.exec();
                const auto map=audio::writeWarpMap(std::array{WarpMarker{0,0},WarpMarker{768,loop},WarpMarker{frames,2*loop}},frames);
                if (!map) throw std::runtime_error("write the loop that crosses the tempo change");
                SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='re-pitch',warp_markers=?,reverse=? WHERE clip_id=7");
                media.bind(1,frames);media.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                media.bind(3,reverse ? 1 : 0);media.exec();
            }
            f.store.reset();
            StoreError error{};
            f.store=Store::open(f.temporary.path()/"song.adi",error);
            if (!f.store) throw std::runtime_error(toString(error));
            SessionSpec spec{2,rate,1024};spec.precision=width;
            const auto load = [&](Session& session) {
                session.graph().setFadeFrames(0);
                if (!session.load(*f.store,{},spec)) throw std::runtime_error(session.error());
            };
            load(f.session);
            f.session.transport().play();
            const auto pcm=f.render(static_cast<std::size_t>(frameAt(3)+8),width);
            check(f.session.problems().empty() && !f.session.clips()->underrunSamples(),
                  "reopened native loop over a real step has no source faults");
            for (const int lap : {1,2}) {
                const auto i=static_cast<std::size_t>(frameAt(lap))*2;
                std::printf("Native crossing loop reverse %d delta %d lap %d at %lld: before %.9f/%.9f, head %.9f/%.9f\n",
                    reverse,delta,lap,static_cast<long long>(frameAt(lap)),pcm[i-2],pcm[i-1],pcm[i],pcm[i+1]);
                check(pcm[i-2]<-.15 && pcm[i-1]>.15 && pcm[i]>.25 && pcm[i+1]<-.2,
                      "signed last and first samples straddle the independently calculated wrap");
            }
            bool coldMatches = true;
            for (const int lap : {1,2,3}) {
                for (const int deltaFrame : {-1,0,1}) {
                    Session cold;
                    load(cold);
                    const auto first=frameAt(lap)+deltaFrame;
                    cold.transport().locate(first);
                    cold.transport().play();
                    if (!cold.clips()->prime(std::chrono::seconds(5))) throw std::runtime_error("prime a stepped Warp lap");
                    std::array<float,6> left{},right{};
                    std::array<double,6> left64{},right64{};
                    float* out[]{left.data(),right.data()};
                    double* out64[]{left64.data(),right64.data()};
                    AudioIo io;
                    io.frames=6;io.numOut=2;
                    if (width==Precision::Float32) io.out=out; else io.out64=out64;
                    {audio::CallbackScope scope;cold.process(io);}
                    for (std::size_t i=0;i<left.size();++i) {
                        const auto index=static_cast<std::size_t>(first)*2+i*2;
                        const auto l=width==Precision::Float32 ? left[i] : left64[i];
                        const auto r=width==Precision::Float32 ? right[i] : right64[i];
                        coldMatches = coldMatches && l==pcm[index] && r==pcm[index+1];
                    }
                    coldMatches = coldMatches && cold.problems().empty() && !cold.clips()->underrunSamples();
                }
            }
            check(coldMatches,"cold seeks match the exact rolling lap and End on the stepped clock");
            const auto end=static_cast<std::size_t>(frameAt(3))*2;
            check(pcm[end-2]<-.15 && pcm[end-1]>.15 &&
                  std::all_of(pcm.begin()+static_cast<std::ptrdiff_t>(end),pcm.end(),[](double x){return x==0;}),
                  "loop End owns the last signed frame and subsequent silence");
        }
    }
}

void nativeWrapAtHeldHalfFrame() {
    constexpr std::uint32_t rate=44100;
    constexpr std::array<std::int64_t,2> ties{196768,416416};
    static_assert(ties[0]*60*rate*2==1505*q*120 && ties[1]*60*rate*2==3185*q*120);
    for (const auto tie : ties) {
        const auto sourceFrames=(tie*60*rate+q*60)/(q*120);
        const auto frames=static_cast<std::uint32_t>(2*sourceFrames);
        for (const int delta : {-1,0,1}) {
            const auto loop=tie+delta;
            const auto wrap=[&](std::int64_t lap){return (lap*loop*60*rate+q*60)/(q*120);};
            Fixture f(rate);
            std::vector<float> pcm(static_cast<std::size_t>(frames)*2);
            for (std::size_t frame=0;frame<frames;++frame) {
                pcm[frame*2]=frame<300 ? .4f : -.32f;
                pcm[frame*2+1]=frame<300 ? -.2f : .27f;
            }
            pcm[0]=.55f;pcm[1]=-.37f;pcm[2]=-.15f;pcm[3]=.17f;
            {
                audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                writer.write(pcm.data(),frames);
                writer.close();
            }
            {
                auto& db=f.store->db();
                db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
                SQLite::Statement row(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=?");
                row.bind(1,loop*3);
                row.bind(2,loop);
                row.exec();
                const auto map=audio::writeWarpMap(std::array{WarpMarker{0,0},WarpMarker{sourceFrames,loop},WarpMarker{frames,loop*2}},frames);
                if (!map) throw std::runtime_error("write fixed native Warp loop");
                SQLite::Statement sound(db,"UPDATE audio_clips SET src_len_frames=?,warp_mode='re-pitch',warp_markers=?");
                sound.bind(1,frames);
                sound.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                sound.exec();
            }
            StoreError error{};
            f.store.reset();
            f.store=Store::open(f.temporary.path()/"song.adi",error);
            if (!f.store) throw std::runtime_error(toString(error));
            const auto load=[&](Session& session) {
                session.graph().setFadeFrames(0);
                if (!session.load(*f.store,{}, {2,rate,1024})) throw std::runtime_error(session.error());
            };
            load(f.session);
            f.session.transport().play();
            const auto heard=f.render(static_cast<std::size_t>(wrap(2)+8),Precision::Float32);
            check(heard[0]>.3 && heard[1]<-.2 && heard[2]<.15 && heard[3]>-.1,
                  "the source's first two stereo frames distinguish the start of each lap");
            for (const auto lap : {1,2}) {
                const auto at=wrap(lap);
                const auto i=static_cast<std::size_t>(at)*2;
                const auto begin=heard.begin()+static_cast<std::ptrdiff_t>(i);
                std::printf("Held native Warp wrap (tie %lld, delta %d, lap %d) %lld: before %.6f/%.6f, head %.6f/%.6f, next %.6f/%.6f\n",
                            static_cast<long long>(tie),delta,lap,static_cast<long long>(at),heard[i-2],heard[i-1],heard[i],heard[i+1],heard[i+2],heard[i+3]);
                check(heard[i-2]<-.2 && heard[i-1]>.18 && std::equal(heard.begin(),heard.begin()+8,begin),
                      "the nearest sample owns the first source frame after the complete signed previous lap");
            }
            bool coldMatches=true;
            for (const int offset : {-1,0,1}) {
                const auto at=wrap(1)+offset;
                Session cold;
                load(cold);
                cold.transport().locate(at);
                cold.transport().play();
                if (!cold.clips()->prime(std::chrono::seconds(5))) throw std::runtime_error("prime the cold native Warp loop");
                std::array<float,8> left{},right{};
                float* outputs[]{left.data(),right.data()};
                AudioIo io;
                io.frames=8;io.numOut=2;io.out=outputs;
                {audio::CallbackScope scope;cold.process(io);}
                for (std::size_t sample=0;sample<left.size();++sample) {
                    const auto warm=(static_cast<std::size_t>(at)+sample)*2;
                    coldMatches=coldMatches && left[sample]==heard[warm] && right[sample]==heard[warm+1];
                }
                coldMatches=coldMatches && cold.problems().empty() && cold.clips()->underrunSamples()==0;
            }
            check(coldMatches && f.session.problems().empty() && f.session.clips()->underrunSamples()==0,
                  "cold native Warp seeks around the exact wrap match rolling stereo without source faults");
        }
    }
}
void steadyR3OriginAtHeldHalfFrame() {
    constexpr std::uint32_t rate=44100;
    constexpr std::int64_t tie=196768;
    static_assert(tie*60*rate*2==1505*q*120);
    const auto render = [&](std::int64_t tick,bool rolling) {
        const auto start=(tick*60*rate+q*60)/(q*120);
        Fixture f(rate);
        {
            auto& db=f.store->db();
            db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
            SQLite::Statement clip(db,"UPDATE clips SET pos_ticks=? WHERE id=7");
            clip.bind(1,tick);clip.exec();
        }
        StoreError error{};
        f.store.reset();
        f.store=Store::open(f.temporary.path()/"song.adi",error);
        if (!f.store) throw std::runtime_error(toString(error));
        f.session.graph().setFadeFrames(0);
        if (!f.session.load(*f.store,{}, {2,rate,1024})) throw std::runtime_error(f.session.error());
        f.session.transport().locate(rolling ? 0 : start);
        f.session.transport().play();
        constexpr std::size_t suffix=320;
        const auto prefix=rolling ? static_cast<std::size_t>(start) : 0;
        const auto pcm=f.render(prefix+suffix,Precision::Float32);
        check(f.session.graph().renderedLatency()==2048 && !f.session.clips()->underrunSamples() &&
                  f.session.problems().empty(),"the reopened steady Complex clip uses the compensated R3 page reader");
        check(std::all_of(pcm.begin(),pcm.begin()+static_cast<std::ptrdiff_t>(prefix*2),
                          [](double value){return value==0;}),"the rendered clip has no output before the exact authored Start");
        return std::vector<double>(pcm.begin()+static_cast<std::ptrdiff_t>(prefix*2),pcm.end());
    };
    const auto reference=render(0,true);
    check(std::any_of(reference.begin(),reference.end(),[](double value){return value>.08;}) &&
              std::any_of(reference.begin(),reference.end(),[](double value){return value<-.08;}),
          "the independent zero-origin R3 reference has signed stereo PCM");
    for (const int delta : {-1,0,1}) {
        const auto rolling=render(tie+delta,true);
        const auto cold=render(tie+delta,false);
        check(rolling==cold,"a cold R3 seek to the authored clip Start matches rolling PCM bit for bit");
        const auto mismatch=std::mismatch(rolling.begin(),rolling.end(),reference.begin());
        std::printf("Held R3 origin delta %d, mismatched offset %td\n",delta,mismatch.first-rolling.begin());
        check(rolling==reference,"the authored half-sample R3 placement starts at the reference source frame zero");
    }
}
void r3OriginAfterIntegralTempoStep() {
    constexpr std::uint32_t rate = 44100, sourceFrames = 22050;
    constexpr std::int64_t step = 137280, stepFrame = 525, tie = 6292;
    constexpr std::int64_t postStepDenominator = q * 55;
    static_assert(step * 60 * rate == stepFrame * q * 120);
    static_assert(tie * 60 * rate * 2 == 105 * postStepDenominator);
    const auto render = [&](std::int64_t offset, bool cold) {
        Fixture f(rate);
        const auto authoredTick = step + offset;
        const auto start = stepFrame + (offset * 60 * rate + postStepDenominator/2) / postStepDenominator;
        {
            std::vector<float> stereo(static_cast<std::size_t>(sourceFrames)*2);
            for (std::size_t frame = 0; frame < sourceFrames; ++frame) {
                stereo[frame*2] = static_cast<float>(0.36 * std::cos(0.061 * static_cast<double>(frame)));
                stereo[frame*2+1] = static_cast<float>(-0.27 * std::cos(0.039 * static_cast<double>(frame)+0.19));
            }
            audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
            writer.write(stereo.data(),sourceFrames);
            writer.close();
        }
        {
            auto& db = f.store->db();
            db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(137280,55)");
            SQLite::Statement clip(db,"UPDATE clips SET pos_ticks=?,length_ticks=? WHERE id=7");
            clip.bind(1,authoredTick); clip.bind(2,q/2); clip.exec();
            const auto map = audio::writeWarpMap(std::array{WarpMarker{0,0},WarpMarker{sourceFrames,q/2}},sourceFrames);
            if (!map) throw std::runtime_error("write the saved stepped R3 markers");
            SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_markers=? WHERE clip_id=7");
            media.bind(1,sourceFrames);
            media.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
            media.exec();
        }
        StoreError error{};
        f.store.reset();
        f.store = Store::open(f.temporary.path()/"song.adi",error);
        if (!f.store) throw std::runtime_error(toString(error));
        f.session.graph().setFadeFrames(0);
        if (!f.session.load(*f.store,{}, {2,rate,1024})) throw std::runtime_error(f.session.error());
        f.session.transport().locate(cold ? start : 0);
        f.session.transport().play();
        const auto prefix = cold ? std::size_t{} : static_cast<std::size_t>(start);
        const auto allocations = callbackAllocations.load();
        const auto reads = audio::callbackFileIo.load();
        const auto pcm = f.render(prefix+320,Precision::Float32);
        check(f.session.graph().renderedLatency()==2048 && !f.session.clips()->underrunSamples() &&
                  f.session.problems().empty() && callbackAllocations.load()==allocations &&
                  audio::callbackFileIo.load()==reads,
              "the saved stepped clip uses its compensated R3 worker without callback allocation or source faults");
        check(std::all_of(pcm.begin(),pcm.begin()+static_cast<std::ptrdiff_t>(prefix*2),
                          [](double sample){return sample==0;}),
              "the Arrangement stays silent before its exact stepped Start");
        return std::vector<double>(pcm.begin()+static_cast<std::ptrdiff_t>(prefix*2),pcm.end());
    };
    const auto reference = render(0,false);
    check(reference[0]>.03 && reference[1]<-.03,
          "the independent integral-step Start has a signed stereo source head");
    for (const int delta : {-1,0,1}) {
        const auto rolling = render(tie+delta,false);
        const auto cold = render(tie+delta,true);
        const auto difference = std::mismatch(rolling.begin(),rolling.end(),reference.begin());
        std::printf("Stepped R3 Start delta %d: head %.7f/%.7f, reference %.7f/%.7f, first differing sample %td\n",
                    delta,rolling[0],rolling[1],reference[0],reference[1],difference.first-rolling.begin());
        check(rolling==cold,"a fresh compensated seek to the stepped Start matches rolling stereo exactly");
        check(rolling==reference,"the rounded stepped Start owns the reference source frame zero");
    }
}

void r3EndAtHeldHalfFrame(bool stepped = false, std::int64_t origin = 0) {
    constexpr std::uint32_t rate = 44100;
    constexpr std::int64_t steadyTie = 3674528, steppedTie = 6292;
    constexpr std::int64_t step = 137280, stepFrame = 525;
    static_assert(steadyTie * 60 * rate * 2 == 28105 * q * 120);
    static_assert(step * 60 * rate == stepFrame * q * 120);
    static_assert(steppedTie * 60 * rate * 2 == 105 * q * 55);
    const std::int64_t sourceFrames = stepped ? 768 : 12288;
    enum class End { Natural, Crop, Extended };
    for (const int delta : {-1, 0, 1}) {
        const auto tick = (stepped ? step + steppedTie : steadyTie) + delta;
        const auto initial = (origin*60*rate + q*60) / (q*120);
        const auto exclusive = stepped ? initial + stepFrame + ((steppedTie+delta)*60*rate + q*55/2) / (q*55)
                                       : (tick*60*rate + q*60) / (q*120);
        const auto render = [&](End end, bool cold = false) {
            Fixture f(rate);
            const auto storedFrames = static_cast<std::uint32_t>(end == End::Natural ? sourceFrames : 2 * sourceFrames);
            std::vector<float> stereo(static_cast<std::size_t>(storedFrames) * 2,0.0f);
            for (std::size_t frame = 0; frame < static_cast<std::size_t>(sourceFrames); ++frame) {
                const auto sample = static_cast<float>(0.42 * std::sin(
                    2 * std::numbers::pi * 233 * static_cast<double>(frame) / rate + 1.1));
                stereo[frame * 2] = sample;
                stereo[frame * 2 + 1] = -0.625f * sample;
            }
            {
                audio::WavWriter writer(f.temporary.path()/"source.wav",rate,2,audio::WavFormat::Float32);
                writer.write(stereo.data(),storedFrames);
                writer.close();
            }
            {
                auto& db = f.store->db();
                db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
                if (stepped) {
                    SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,55)");
                    tempo.bind(1,origin+step); tempo.exec();
                }
                if (origin != 0) {
                    SQLite::Statement position(db,"UPDATE clips SET pos_ticks=? WHERE id=7");
                    position.bind(1,origin); position.exec();
                }
                std::vector<WarpMarker> markers{{0,0},{sourceFrames,tick}};
                // Continue through physical zeros at exactly the same stretch ratio.
                if (end != End::Natural) markers.push_back({2 * sourceFrames,2 * tick});
                const auto map = audio::writeWarpMap(markers,storedFrames);
                if (!map) throw std::runtime_error("write collinear R3 test markers");
                SQLite::Statement media(db,"UPDATE audio_clips SET src_len_frames=?,warp_markers=? WHERE clip_id=7");
                media.bind(1,storedFrames);
                media.bind(2,map.bytes.data(),static_cast<int>(map.bytes.size()));
                media.exec();
                if (end == End::Crop) {
                    SQLite::Statement crop(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
                    crop.bind(1,tick);
                    crop.exec();
                }
            }
            StoreError error{};
            f.store.reset();
            f.store = Store::open(f.temporary.path()/"song.adi",error);
            if (!f.store) throw std::runtime_error(toString(error));
            f.session.graph().setFadeFrames(0);
            if (!f.session.load(*f.store,{}, {2,rate,1024})) throw std::runtime_error(f.session.error());
            if (cold) f.session.transport().locate(exclusive-1);
            f.session.transport().play();
            const auto allocations = callbackAllocations.load();
            const auto reads = audio::callbackFileIo.load();
            auto pcm = f.render(static_cast<std::size_t>(cold ? 33 : exclusive + 32),Precision::Float32);
            check(f.session.graph().renderedLatency()==2048 && !f.session.clips()->underrunSamples() &&
                      f.session.problems().empty() && callbackAllocations.load()==allocations &&
                      audio::callbackFileIo.load()==reads,
                  "the saved clip uses its compensated R3 pages without callback work or source faults");
            return pcm;
        };
        auto reference = render(End::Extended);
        const auto ending = static_cast<std::size_t>(exclusive) * 2;
        check(reference[ending-2]*reference[ending-1]<0 && std::abs(reference[ending-2])>.005 &&
                  std::abs(reference[ending-1])>.005,
              "the extended collinear reference has a signed stereo sample just before the expected End");
        std::fill(reference.begin()+static_cast<std::ptrdiff_t>(ending),reference.end(),0.0);
        for (const auto end : {End::Natural, End::Crop}) {
            const auto heard = render(end);
            std::printf("R3 End stepped %d, origin %lld, delta %d, crop %d, exclusive %lld: final %.7f/%.7f, reference %.7f/%.7f\n",
                        stepped,static_cast<long long>(origin),delta,end==End::Crop,static_cast<long long>(exclusive),
                        heard[ending-2],heard[ending-1],reference[ending-2],reference[ending-1]);
            check(heard==reference,"R3 includes the final signed stereo frame and then exactly falls silent");
            if (stepped) {
                const auto seek = render(end,true);
                check(std::equal(seek.begin(),seek.end(),reference.begin()+static_cast<std::ptrdiff_t>(ending)-2),
                      "a cold seek to End−1 preserves the exact signed last frame of the stepped R3 clip");
            }
        }
    }
}

void rampProjection() {
    const TempoMap tempo{{{0,90,1}, {q,210,0}}};
    const std::vector<WarpMarker> markers{{0,0},{12000,q}};
    const auto projected = projectWarpAnchors(markers,tempo,0,48000);
    check(projected.size() > 3 && projected.front() == audio::WarpAnchor{0,0} &&
              projected.back() == audio::WarpAnchor{12000,20335} &&
              std::find(projected.begin(), projected.end(), audio::WarpAnchor{6000,12260}) != projected.end(),
          "warp projection retains its endpoints and anchors the ramp midpoint to the integrated sample");
    // Arrangement uses its existing prepared index for both the streamed
    // source windows and the anchors used by the prepared renderer.
    for (const double rate : {44100., 48000., 96000.}) {
        const TempoMap mixed{{{0,90,0},{q/4,90,2,0.8},{q,210,1},{2*q,75,0}}};
        const WarpArrangementClock clock(mixed,rate);
        for (const auto origin : {-q/8, q/2, 3*q/2}) {
            const auto expected = projectWarpAnchors(markers,mixed,origin,rate);
            check(projectWarpAnchors(markers,mixed,clock,origin,rate) == expected,
                  "the shared indexed Warp projection preserves the prepared anchor list");
            check(warpSourceSamples(clock,origin,q/3,rate) == warpSourceSamples(mixed,origin,q/3,rate) &&
                      warpSourceSamples(clock,origin,q,rate) == static_cast<std::int64_t>(expected.back().outputFrame),
                  "the shared indexed Warp source window keeps the exact source-relative sample rounding");
        }
    }
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Fixture f;
        f.store->db().exec("UPDATE audio_clips SET warp_mode='re-pitch'; DELETE FROM tempo_map;"
                           "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,90,1),(5765760,210,0)");
        f.load(width);
        const auto output = f.render(21000,width);
        double power = 0;
        for (std::size_t sample=19000; sample<20000; ++sample) power += output[sample*2]*output[sample*2];
        check(f.session.problems().empty() && f.session.clips()->underrunSamples()==0 && power>1 &&
              std::all_of(output.begin()+40670,output.end(),[](double value){return value==0;}),
              "real warped audio plays to the integrated end of the ramp and stops on that sample");
    }
}
void unwarpedPitch() {
    for(const double semitones:{12.0,-0.5}) {
        Fixture fixture;
        auto& db=fixture.store->db();
        db.exec("UPDATE audio_clips SET warp_enabled=0");
        if(semitones<0)
            db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=340000000 WHERE id=7");
        OpRequest request;
        request.opType="audioClip.setTranspose";
        request.payload={{"id",7},{"semitones",semitones}};
        const auto before=digestProject(*fixture.store).text;
        const auto edit=OpJournal(*fixture.store).commit(request);
        check(edit.ok,"an audio clip can store a pitch edit independently of Warp");
        if(edit.ok) {
            const auto after=digestProject(*fixture.store).text;
            History history(*fixture.store);
            check(history.undo().ok && digestProject(*fixture.store).text==before &&
                  history.redo().ok && digestProject(*fixture.store).text==after,
                  "pitch edit undo and redo preserve other clip rows exactly");
        } else {
            SQLite::Statement row(db,"UPDATE audio_clips SET transpose_semis=? WHERE clip_id=7");
            row.bind(1,semitones);row.exec();
        }
        fixture.load(Precision::Float32);
        const auto output=fixture.render(16000,Precision::Float32);
        const auto speed=std::exp2(semitones/12);
        double error=0;
        for(std::size_t frame=1024;frame<5120;++frame) {
            const auto expected=0.25*std::sin(2*std::numbers::pi*440*static_cast<double>(frame)*speed/48000);
            const auto difference=output[frame*2]-expected;
            error+=difference*difference;
        }
        check(fixture.session.problems().empty() && error/4096<0.00005,
              "an unwarped sample plays audibly at the requested octave or fractional pitch");
        const auto tail=static_cast<std::size_t>(std::ceil(12000/speed))+2;
        check(std::all_of(output.begin()+static_cast<std::ptrdiff_t>(tail*2),output.end(),[](double value){return value==0;}) &&
                  fixture.session.clips()->underrunSamples()==0,
              "unwarped pitch plays to the resampled source end without callback underruns");
    }
}
void compressedPitchAndRecordingWarp() {
    // The PCM check needs a fresh decode and a small real cache, independently
    // of the application cache's disk reserve and other test processes.
    test::TempDirectory decoded{"warp_playback","compressed_pitch"};
    audio::DecodeCache cache(decoded.path(),{1u<<20,0});
    audio::ProgressiveDecoder decoder(cache);
    Fixture fixture;
    auto& db=fixture.store->db();
    const auto assets=std::filesystem::path(__FILE__).parent_path()/"fixtures"/"decode";
    std::filesystem::copy_file(assets/"tone16.flac",fixture.temporary.path()/"source.flac");
    db.exec("UPDATE media_files SET rel_path='source.flac',format='flac' WHERE id=1;"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=300000000 WHERE id=7;"
            "UPDATE audio_clips SET warp_enabled=0,src_len_frames=9600,transpose_semis=12 WHERE clip_id=7");
    fixture.load(Precision::Float32,&decoder);
    const auto compressed=fixture.render(8000,Precision::Float32);
    audio::WavReader reference(assets/"src16.wav");
    std::vector<float> source(19200);
    check(reference.read(source.data(),9600)==9600,"load the lossless FLAC fixture's original PCM");
    double error=0.;
    for(std::size_t i=1000;i<4000;++i) {
        const auto difference=compressed[i*2]-source[i*4];
        error+=difference*difference;
    }
    for (const auto& problem : fixture.session.problems()) std::printf("progressive FLAC: %s\n",problem.c_str());
    check(fixture.session.problems().empty() && fixture.session.clips()->underrunSamples()==0,
          "the progressive FLAC decodes without source problems or underruns");
    check(error/3000<0.00005,"progressive FLAC uses the octave-transposed PCM");
    check(std::all_of(compressed.begin()+9600,compressed.end(),[](double value){return value==0;}),
          "progressive FLAC is silent at its exact resampled End on an absolute clip clock");

    Fixture take;
    auto& takeDb=take.store->db();
    takeDb.exec("UPDATE audio_clips SET warp_mode='beats'");
    const auto identity=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{12000,q/2}},12000);
    SQLite::Statement row(takeDb,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");
    row.bind(1,identity.bytes.data(),static_cast<int>(identity.bytes.size()));row.exec();
    take.load(Precision::Float32);
    const auto original=take.render(14000,Precision::Float32);
    takeDb.exec("UPDATE audio_clips SET transpose_semis=12 WHERE clip_id=7");
    check(take.session.refresh(*take.store),"refresh a take whose direct Warp path now needs pitching");
    take.session.transport().locate(0);
    const auto pitched=take.render(14000,Precision::Float32);
    const auto crossings=[](const auto& signal) {
        int count=0;
        for(std::size_t i=1024;i<5120;++i)if(signal[(i-1)*2]<=0. && signal[i*2]>0.)++count;
        return count;
    };
    check(take.session.problems().empty() && crossings(pitched)>crossings(original)*3/2 &&
          std::all_of(pitched.begin()+24000,pitched.end(),[](double value){return value==0;}),
          "pitch takes Beats Warp out of its identity path while preserving the take's duration");
}
void modelAndRefusals() {
    Fixture f;const auto model=rows::readModel(*f.store);
    check(model.audioClips.size()==1 && model.audioClips[0].warpMarkers &&
          audio::readWarpMap(*model.audioClips[0].warpMarkers,12000),"coherent native rows carry the stored marker bytes into playback");
    f.store->db().exec("UPDATE audio_clips SET warp_markers=X''");auto empty=rows::readModel(*f.store);
    check(empty.audioClips[0].warpMarkers && empty.audioClips[0].warpMarkers->empty(),"empty warp BLOB stays distinct from SQL NULL");
    f.load(Precision::Float32);
    const auto silent=f.render(1024,Precision::Float32);
    check(!f.session.problems().empty() && std::all_of(silent.begin(),silent.end(),[](double value){return value==0;}),"malformed stored warp data reports a named problem");
}
void workerFailure() {
    Fixture f;
    f.store->db().exec("UPDATE audio_clips SET warp_mode='complexPro',formant_shift=48");
    f.load(Precision::Float32);
    check(!f.session.clips()->waitForWarp(),"offline Warp wait refuses a failed render");
    constexpr std::string_view diagnostic = "clips#7: invalid warp source, rate, pitch or anchor count";
    const auto problems = f.session.clips()->decodeProblems();
    check(problems.size() == 1 && problems.front().find(diagnostic) != std::string::npos,
          "the Warp worker keeps the failed clip's diagnostic");
    f.session.tick(0);
    check(f.session.clipPlaybackUnavailable(7) && !f.session.clips()->mediaUnavailable(7) &&
              std::ranges::any_of(f.session.problems(), [diagnostic](const auto& problem) {
                  return problem.find(diagnostic) != std::string::npos;
              }), "SC-151: the owner reports a terminal Warp failure on the clip and in the problem list");
}
void replacementSourceInvalidatesWarp() {
    Fixture f;
    f.store->db().exec("UPDATE audio_clips SET warp_mode='re-pitch'");
    f.load(Precision::Float32);
    const auto original=hearWarpHead(f.session);
    check(std::any_of(original.begin(),original.end(),[](float sample){return std::abs(sample)>0.01f;}),
          "the first Warp recipe reads audible source bytes");
    const auto source=f.temporary.path()/"source.wav";
    const auto bytes=std::filesystem::file_size(source);
    const auto modified=std::filesystem::last_write_time(source);
    {
        const std::vector<float> silence(12000*2);
        audio::WavWriter writer(source,48000,2,audio::WavFormat::Float32);
        writer.write(silence.data(),12000);writer.close();
    }
    std::filesystem::last_write_time(source,modified+std::chrono::seconds(10));
    check(std::filesystem::file_size(source)==bytes,"source replacement keeps the same WAV dimensions and size");
    check(f.session.refresh(*f.store),"refresh the same Warp recipe on a changed source");
    const auto replaced=hearWarpHead(f.session);
    check(f.session.problems().empty() && f.session.clips()->readErrors()==0 &&
              std::all_of(replaced.begin(),replaced.end(),[](float sample){return sample==0.0f;}),
          "changed bytes at the same media path invalidate the old Warp result");
}
void sameMtimeSourceInvalidatesRetainedWarp() {
    namespace fs = std::filesystem;
    test::TempDirectory temporary{"warp_playback","source_revision"};
    const auto source = temporary.path()/"source.wav";
    constexpr std::uint32_t frames = 256;
    const auto writeSource = [&](float left, float right) {
        std::array<float,frames*2> pcm;
        for (std::size_t frame=0; frame<frames; ++frame) {
            pcm[2*frame] = left;
            pcm[2*frame+1] = right;
        }
        audio::WavWriter writer(source,48000,2,audio::WavFormat::Float32);
        writer.write(pcm.data(),frames);
        writer.close();
    };
    const auto readPrepared = [&](const audio::WarpResult& result) {
        if (!result) throw std::runtime_error(result.detail);
        audio::WavReader reader(result.prepared->file);
        std::array<float,frames*2> pcm;
        if (reader.frames()!=frames || reader.channels()!=2 || reader.read(pcm.data(),frames)!=frames)
            throw std::runtime_error("read exact prepared Warp revision PCM");
        return pcm;
    };
    const auto hear = [&](const std::shared_ptr<const audio::WarpTask>& task) {
        if (!task) throw std::runtime_error("queue prepared Warp revision control");
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(15);
        auto result = task->result();
        while (!result && std::chrono::steady_clock::now()<deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            result = task->result();
        }
        if (!result) throw std::runtime_error("timed out waiting for prepared Warp revision");
        return readPrepared(*result);
    };
    writeSource(.375f,-.25f);
    std::error_code error;
    const auto revision = media::readFileRevision(source,error);
    const auto modified = fs::last_write_time(source);
    audio::WarpRenderPlan plan;
    plan.source = source;
    plan.workFolder = temporary.path()/"work";
    plan.sourceFrames = frames;
    plan.outputRate = 48000;
    plan.mode = audio::WarpMode::RePitch;
    plan.anchors = {{0,0},{frames,frames}};
    const auto original = readPrepared(audio::prepareWarp(plan));
    const auto old = audio::requestWarp(plan);
    check(hear(old)==original && audio::requestWarp(plan)==old,
          "an unchanged source shares the retained prepared task and exact signed PCM");

    writeSource(-.5f,.125f);
    fs::last_write_time(source,modified);
    const auto rewritten = media::readFileRevision(source,error);
    check(revision && rewritten && revision->identity==rewritten->identity &&
          revision->size==rewritten->size && revision->modified==rewritten->modified &&
          revision->changed!=rewritten->changed,
          "a real in-place rewrite restores size, identity and mtime while changing the native revision");
    const auto replacement = readPrepared(audio::prepareWarp(plan));
    check(original[frames]>.3f && original[frames+1]<-.2f &&
          replacement[frames]<-.4f && replacement[frames+1]>.1f,
          "the independent prepared references contain opposing signed stereo PCM");
    const auto next = audio::requestWarp(plan);
    const auto heard = hear(next);
    check(next!=old && heard==replacement,
          "the same Warp recipe hears replacement audio while the old task is still retained");
    check(hear(old)==original && audio::requestWarp(plan)==next,
          "existing prepared audio remains pinned and the new revision shares only its own task");

    const auto link = temporary.path()/"alias.wav";
    fs::create_symlink(source,link,error);
    if (!error) {
        plan.source = link;
        const auto viaLink = audio::requestWarp(plan);
        check(hear(viaLink)==replacement && audio::requestWarp(plan)==viaLink,
              "a symlink keeps reading and sharing the current target revision");
    }
}
void trimmedMusicalOffset() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;f.load(width);const auto complete=f.render(24000,width);
        // A prior unwarped physical pin must not override the new source
        // musical offset. Both clocks intentionally disagree in this row.
        f.store->db().exec("UPDATE clips SET content_offset_ticks=1441440,length_ticks=4324320");
        check(f.session.refresh(*f.store),"refresh a trimmed warped source with an old physical offset pin");
        f.session.transport().locate(0);const auto trimmed=f.render(20000,width);
        check(f.session.problems().empty() && std::equal(trimmed.begin(),trimmed.begin()+36000,complete.begin()+12000) &&
              std::all_of(trimmed.begin()+36000,trimmed.end(),[](double value){return value==0;}),
              "heard trimmed Warp audio uses the musical source offset and ignores its old nanosecond pin");
    }
}
bool applyEdit(Fixture& fixture,const clip_edit::PreparedEdit& edit,const char* label) {
    if(!edit.ok){std::printf("%s: %s\n",label,edit.error.c_str());check(false,label);return false;}
    const auto committed=clip_edit::commitPrepared(*fixture.store,edit);
    if(!committed.ok)std::printf("%s: %s\n",label,committed.error.c_str());
    check(committed.ok,label);return committed.ok;
}
void trimAtWarpMarker() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;const auto markers=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{6000,q/2},{12000,q}},12000);
        SQLite::Statement marker(f.store->db(),"UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");
        marker.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size()));marker.exec();
        const auto before=digestProject(*f.store).text;f.load(width);const auto original=f.render(26000,width);
        const std::array<std::int64_t,1> tracks{1};edit_plan::Options options;options.policy.automationFollowsClips=false;
        const auto trim=edit_plan::prepareTrim(*f.store,
            edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,2*q}),{7,{0,q/2}},options);
        if(!applyEdit(f,trim,"left trim exactly at a stored warp marker"))return;
        check(f.session.refresh(*f.store),"refresh a marker-aligned anchored Warp trim");
        f.session.transport().locate(0);const auto actual=f.render(26000,width);
        bool exact=actual.size()==52000 && original.size()==52000;
        if(exact)for(std::size_t i=0;i<actual.size();++i)exact=exact && actual[i]==(i<24000?0:original[i]);
        check(f.session.problems().empty() && exact &&
                  f.store->db().execAndGet("SELECT content_offset_ticks FROM clips WHERE id=7").getInt64()==q/2,
              "Warp trim retains original anchored marker timing and native-width samples");
        check(History(*f.store).undo().ok && digestProject(*f.store).text==before,
              "Warp trim undo restores exact original rows and optional-domain absence");
    }
}
void extendWarpWithStalePhysicalPin() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;f.load(width);const auto original=f.render(26000,width);
        // Stored old ns pins are legal but ignored by Warp playback. This is
        // the same source after an earlier musical trim/move.
        f.store->db().exec("UPDATE clips SET pos_ticks=2882880,length_ticks=2882880,content_offset_ticks=2882880");
        const auto before=digestProject(*f.store).text;const std::array<std::int64_t,1> tracks{1};
        edit_plan::Options options;options.policy.automationFollowsClips=false;
        const auto trim=edit_plan::prepareTrim(*f.store,
            edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,2*q}),{7,{0,0}},options);
        if(!applyEdit(f,trim,"extend Warp to source zero despite a stale physical pin"))return;
        check(f.store->db().execAndGet("SELECT count(*) FROM clips WHERE pos_ticks=0 AND length_ticks=5765760 AND content_offset_ticks=0").getInt()==1 &&
                  f.store->db().execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==0,
              "Warp extension restores full musical bounds without rewriting ignored physical metadata");
        check(f.session.refresh(*f.store),"refresh an extended Warp clip with a stale physical pin");
        f.session.transport().locate(0);const auto actual=f.render(26000,width);
        check(f.session.problems().empty() && actual==original,"extended Warp renders the complete original native-width PCM");
        check(History(*f.store).undo().ok && digestProject(*f.store).text==before,
              "stale-pin Warp extension undoes exact source clocks and geometry");
    }
}
void warpedEditsKeepHeardFades() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;auto& db=f.store->db();
        db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,length_ticks=11531520,fade_in_ticks=8648640,fade_out_ticks=8648640,fade_in_curve=2,fade_out_curve=4");
        db.exec("UPDATE clip_playback_details SET in_tension=0.35,out_tension=-0.4");
        db.exec("ALTER TABLE clip_warp_fade_domains ADD COLUMN future_blob BLOB NOT NULL DEFAULT X'00FF01'");
        f.load(width);const auto original=f.render(50000,width);const auto before=digestProject(*f.store).text;
        if(!applyEdit(f,clip_edit::prepareSplit(*f.store,7,17,{0,q/2},48000),"split a warped loop inside overlapping fades"))return;
        check(db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains WHERE in_begin_ticks=0 AND in_end_ticks=8648640 AND out_begin_ticks=2882880 AND out_end_ticks=11531520 AND hex(future_blob)='00FF01'").getInt()==2,
              "both split pieces retain the original source musical fade domains and future bytes");
        check(f.session.refresh(*f.store),"refresh after Warp split");f.session.transport().locate(0);
        check(f.session.problems().empty() && f.render(50000,width)==original,"Warp split preserves every heard sample through overlapping fades and source-loop wrapping");
        if(!applyEdit(f,clip_edit::prepareSplit(*f.store,17,18,{0,3*q/4},48000),"split an already retained Warp fade again"))return;
        check(f.session.refresh(*f.store),"refresh after repeated Warp split");f.session.transport().locate(0);
        check(f.session.problems().empty() && f.render(50000,width)==original,"repeated split retains the first fade's shape and unrolled clock exactly");
        const auto after=digestProject(*f.store).text;History history(*f.store);
        check(history.undo().ok && history.undo().ok && digestProject(*f.store).text==before,"undo both Warp splits restores exact rows and absent domain metadata");
        check(history.redo().ok && history.redo().ok && digestProject(*f.store).text==after,"redo restores literal Warp maps, retained fades and source offsets");
        const auto copy=clip_edit::copyClip(*f.store,18,48000);
        check(copy.ok,"copy a trimmed warped loop with retained fades");
        if(!applyEdit(f,clip_edit::preparePaste(*f.store,copy,27,1,{0,4*q},48000),"paste warped material at a new musical position"))return;
        check(db.execAndGet("SELECT hex(warp_markers) FROM audio_clips WHERE clip_id=27").getString()==db.execAndGet("SELECT hex(warp_markers) FROM audio_clips WHERE clip_id=18").getString() &&
              db.execAndGet("SELECT out_end_ticks FROM clip_warp_fade_domains WHERE clip_id=27").getInt64()==2*q,
              "paste preserves the map byte-for-byte and remaps the full typed fade child to the new clip");
        const auto beforeHandle=digestProject(*f.store).text;
        OpRequest handle;handle.opType="clip.setFades";handle.payload={{"id",18},{"out",{{"ticks",q/8},{"tension",0.2}}}};
        check(OpJournal(*f.store).commit(handle).ok && db.execAndGet("SELECT out_begin_ticks IS NULL AND in_begin_ticks=0 FROM clip_warp_fade_domains WHERE clip_id=18").getInt()!=0,
              "a Warp fade handle replaces only its chosen side's retained domain");
        check(history.undo().ok && digestProject(*f.store).text==beforeHandle,"handle undo restores all retained domains and future bytes exactly");
    }
}
void warpFadeProjectionAndSharing() {
    Fixture f;auto& db=f.store->db();
    db.exec("INSERT INTO clip_warp_fade_domains VALUES(7,0,100,200,300)");
    auto old=SnapshotBuilder::fromStore(*f.store);
    constexpr std::array<const char*,4> columns={"in_begin_ticks","in_end_ticks","out_begin_ticks","out_end_ticks"};
    for(std::size_t field=0;field<4;++field) {
        db.exec(std::string("UPDATE clip_warp_fade_domains SET ")+columns[field]+"="+columns[field]+"+1");
        auto next=SnapshotBuilder::fromStore(*f.store,*old);const auto model=rows::readModel(*f.store);
        check(next->tracks[0]->clips[0]!=old->tracks[0]->clips[0] && next->tracks[0]->clips[0]->fadeClockTicks[field]==model.clips[0].fadeClockTicks[field] &&
              next->tracks[0]->clips[0]->fadeClockTicks[field]!=old->tracks[0]->clips[0]->fadeClockTicks[field],"each musical Warp fade coordinate participates in coherent projection and structural sharing");
        old=std::move(next);
    }
    check(SnapshotBuilder::fromStore(*f.store,*old)->tracks[0]==old->tracks[0],"unchanged Warp fade metadata shares its complete track");
    const auto text=textproj::projectStore(*f.store).text;
    check(text.find("fadeInBeginTicks 1")!=std::string::npos && text.find("fadeOutEndTicks 301")!=std::string::npos,"text projection retains source musical domains including explicit zero/absence distinctions");
    bool incomplete=false,backwards=false;
    try{db.exec("UPDATE clip_warp_fade_domains SET in_end_ticks=NULL");}catch(const std::exception&){incomplete=true;}
    try{db.exec("UPDATE clip_warp_fade_domains SET out_end_ticks=out_begin_ticks");}catch(const std::exception&){backwards=true;}
    check(incomplete && backwards,"schema refuses partial or nonincreasing musical fade pairs");
}
void warpFadesAcrossTempoAndLinearSplit() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(2882880,60)");
        db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=750000000,fade_in_ticks=4324320,fade_out_ticks=4324320");
        f.load(width);const auto original=f.render(38000,width);const auto before=digestProject(*f.store).text;
        if(!applyEdit(f,clip_edit::prepareSplit(*f.store,7,17,{1,500000000},48000),"split linear placement inside a warped fade after a tempo junction"))return;
        check(f.session.refresh(*f.store),"refresh a split linear Warp placement");f.session.transport().locate(0);
        check(f.session.problems().empty() && f.render(38000,width)==original,"linear Warp split preserves heard fades across the project's tempo junction");
        check(History(*f.store).undo().ok && digestProject(*f.store).text==before,"undo linear Warp split restores exact source clocks and placement domain");
        const auto range=clip_edit::copyRange(*f.store,{{1},{0,q/4},{0,3*q/4}},48000);
        check(range.ok && range.images.size()==1,"copy a partial Warp range through both fades");
        const auto deletion=clip_edit::prepareDeleteRange(*f.store,{{1},{0,q/4},{0,3*q/4}},48000);
        if(!applyEdit(f,deletion,"delete a partial Warp range with retained edges"))return;
        check(db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains").getInt()==2 && History(*f.store).undo().ok && digestProject(*f.store).text==before,
              "range deletion captures both edge domains and undoes without losing the original fade");
    }
}
}
int main(int argc,char** argv) {
    try {
        test::TempDirectory home{"warp_playback","cache"};
#if defined(_WIN32)
        if(_wputenv_s(L"ADI_HOME",home.path().c_str())!=0)throw std::runtime_error("set Warp playback app data");
#else
        if(setenv("ADI_HOME",home.path().c_str(),1)!=0)throw std::runtime_error("set Warp playback app data");
#endif
        if(argc==2 && std::string_view(argv[1])=="--saved-reverse-affine-only") {
            savedReverseAffineAudition();
            savedReverseAffineSeam();
            savedReverseSelectedAffine();
        }
        else if(argc==3 && std::string_view(argv[1])=="--saved-reverse-affine-cold-time")timeSavedReverseAffineAudition(argv[2]);
        else if(argc==2 && std::string_view(argv[1])=="--long-warp-speed-only")longWarpResponse();
        else if(argc==2 && std::string_view(argv[1])=="--zero-origin-bezier-only")zeroOriginBezierEndpoint();
        else if(argc==2 && std::string_view(argv[1])=="--ramp-relative-origin-only")relativeWarpAfterLongLead();
        else if(argc==2 && std::string_view(argv[1])=="--ramp-relative-boundary-only")relativeWarpAfterLongLead(true);
        else if(argc==2 && std::string_view(argv[1])=="--stepped-prepared-only")steppedPreparedWarpProjection();
        else if(argc==2 && std::string_view(argv[1])=="--source-revision-only")sameMtimeSourceInvalidatesRetainedWarp();
        else if(argc==2 && std::string_view(argv[1])=="--redundant-tempo-only")redundantTempoWarpBoundary();
        else if(argc==2 && std::string_view(argv[1])=="--fixed-native-end-only")nativeEndAtHeldHalfFrame();
        else if(argc==2 && std::string_view(argv[1])=="--stepped-native-crop-only")nativeEndAfterIntegralTempoStep(SteppedNativeEnd::Crop);
        else if(argc==2 && std::string_view(argv[1])=="--reverse-stepped-crop") {
            nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ReverseCrop);
            nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ReverseCrop,Precision::Float64);
        }
        else if(argc==2 && std::string_view(argv[1])=="--reverse-stepped-natural") {
            for (const auto precision : {Precision::Float32,Precision::Float64}) {
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ReverseNatural,precision);
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ReverseNaturalAcrossStep,precision);
            }
        }
        else if(argc==2 && std::string_view(argv[1])=="--forward-stepped-natural") {
            for (const auto precision : {Precision::Float32,Precision::Float64}) {
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ForwardNatural,precision);
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ForwardNaturalAcrossStep,precision);
            }
        }
        else if(argc==2 && std::string_view(argv[1])=="--stepped-native-one-shot")steppedNativeOneShots();
        else if(argc==2 && std::string_view(argv[1])=="--stepped-native-beats-texture")steppedNativeBeatsAndTexture(false);
        else if(argc==2 && std::string_view(argv[1])=="--stepped-cropped-beats-texture")steppedNativeBeatsAndTexture(true);
        else if(argc==2 && std::string_view(argv[1])=="--stepped-reverse-beats-texture") {
            steppedNativeBeatsAndTexture(false,true);
            steppedNativeBeatsAndTexture(true,true);
        }
        else if(argc==2 && std::string_view(argv[1])=="--saved-native-loop-real-step") {
            for (const bool trimmed : {false,true}) {
                savedNativeLoopCrossesStep(1,trimmed);
                savedNativeLoopCrossesStep(2,trimmed);
            }
        }
        else if(argc==2 && std::string_view(argv[1])=="--native-sparse-page-union") {
            savedSparseNativePageUnion(0);
            savedSparseNativePageUnion(0,audio::WarpMode::Texture);
            savedSparseNativePageUnion(8);
            savedSparseNativePageUnion(10);
            savedSparseNativePageUnion(12);
            savedSparseNativePageUnion(12,audio::WarpMode::Beats,17);
            savedSparseNativePageUnion(0,audio::WarpMode::Beats,12,11);
            savedNativeTextureTenPages();
            savedNativeTextureOutputPage(false);
            savedNativeTextureOutputPage(true);
            savedNativeLoopCacheBudget();
        }
        else if(argc==2 && std::string_view(argv[1])=="--long-native-page-proof")nativeLongMiddleLapPaging();
        else if(argc==2 && std::string_view(argv[1])=="--stepped-held-native-loop")steppedHeldNativeLoops();
        else if(argc==2 && std::string_view(argv[1])=="--stepped-held-trimmed-native-loop")steppedHeldNativeLoops(0,true);
        else if(argc==2 && std::string_view(argv[1])=="--stepped-held-trimmed-loop-guards") {
            steppedHeldNativeLoops(1,true);
            steppedHeldNativeLoops(2,true);
            steppedHeldNativeLoops(3,true);
        }
        else if(argc==2 && std::string_view(argv[1])=="--stepped-held-loop-guards") {
            steppedHeldNativeLoops(1);
            steppedHeldNativeLoops(2);
        }
        else if(argc==2 && std::string_view(argv[1])=="--fixed-reverse-end-only")reverseNativeEndAtHeldHalfFrame();
        else if(argc==2 && std::string_view(argv[1])=="--stepped-native-wrap")steppedNativeWarpLoops();
        else if(argc==2 && std::string_view(argv[1])=="--cross-step-native-wrap") {
            nativeWarpLoopCrossesStep(false);nativeWarpLoopCrossesStep(true);
        }
        else if(argc==2 && std::string_view(argv[1])=="--fixed-native-wrap-only")nativeWrapAtHeldHalfFrame();
        else if(argc==2 && std::string_view(argv[1])=="--fixed-r3-origin-only")steadyR3OriginAtHeldHalfFrame();
        else if(argc==2 && std::string_view(argv[1])=="--stepped-r3-origin-only")r3OriginAfterIntegralTempoStep();
        else if(argc==2 && std::string_view(argv[1])=="--fixed-r3-end-only")r3EndAtHeldHalfFrame();
        else if(argc==2 && std::string_view(argv[1])=="--relative-r3-step-end") {
            r3EndAtHeldHalfFrame(true,8082);
            r3EndAtHeldHalfFrame(true,q);
        }
        else {
            modesAndLoops();longWarpResponse();longWarpResponse(true);
            sharedBeatsOnsets();sourceRatesAndTempoBoundary();
            redundantTempoWarpBoundary();sourceRelativeHalfFrame();zeroOriginBezierEndpoint();relativeWarpAfterLongLead();relativeWarpAfterLongLead(true);nativeEndAtHeldHalfFrame();
            nativeEndAfterIntegralTempoStep(SteppedNativeEnd::Crop);
            for (const auto precision : {Precision::Float32,Precision::Float64}) {
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ReverseCrop,precision);
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ReverseNatural,precision);
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ReverseNaturalAcrossStep,precision);
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ForwardNatural,precision);
                nativeEndAfterIntegralTempoStep(SteppedNativeEnd::ForwardNaturalAcrossStep,precision);
            }
            steppedNativeOneShots();
            steppedNativeBeatsAndTexture(false);
            steppedNativeBeatsAndTexture(true);
            steppedNativeBeatsAndTexture(false,true);
            steppedNativeBeatsAndTexture(true,true);
            steppedHeldNativeLoops();
            steppedHeldNativeLoops(1);
            steppedHeldNativeLoops(2);
            steppedHeldNativeLoops(0,true);
            steppedHeldNativeLoops(1,true);
            steppedHeldNativeLoops(2,true);
            steppedHeldNativeLoops(3,true);
            for (const bool trimmed : {false,true}) {
                savedNativeLoopCrossesStep(1,trimmed);
                savedNativeLoopCrossesStep(2,trimmed);
            }
            nativeLongMiddleLapPaging();
            savedSparseNativePageUnion(0);
            savedSparseNativePageUnion(0,audio::WarpMode::Texture);
            savedSparseNativePageUnion(8);
            savedSparseNativePageUnion(10);
            savedSparseNativePageUnion(12);
            savedSparseNativePageUnion(12,audio::WarpMode::Beats,17);
            savedSparseNativePageUnion(0,audio::WarpMode::Beats,12,11);
            savedNativeTextureTenPages();
            savedNativeTextureOutputPage(false);
            savedNativeTextureOutputPage(true);
            savedNativeLoopCacheBudget();
            reverseNativeEndAtHeldHalfFrame();nativeWrapAtHeldHalfFrame();
            steppedNativeWarpLoops();
            nativeWarpLoopCrossesStep(false);nativeWarpLoopCrossesStep(true);
            steadyR3OriginAtHeldHalfFrame();r3OriginAfterIntegralTempoStep();r3EndAtHeldHalfFrame();
            r3EndAtHeldHalfFrame(true);r3EndAtHeldHalfFrame(true,8082);r3EndAtHeldHalfFrame(true,q);
            rampProjection();modelAndRefusals();workerFailure();
            replacementSourceInvalidatesWarp();sameMtimeSourceInvalidatesRetainedWarp();
            unwarpedPitch();compressedPitchAndRecordingWarp();
            trimmedMusicalOffset();trimAtWarpMarker();extendWarpWithStalePhysicalPin();warpedEditsKeepHeardFades();
            warpFadeProjectionAndSharing();warpFadesAcrossTempoAndLinearSplit();
            savedReverseAffineAudition();
            savedReverseAffineSeam();
            savedReverseSelectedAffine();
        }
    } catch(const std::exception& error){check(false,error.what());}
    check(callbackAllocations.load()==0 && audio::callbackFileIo.load()==0,
          "actual warped audio callback allocates nothing and performs no file I/O");
    std::printf("%d checks, %d failures\n",checks,failures);
    return failures?1:0;
}
