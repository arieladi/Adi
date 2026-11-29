// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/warp_render_cache.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/transients.hpp"
#include <numbers>
#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_source_analysis.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/publish_file.hpp"
#include <rubberband/RubberBandStretcher.h>
#include <samplerate.h>
#include <exception>
#include <algorithm>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>

namespace adi::audio {
struct WarpPreparation {
    static std::shared_ptr<PreparedWarp> make(const std::filesystem::path& directory,std::uint32_t rate,std::uint16_t channels,std::uint64_t frames) {
        return std::shared_ptr<PreparedWarp>(new PreparedWarp(directory,rate,channels,frames));
    }
};
namespace {
namespace fs=std::filesystem;
constexpr std::uint32_t blockFrames=4096;
constexpr std::uint64_t maxFrames=(std::uint64_t{1}<<31)-1;
constexpr std::size_t maxAnchors=1000000;
struct Failure {WarpError code;const char* text;};
void cancelled(std::stop_token stop){if(stop.stop_requested())throw Failure{WarpError::Cancelled,"warp cancelled"};}
struct Decoded {
    fs::path file;
    DecodeCache* cache = nullptr;
    Decoded(const fs::path& source,std::stop_token stop,DecodeCache* owner)
        : file(playableFile(source,stop,owner)) {
        if (file != source) cache = &(owner ? *owner : defaultDecodeCache());
    }
    ~Decoded(){if(cache)try{cache->release(file);}catch(...){}}
};
std::shared_ptr<PreparedWarp> stage(const WarpRenderPlan& plan,std::uint16_t channels) {
    if(plan.workFolder.empty())throw Failure{WarpError::InvalidPlan,"warp needs a private work folder"};
    fs::create_directories(plan.workFolder);
    static std::atomic<std::uint64_t> serial{0};
    for(unsigned attempt=0;attempt<128;++attempt) {
        const auto folder=plan.workFolder/("warp-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+"-"+std::to_string(serial.fetch_add(1)));
        std::error_code error;
        if(fs::create_directory(folder,error)) {
            try{return WarpPreparation::make(folder,plan.outputRate,channels,plan.anchors.back().outputFrame);}
            catch(...){std::error_code cleanup;fs::remove(folder,cleanup);throw;}
        }
        if(error && error!=std::errc::file_exists)throw fs::filesystem_error("warp staging",folder,error);
    }
    throw Failure{WarpError::Io,"cannot reserve warp output"};
}
void validate(const WarpRenderPlan& plan,const WavReader& reader) {
    if(plan.sourceFrames==0 || plan.sourceFrames>maxFrames || plan.sourceStart>reader.frames() ||
       plan.sourceFrames>reader.frames()-plan.sourceStart || reader.channels()==0 || reader.channels()>64 ||
       reader.sampleRate()<8000 || reader.sampleRate()>768000 || plan.outputRate<44100 || plan.outputRate>768000 ||
       plan.anchors.size()<2 || plan.anchors.size()>maxAnchors || !std::isfinite(plan.transposeSemis) ||
       plan.transposeSemis<-96 || plan.transposeSemis>96 || !std::isfinite(plan.formantScale) ||
       plan.formantScale<=0 || plan.formantScale>8)
        throw Failure{WarpError::InvalidPlan,"invalid warp source, rate, pitch or anchor count"};
    if(plan.anchors.front()!=WarpAnchor{0,0} || plan.anchors.back().sourceFrame!=plan.sourceFrames ||
       plan.anchors.back().outputFrame==0 || plan.anchors.back().outputFrame>maxFrames)
        throw Failure{WarpError::InvalidPlan,"warp anchors must cover the complete source and output"};
    for(std::size_t index=1;index<plan.anchors.size();++index)
        if(plan.anchors[index].sourceFrame<=plan.anchors[index-1].sourceFrame ||
           plan.anchors[index].outputFrame<=plan.anchors[index-1].outputFrame)
            throw Failure{WarpError::InvalidPlan,"warp anchors must increase in both clocks"};
    if(plan.transients.size()>1000000)throw Failure{WarpError::InvalidPlan,"too many warp onsets"};
    for(const auto frame:plan.transients)if(frame>=plan.sourceFrames)throw Failure{WarpError::InvalidPlan,"warp onset lies outside its source"};
}
struct RePitchInput {
    WavReader& reader;
    const WarpRenderPlan& plan;
    std::stop_token stop;
    std::vector<float> buffer;
    std::uint64_t position=0,padding=0;
    std::exception_ptr error;
    RePitchInput(WavReader& source,const WarpRenderPlan& spec,std::stop_token token)
        :reader(source),plan(spec),stop(token),buffer(static_cast<std::size_t>(blockFrames)*source.channels()) {
        double largest=1;
        for(std::size_t index=1;index<plan.anchors.size();++index)
            largest=std::max(largest,static_cast<double>(plan.anchors[index].sourceFrame-plan.anchors[index-1].sourceFrame)/
                static_cast<double>(plan.anchors[index].outputFrame-plan.anchors[index-1].outputFrame));
        padding=static_cast<std::uint64_t>(std::ceil(largest))*2048;
    }
    static long supply(void* opaque,float** samples)noexcept {
        auto& state=*static_cast<RePitchInput*>(opaque);
        *samples=state.buffer.data();
        if(state.stop.stop_requested())return 0;
        try {
            if(state.position<state.plan.sourceFrames) {
                const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames,state.plan.sourceFrames-state.position));
                if(state.reader.read(state.buffer.data(),count)!=count)throw Failure{WarpError::Io,"short Re-Pitch source read"};
                for(std::size_t index=0;index<static_cast<std::size_t>(count)*state.reader.channels();++index)
                    if(!std::isfinite(state.buffer[index]))state.buffer[index]=0;
                state.position+=count;return static_cast<long>(count);
            }
            const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames,state.padding));
            std::fill(state.buffer.begin(),state.buffer.end(),0.0f);state.padding-=count;return static_cast<long>(count);
        } catch(...){state.error=std::current_exception();return 0;}
    }
};
void renderRePitch(const WarpRenderPlan& plan,WavReader& reader,WavWriter& writer,std::stop_token stop) {
    if(plan.transposeSemis!=0)throw Failure{WarpError::InvalidPlan,"Re-Pitch derives pitch from the warp rate"};
    for(std::size_t index=1;index<plan.anchors.size();++index) {
        const double ratio=static_cast<double>(plan.anchors[index].outputFrame-plan.anchors[index-1].outputFrame)/
            static_cast<double>(plan.anchors[index].sourceFrame-plan.anchors[index-1].sourceFrame);
        if(!src_is_valid_ratio(ratio))throw Failure{WarpError::InvalidPlan,"Re-Pitch segment ratio is outside the resampler range"};
    }
    reader.seek(plan.sourceStart);RePitchInput input(reader,plan,stop);int error=0;
    auto* raw=src_callback_new(&RePitchInput::supply,SRC_SINC_BEST_QUALITY,reader.channels(),&error,&input);
    if(!raw)throw Failure{WarpError::Process,"cannot prepare Re-Pitch resampler"};
    const std::unique_ptr<SRC_STATE,decltype(&src_delete)> state(raw,&src_delete);
    std::vector<float> output(static_cast<std::size_t>(blockFrames)*reader.channels());
    for(std::size_t index=1;index<plan.anchors.size();++index) {
        const auto frames=plan.anchors[index].outputFrame-plan.anchors[index-1].outputFrame;
        const double ratio=static_cast<double>(frames)/
            static_cast<double>(plan.anchors[index].sourceFrame-plan.anchors[index-1].sourceFrame);
        // No ratio ramp: each explicit anchor is a change of tape speed.
        if(src_set_ratio(state.get(),ratio)!=0)throw Failure{WarpError::Process,"cannot set Re-Pitch ratio"};
        for(std::uint64_t position=0;position<frames;) {
            cancelled(stop);const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames,frames-position));
            const auto received=src_callback_read(state.get(),ratio,static_cast<long>(count),output.data());
            cancelled(stop);if(input.error)std::rethrow_exception(input.error);
            if(received!=static_cast<long>(count))throw Failure{WarpError::Process,"Re-Pitch output ended before its declared duration"};
            writer.write(output.data(),count);position+=count;
        }
    }
}

struct NativeSource {
    WavReader& reader;const WarpRenderPlan& plan;
    std::vector<float> page;
    std::uint64_t first=std::numeric_limits<std::uint64_t>::max();std::uint32_t count=0;
    NativeSource(WavReader& source,const WarpRenderPlan& spec):reader(source),plan(spec),
        page(static_cast<std::size_t>(blockFrames+1)*source.channels()){}
    float sample(double position,std::uint16_t channel) {
        if(!(position>=0) || position>=static_cast<double>(plan.sourceFrames))return 0;
        const auto frame=static_cast<std::uint64_t>(position),start=frame/blockFrames*blockFrames;
        if(first!=start) {
            count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames+1,plan.sourceFrames-start));
            reader.seek(plan.sourceStart+start);
            if(reader.read(page.data(),count)!=count)throw Failure{WarpError::Io,"short native warp source read"};
            first=start;
        }
        const auto local=static_cast<std::size_t>(frame-first);const auto channels=reader.channels();
        const double a=page[local*channels+channel],b=local+1<count?page[(local+1)*channels+channel]:0;
        const double fraction=position-static_cast<double>(frame);
        return static_cast<float>((std::isfinite(a)?a:0)*(1-fraction)+(std::isfinite(b)?b:0)*fraction);
    }
};
double mapped(const std::vector<WarpAnchor>& anchors,double position,bool sourceToOutput) {
    auto from=[&](const WarpAnchor& point){return sourceToOutput?point.sourceFrame:point.outputFrame;};
    auto to=[&](const WarpAnchor& point){return sourceToOutput?point.outputFrame:point.sourceFrame;};
    const auto next=std::upper_bound(anchors.begin(),anchors.end(),position,[&](double at,const WarpAnchor& point){return at<static_cast<double>(from(point));});
    const auto index=next==anchors.begin()?std::size_t{0}:next==anchors.end()?anchors.size()-2:static_cast<std::size_t>(next-anchors.begin()-1);
    const auto& a=anchors[index];const auto& b=anchors[index+1];
    return static_cast<double>(to(a))+(position-static_cast<double>(from(a)))*
        static_cast<double>(to(b)-to(a))/static_cast<double>(from(b)-from(a));
}
void renderBeats(const WarpRenderPlan& plan,WavReader& reader,WavWriter& writer,std::stop_token stop) {
    if(!std::isfinite(plan.transientEnvelope) || plan.transientEnvelope<0 || plan.transientEnvelope>1 ||
       (plan.transientLoop!=TransientLoop::Off && plan.transientLoop!=TransientLoop::Forward && plan.transientLoop!=TransientLoop::PingPong))
        throw Failure{WarpError::InvalidPlan,"invalid Beats envelope or transient loop"};
    auto onsets=plan.transients;
    if(onsets.empty()) {
        const auto detected=detectTransients(reader,plan.sourceStart,plan.sourceFrames,50,stop);
        cancelled(stop);if(!detected)throw Failure{WarpError::Process,"cannot read the Beats onset map"};onsets=detected.frames;
    }
    for(const auto onset:onsets)if(onset>=plan.sourceFrames)throw Failure{WarpError::InvalidPlan,"Beats onset lies outside its source"};
    for(const auto& anchor:plan.anchors)onsets.push_back(anchor.sourceFrame);
    std::sort(onsets.begin(),onsets.end());onsets.erase(std::unique(onsets.begin(),onsets.end()),onsets.end());
    std::vector<WarpAnchor> slices;
    for(const auto onset:onsets) {
        const auto out=static_cast<std::uint64_t>(std::llround(mapped(plan.anchors,static_cast<double>(onset),true)));
        if(slices.empty() || out>slices.back().outputFrame)slices.push_back({onset,out});
    }
    if(slices.size()<2 || slices.back()!=plan.anchors.back())throw Failure{WarpError::InvalidPlan,"Beats boundaries are below output sample precision"};
    NativeSource source(reader,plan);std::vector<float> output(static_cast<std::size_t>(blockFrames)*reader.channels());
    const double pitch=std::exp2(plan.transposeSemis/12);
    std::size_t slice=0;
    for(std::uint64_t first=0;first<plan.anchors.back().outputFrame;) {
        cancelled(stop);const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames,plan.anchors.back().outputFrame-first));
        for(std::uint32_t frame=0;frame<count;++frame) {
            const auto position=first+frame;
            while(slice+2<slices.size() && slices[slice+1].outputFrame<=position)++slice;
            const auto& a=slices[slice];const auto& b=slices[slice+1];
            const double local=static_cast<double>(position-a.outputFrame)*pitch,span=static_cast<double>(b.sourceFrame-a.sourceFrame);
            double readAt=local;
            if(readAt>=span) {
                if(plan.transientLoop==TransientLoop::Off)readAt=-1;
                else {
                    const double begin=std::min(span-1,std::max(1.0,plan.outputRate*0.01)),body=span-begin;
                    if(plan.transientLoop==TransientLoop::Forward)readAt=begin+std::fmod(readAt-begin,body);
                    else if(body<=1)readAt=begin;
                    else {const double phase=std::fmod(readAt-begin,2*(body-1));readAt=begin+(phase<body?phase:2*(body-1)-phase);}
                }
            }
            const double gain=std::exp(-12*(1-plan.transientEnvelope)*local/std::max(1.0,span));
            for(std::uint16_t channel=0;channel<reader.channels();++channel)
                output[static_cast<std::size_t>(frame)*reader.channels()+channel]=readAt<0?0:static_cast<float>(source.sample(static_cast<double>(a.sourceFrame)+readAt,channel)*gain);
        }
        writer.write(output.data(),count);first+=count;
    }
}
std::uint64_t grainRandom(std::uint64_t seed,std::int64_t index)noexcept {
    std::uint64_t value=seed+static_cast<std::uint64_t>(index)*0x9e3779b97f4a7c15ULL;
    value=(value^(value>>30))*0xbf58476d1ce4e5b9ULL;value=(value^(value>>27))*0x94d049bb133111ebULL;return value^(value>>31);
}
void renderTexture(const WarpRenderPlan& plan,WavReader& reader,WavWriter& writer,std::stop_token stop) {
    if(!std::isfinite(plan.grainSeconds) || plan.grainSeconds<0.001 || plan.grainSeconds>1 ||
       !std::isfinite(plan.fluctuation) || plan.fluctuation<0 || plan.fluctuation>1)
        throw Failure{WarpError::InvalidPlan,"invalid Texture grain size or fluctuation"};
    const auto grain=std::max<std::int64_t>(4,std::llround(plan.grainSeconds*plan.outputRate));
    const auto hop=std::max<std::int64_t>(1,grain/4),half=grain/2;
    const double pitch=std::exp2(plan.transposeSemis/12);NativeSource source(reader,plan);
    std::vector<double> mixed(static_cast<std::size_t>(blockFrames)*reader.channels()),weights(blockFrames);
    std::vector<float> output(mixed.size());
    for(std::uint64_t first=0;first<plan.anchors.back().outputFrame;) {
        cancelled(stop);const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames,plan.anchors.back().outputFrame-first));
        std::fill(mixed.begin(),mixed.end(),0.0);std::fill(weights.begin(),weights.end(),0.0);
        const auto start=static_cast<std::int64_t>(first),end=start+count;
        const auto firstGrain=static_cast<std::int64_t>(std::floor(static_cast<double>(start-half)/static_cast<double>(hop)));
        const auto lastGrain=(end+half)/hop;
        for(auto index=firstGrain;index<=lastGrain;++index) {
            cancelled(stop);const auto center=index*hop,left=center-half,right=left+grain;
            const auto begin=std::max(start,left),finish=std::min(end,right);
            if(finish<=begin)continue;
            const double jitter=(static_cast<double>(grainRandom(plan.seed,index)>>11)/0x1p53-0.5)*2*plan.fluctuation*static_cast<double>(grain);
            const double sourceCenter=mapped(plan.anchors,static_cast<double>(center),false)+jitter;
            for(auto position=begin;position<finish;++position) {
                const double phase=static_cast<double>(position-left)/static_cast<double>(grain);
                const double weight=0.5-0.5*std::cos(2*std::numbers::pi*phase);
                const auto local=static_cast<std::size_t>(position-start);weights[local]+=weight;
                const double readAt=sourceCenter+static_cast<double>(position-center)*pitch;
                for(std::uint16_t channel=0;channel<reader.channels();++channel)
                    mixed[local*reader.channels()+channel]+=source.sample(readAt,channel)*weight;
            }
        }
        for(std::uint32_t frame=0;frame<count;++frame)for(std::uint16_t channel=0;channel<reader.channels();++channel) {
            const auto local=static_cast<std::size_t>(frame)*reader.channels()+channel;
            output[local]=weights[frame]>0?static_cast<float>(mixed[local]/weights[frame]):0;
        }
        writer.write(output.data(),count);first+=count;
    }
}

void selectStereoWarpInput(float* pcm,std::uint32_t frames,WarpInputChannel channel) noexcept {
    const auto selected = channel == WarpInputChannel::Right ? 1u : 0u;
    for (std::size_t frame = 0; frame < frames; ++frame)
        pcm[2*frame+(1-selected)] = pcm[2*frame+selected];
}

template<class Read, class Write>
void renderR3(const WarpRenderPlan& plan,std::uint32_t sourceRate,std::uint16_t channels,
              Read&& readSource,Write&& write,std::stop_token stop,
              std::optional<std::uint64_t> stopAfterOutput = std::nullopt,
              bool durationOnly = false,std::optional<WarpInputChannel> selectedChannel = {}) {
    using Stretcher=RubberBand::RubberBandStretcher;
    auto options=Stretcher::OptionProcessOffline|Stretcher::OptionEngineFiner|Stretcher::OptionThreadingNever;
    if(plan.mode==WarpMode::Tones) {
        if(!std::isfinite(plan.grainSeconds) || plan.grainSeconds<0.001 || plan.grainSeconds>1)
            throw Failure{WarpError::InvalidPlan,"invalid Tones grain size"};
        if(plan.grainSeconds<=0.05)options|=Stretcher::OptionWindowShort;
    }
    if(plan.mode==WarpMode::ComplexPro)options|=Stretcher::OptionFormantPreserved;
    const double rateScale=static_cast<double>(sourceRate)/plan.outputRate;
    const auto outputFrames=plan.anchors.back().outputFrame;
    Stretcher stretcher(sourceRate,channels,options,
        static_cast<double>(outputFrames)/static_cast<double>(plan.sourceFrames),std::exp2(plan.transposeSemis/12)*rateScale);
    if(stretcher.getEngineVersion()!=3)throw Failure{WarpError::Process,"R3 engine unavailable"};
    stretcher.setDebugLevel(0);
    // R3 applies this envelope correction before its pitch resampler.
    // Correct only the musical transpose: file-rate conversion is already
    // countered by pitchScale, so multiplying by rateScale here would move
    // the formants when the same file is played at a different session rate.
    if(plan.mode==WarpMode::ComplexPro)stretcher.setFormantScale(plan.formantScale/std::exp2(plan.transposeSemis/12));
    stretcher.setExpectedInputDuration(static_cast<std::size_t>(plan.sourceFrames));
    stretcher.setMaxProcessSize(blockFrames);
    std::map<std::size_t,std::size_t> anchors;
    // R3 derives its first ratio from its first key-frame pair. The origin
    // 0->0 would divide by zero; overall duration supplies both endpoints.
    for(std::size_t index=1;index+1<plan.anchors.size();++index) {
        const auto& point=plan.anchors[index];anchors.emplace(static_cast<std::size_t>(point.sourceFrame),static_cast<std::size_t>(point.outputFrame));
    }
    stretcher.setKeyFrameMap(anchors);
    std::vector<float> interleaved(static_cast<std::size_t>(blockFrames)*channels);
    std::vector<std::vector<float>> planes(channels,std::vector<float>(blockFrames));
    std::vector<const float*> input(channels);std::vector<float*> output(channels);
    for(std::size_t channel=0;channel<channels;++channel){input[channel]=planes[channel].data();output[channel]=planes[channel].data();}
    auto read=[&](std::uint64_t position,std::uint32_t frames) {
        cancelled(stop);
        readSource(plan.sourceStart + position,interleaved.data(),frames);
        if (channels == 2 && selectedChannel) selectStereoWarpInput(interleaved.data(),frames,*selectedChannel);
        for(std::uint32_t frame=0;frame<frames;++frame)for(std::size_t channel=0;channel<channels;++channel)
            planes[channel][frame]=std::isfinite(interleaved[static_cast<std::size_t>(frame)*channels+channel])?interleaved[static_cast<std::size_t>(frame)*channels+channel]:0;
    };
    // Pinned R3 study only counts the duration. Endpoint-only prefix renders
    // already passed that exact duration with setExpectedInputDuration.
    if (!durationOnly || !anchors.empty()) {
        for(std::uint64_t position=0;position<plan.sourceFrames;) {
            const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames,plan.sourceFrames-position));
            read(position,count);position+=count;
            stretcher.study(input.data(),count,position==plan.sourceFrames);
        }
    }
    std::uint64_t written=0;
    auto drain=[&]() {
        for(int available=stretcher.available();available>0;available=stretcher.available()) {
            cancelled(stop);const auto requested=std::min<std::size_t>(blockFrames,static_cast<std::size_t>(available));
            const auto count=stretcher.retrieve(output.data(),requested);
            if(count==0 || count>requested)throw Failure{WarpError::Process,"R3 output stalled"};
            if(count>outputFrames-written)throw Failure{WarpError::Process,"R3 output exceeds its declared duration"};
            for(std::size_t frame=0;frame<count;++frame)for(std::size_t channel=0;channel<channels;++channel)
                interleaved[frame*channels+channel]=planes[channel][frame];
            write(written,interleaved.data(),static_cast<std::uint32_t>(count));written+=count;
        }
    };
    for(std::uint64_t position=0;position<plan.sourceFrames;) {
        const auto count=static_cast<std::uint32_t>(std::min<std::uint64_t>(blockFrames,plan.sourceFrames-position));
        read(position,count);position+=count;
        stretcher.process(input.data(),count,position==plan.sourceFrames);
        drain();
        // Each retrieved sample is final. The cropped-page caller already has
        // its complete output once this prefix has drained.
        if (stopAfterOutput && position < plan.sourceFrames && written >= *stopAfterOutput) {
            cancelled(stop);
            return;
        }
    }
    drain();
    if(written!=outputFrames || stretcher.available()!=-1)throw Failure{WarpError::Process,"R3 did not produce its declared duration"};
}

void renderR3(const WarpRenderPlan& plan,WavReader& reader,WavWriter& writer,std::stop_token stop,
              std::optional<WarpInputChannel> selectedChannel) {
    auto cursor=std::numeric_limits<std::uint64_t>::max();
    renderR3(plan,reader.sampleRate(),reader.channels(),
        [&](std::uint64_t first,float* output,std::uint32_t frames) {
            if (cursor!=first) reader.seek(first);
            if (reader.read(output,frames)!=frames) throw Failure{WarpError::Io,"short warp source read"};
            cursor=first+frames;
        },[&](std::uint64_t,const float* pcm,std::uint32_t frames) {
            writer.write(pcm,frames);
        },stop,std::nullopt,false,selectedChannel);
}
}

namespace {
struct UnityR3PageShape {
    std::uint32_t pageFrames, historyFrames, cropAlignment, sourceLengthFloor;
};

std::optional<UnityR3PageShape> unityR3PageShape(std::uint32_t rate,WarpMode mode) noexcept {
    if ((rate != 44100 && rate != 48000 && rate != 96000) ||
        (mode != WarpMode::Complex && mode != WarpMode::ComplexPro && mode != WarpMode::Tones))
        return {};

    // Pinned R3 rounds rate/32 up to a power of two for classification.
    // The input window covers either the longest FFT (two classification
    // windows) or the classification FFT plus its short-mode read-ahead.
    const auto classification = rate == 96000 ? 4096u : 2048u;
    const auto sourceWindow = mode == WarpMode::Tones ? classification + classification/4 : 2*classification;
    const auto historyFrames = 2*sourceWindow;
    const auto pageFrames = (8192u*rate+47999u)/48000u;
    // Keep the source-length floor based on the original block-aligned crop.
    const auto sourceLengthFloor = (pageFrames+2*historyFrames+2*(blockFrames-1))/blockFrames*blockFrames;
    if (rate == 96000 && mode != WarpMode::Tones) {
        // At offline unity the pinned R3 input hop is 256 samples, and
        // only the 4096-point classification transform contributes audio.
        // Phase resets on every hop, with a 2048-point synthesis window.
        // One classification window of source halo covers both supports.
        return UnityR3PageShape{pageFrames,classification,256,sourceLengthFloor};
    }
    return UnityR3PageShape{pageFrames,historyFrames,blockFrames,sourceLengthFloor};
}

bool validUnityR3Source(std::uint64_t start,std::uint64_t frames,std::uint16_t channels,
                         const UnityR3PageShape& shape) noexcept {
    return channels >= 1 && channels <= 2 && frames > shape.sourceLengthFloor && frames <= maxFrames &&
        start <= std::numeric_limits<std::uint64_t>::max()-frames;
}
std::optional<std::uint32_t> unityR3PlanPageFrames(const WarpRenderPlan& plan,
    std::uint32_t sourceRate,std::uint16_t channels) noexcept {
    const auto shape = unityR3PageShape(sourceRate,plan.mode);
    if (!shape || sourceRate != plan.outputRate ||
        !validUnityR3Source(plan.sourceStart,plan.sourceFrames,channels,*shape) ||
        plan.transposeSemis != 0 || plan.formantScale != 1 ||
        (plan.mode == WarpMode::Tones && plan.grainSeconds != kArrangementTonesGrainSeconds) ||
        plan.anchors.size() < 2 || plan.anchors.size() > maxAnchors || plan.anchors.front() != WarpAnchor{0,0} ||
        plan.anchors.back() != WarpAnchor{plan.sourceFrames,plan.sourceFrames})
        return {};
    // The offline R3 key-frame map changes the time ratio at each marker.
    // Strictly increasing identity anchors leave it exactly at unity, so
    // the bounded page render can use its endpoint-only map.
    const auto nonidentity = std::adjacent_find(plan.anchors.begin(),plan.anchors.end(),
        [](const WarpAnchor& before,const WarpAnchor& next) {
            return next.sourceFrame <= before.sourceFrame || next.sourceFrame != next.outputFrame;
        });
    if (nonidentity != plan.anchors.end()) return {};
    return shape->pageFrames;
}

bool exactReverseTerminal(const ReverseTerminalSpan& span,std::optional<WarpInputChannel> selectedChannel) noexcept {
    if (selectedChannel && *selectedChannel!=WarpInputChannel::Left && *selectedChannel!=WarpInputChannel::Right)
        return false;
    const auto shape = unityR3PageShape(96000,span.mode);
    // The pinned 96 kHz R3 schedule emits no PCM from the first input
    // block. The second nonfinal block emits 1,259 (5:4), 1,769 (7:5),
    // or 1,024 (6:5) compensated frames. At 4:5 neither of the first
    // two blocks emits PCM. A third nonfinal block emits 2,560 frames.
    const bool unity=span.outputFrames==span.sourceFrames;
    const bool affine=span.sourceFrames<=maxFrames && std::fegetround()==FE_TONEAREST &&
        ((span.sourceFrames%4==0 && span.outputFrames==span.sourceFrames/4*5 && span.frames<=1259) ||
         (!selectedChannel && span.sourceFrames%5==0 &&
          ((span.outputFrames==span.sourceFrames/5*7 && span.frames<=1769) ||
           (span.outputFrames==span.sourceFrames/5*6 && span.frames<=1024) ||
           (span.outputFrames==span.sourceFrames/5*4 && span.frames<=2560))));
    const bool terminal = (span.mode == WarpMode::Complex || span.mode == WarpMode::ComplexPro) && shape &&
        span.pageFrames == shape->pageFrames && validUnityR3Source(span.sourceStart,span.sourceFrames,2,*shape) &&
        (unity || affine) && span.outputFrames<=maxFrames && span.first<span.outputFrames &&
        span.frames>0 && span.frames<=kReverseTerminalFrames && span.frames==span.outputFrames-span.first;
    if (!terminal) return false;
    const auto pageDistance=(span.outputFrames-1)/span.pageFrames-span.first/span.pageFrames;
    return pageDistance<=1;
}

}

std::optional<std::uint32_t> reversedUnityR3PageFrames(const WarpRenderPlan& plan,
    std::uint32_t sourceRate,std::uint16_t channels) noexcept {
    // The multi-window 96 kHz modes can exhaust read-ahead even with
    // optimized DSP. Keep their whole prepared render.
    if (sourceRate == 96000 && (plan.mode == WarpMode::Complex || plan.mode == WarpMode::ComplexPro)) return {};
    return unityR3PlanPageFrames(plan,sourceRate,channels);
}

std::optional<ReverseTerminalSpan> reverseTerminalSpan(const WarpRenderPlan& plan,
    std::uint32_t sourceRate, std::uint16_t channels, std::uint64_t first, std::uint64_t frames) noexcept {
    return reverseTerminalSpan(plan,sourceRate,channels,first,frames,{});
}

std::optional<ReverseTerminalSpan> reverseTerminalSpan(const WarpRenderPlan& plan,
    std::uint32_t sourceRate, std::uint16_t channels, std::uint64_t first, std::uint64_t frames,
    std::optional<WarpInputChannel> selectedChannel) noexcept {
    if (sourceRate!=96000 || plan.outputRate!=sourceRate || channels!=2 ||
        frames>kReverseTerminalFrames || plan.transposeSemis!=0 || plan.formantScale!=1 ||
        plan.anchors.size()!=2 || plan.anchors.front()!=WarpAnchor{0,0} ||
        plan.anchors.back().sourceFrame!=plan.sourceFrames)
        return {};
    const auto shape=unityR3PageShape(sourceRate,plan.mode);
    if (!shape) return {};
    ReverseTerminalSpan span{plan.sourceStart,plan.sourceFrames,plan.anchors.back().outputFrame,first,
                             static_cast<std::uint32_t>(frames),shape->pageFrames,plan.mode};
    return exactReverseTerminal(span,selectedChannel) ? std::optional{span} : std::nullopt;
}

void renderReversedUnityR3Page(const WarpPcmReader& reader,std::uint64_t sourceStart,std::uint64_t sourceFrames,
                               std::uint32_t rate,WarpMode mode,std::uint16_t channels,
                               std::uint64_t first,std::span<float> output) {
    const auto shape = unityR3PageShape(rate,mode);
    if (onAudioThread || !reader.read || !shape || !validUnityR3Source(sourceStart,sourceFrames,channels,*shape) ||
        output.empty() || output.size() % channels != 0 || output.size() / channels > shape->pageFrames ||
        first > sourceFrames || output.size() / channels > sourceFrames-first)
        throw std::invalid_argument("invalid reversed R3 page");
    const std::uint64_t historyFrames = shape->historyFrames;
    const std::uint64_t cropAlignment = shape->cropAlignment;
    const auto count = static_cast<std::uint64_t>(output.size() / channels);
    const auto forwardBegin = sourceFrames-first-count;
    const auto forwardEnd = forwardBegin+count;
    // Offline R3 fixes its hop and resets every phase at unity. Starting
    // on the original input grid and retaining both analysis/synthesis
    // halos reproduces the original PCM, including its true window edges.
    const auto cropBegin = (forwardBegin > historyFrames ? forwardBegin-historyFrames : 0) /
                           cropAlignment * cropAlignment;
    const auto cropEnd = std::min(sourceFrames,
        (forwardEnd+historyFrames+cropAlignment-1)/cropAlignment*cropAlignment);
    WarpRenderPlan plan;
    plan.mode = mode;
    plan.outputRate = rate;
    if (mode == WarpMode::Tones) plan.grainSeconds = kArrangementTonesGrainSeconds;
    plan.sourceFrames = cropEnd-cropBegin;
    plan.anchors = {{0,0},{plan.sourceFrames,plan.sourceFrames}};
    std::vector<float> raw(static_cast<std::size_t>(plan.sourceFrames)*channels);
    reader.read(reader.context,sourceStart+cropBegin,raw.data(),static_cast<std::uint32_t>(plan.sourceFrames));
    const auto wantedBegin = forwardBegin-cropBegin;
    const auto wantedEnd = forwardEnd-cropBegin;
    // Preserve the full final drain for any crop that touches the true End.
    const auto stopAfter = cropEnd < sourceFrames ? std::optional{wantedEnd} : std::nullopt;
    try {
        renderR3(plan,rate,channels,[&](std::uint64_t position,float* pcm,std::uint32_t frames) {
            std::copy_n(raw.data()+position*channels,static_cast<std::size_t>(frames)*channels,pcm);
        },[&](std::uint64_t position,const float* pcm,std::uint32_t frames) {
            const auto begin = std::max(position,wantedBegin);
            const auto end = std::min(position+frames,wantedEnd);
            for (auto frame = begin; frame < end; ++frame)
                std::copy_n(pcm+(frame-position)*channels,channels,output.data()+(wantedEnd-1-frame)*channels);
        },{},stopAfter);
    } catch (const Failure& failure) {
        throw std::runtime_error(failure.text);
    }
}

namespace {
constexpr std::uint64_t affineReverseSourceBudget = 8192;
constexpr std::uint64_t reverseTerminalFourFiveSourceBudget = 12288;

std::uint64_t affineReversePrefixLimit(std::uint64_t sourceFrames,std::uint64_t outputFrames) noexcept {
    if (sourceFrames%4 == 0 && outputFrames == sourceFrames/4*5)
        // The pinned R3 schedule emits 757 and 5,100 compensated
        // frames from the first two nonfinal 4,096-frame input blocks.
        return 5857;
    if (sourceFrames%5 == 0 && outputFrames == sourceFrames/5*7)
        // The widened 6:5 and 7:5 prefixes require the nearest R3 output hop.
        return std::fegetround() == FE_TONEAREST ? 6622 : 2048;
    if (sourceFrames%5 == 0 && outputFrames == sourceFrames/5*6)
        // The two input blocks emit 512 and 4,864.
        return std::fegetround() == FE_TONEAREST ? 5376 : 2048;
    if (sourceFrames%5 == 0 && outputFrames == sourceFrames/5*4)
        // The two input blocks emit no startup PCM and then 3,081.
        return 3081;
    return 0;
}
}

bool canRenderReversedAffineR3Prefix(const WarpRenderPlan& plan,std::uint32_t sourceRate,
                                     std::uint16_t channels,std::uint64_t first,std::uint64_t count) noexcept {
    if ((sourceRate != 44100 && sourceRate != 48000) || plan.outputRate != sourceRate ||
        channels != 2 || (plan.mode != WarpMode::Complex && plan.mode != WarpMode::ComplexPro) ||
        plan.transposeSemis != 0 || plan.formantScale != 1 || plan.sourceFrames <= affineReverseSourceBudget ||
        plan.sourceFrames > maxFrames ||
        plan.sourceStart > std::numeric_limits<std::uint64_t>::max()-plan.sourceFrames ||
        plan.anchors.size() != 2 || plan.anchors.front() != WarpAnchor{0,0} ||
        plan.anchors.back().sourceFrame != plan.sourceFrames) return false;
    const auto end = plan.anchors.back().outputFrame;
    return end <= maxFrames && first < end && count > 0 && count <= end-first &&
        end-first <= affineReversePrefixLimit(plan.sourceFrames,end);
}

namespace {
bool renderReversedAffinePrefix(const WarpRenderPlan& plan,const WarpPcmReader& reader,
                                std::uint32_t sourceRate,std::uint16_t channels,
                                std::uint64_t first,std::span<float> output,
                                std::uint64_t sourceBudget) {
    const auto count = output.size()/channels;
    const auto forwardEnd = plan.anchors.back().outputFrame-first;
    const auto forwardBegin = forwardEnd-count;
    std::vector<float> candidate(output.size());
    std::uint64_t received = 0;
    try {
        renderR3(plan,sourceRate,channels,[&](std::uint64_t address,float* pcm,std::uint32_t frames) {
            const auto local = address-plan.sourceStart;
            if (local > sourceBudget || frames > sourceBudget-local)
                throw Failure{WarpError::Process,"the reverse prefix exceeded its source budget"};
            reader.read(reader.context,address,pcm,frames);
        },[&](std::uint64_t firstFrame,const float* pcm,std::uint32_t frames) {
            const auto from = std::max(firstFrame,forwardBegin);
            const auto to = std::min(firstFrame+frames,forwardEnd);
            for (auto frame = from; frame < to; ++frame) {
                std::copy_n(pcm+(frame-firstFrame)*channels,channels,
                            candidate.data()+(forwardEnd-1-frame)*channels);
                ++received;
            }
        },{},forwardEnd,true);
    } catch (const Failure&) {
        return false;
    }
    if (received != count) return false;
    std::copy(candidate.begin(),candidate.end(),output.begin());
    return true;
}
}

bool renderReversedAffineR3Prefix(const WarpRenderPlan& plan,const WarpPcmReader& reader,
                                  std::uint32_t sourceRate,std::uint16_t channels,
                                  std::uint64_t first,std::span<float> output) {
    return !onAudioThread && reader.read && channels==2 && output.size()%channels==0 &&
        canRenderReversedAffineR3Prefix(plan,sourceRate,channels,first,output.size()/channels) &&
        renderReversedAffinePrefix(plan,reader,sourceRate,channels,first,output,affineReverseSourceBudget);
}

const char* warpModeName(WarpMode mode)noexcept {
    switch(mode) {
        case WarpMode::Beats:return "beats";
        case WarpMode::Tones:return "tones";
        case WarpMode::Texture:return "texture";
        case WarpMode::RePitch:return "re-pitch";
        case WarpMode::Complex:return "complex";
        case WarpMode::ComplexPro:return "complexPro";
        default:return nullptr;
    }
}
std::optional<WarpMode> parseWarpMode(std::string_view name)noexcept {
    for(const auto mode:{WarpMode::Beats,WarpMode::Tones,WarpMode::Texture,WarpMode::RePitch,WarpMode::Complex,WarpMode::ComplexPro})
        if(name==warpModeName(mode))return mode;
    return std::nullopt;
}
double pitchedSampleRate(double sampleRate,double semitones)noexcept {
    if (!(sampleRate>0.) || !(std::abs(semitones)<=48.)) return 0.;
    if (semitones==0.) return sampleRate;
    return std::max(1.,std::round(sampleRate*std::exp2(semitones/12)));
}

PreparedWarp::PreparedWarp(std::filesystem::path directory,std::uint32_t sampleRate,std::uint16_t channelCount,std::uint64_t frameCount)
    :file(directory/"prepared.wav"),rate(sampleRate),channels(channelCount),frames(frameCount),directory_(std::move(directory)){}
PreparedWarp::PreparedWarp(std::filesystem::path path,std::uint32_t sampleRate,std::uint16_t channelCount,std::uint64_t frameCount,
                           CachedFile)
    :file(std::move(path)),rate(sampleRate),channels(channelCount),frames(frameCount){}
PreparedWarp::~PreparedWarp() {
    if(cache_) {
        try { cache_->release(file); } catch (...) {}
        return;
    }
    if (!directory_.empty()) {
        std::error_code error;std::filesystem::remove_all(directory_,error);
    }
}
namespace {
WarpResult prepareWarpWithTiming(const WarpRenderPlan& plan,std::stop_token stop,
                               std::optional<WarpInputChannel> selectedChannel = {},
                               std::optional<media::FileRevision> expectedSource = {},
                               DecodeCache* cache = nullptr,const WarpTimingAnalysis* timing = nullptr) {
    WarpResult result;
    if(onAudioThread){result.error=WarpError::Realtime;return result;}
    try {
        cancelled(stop);

        Decoded decoded(plan.source,stop,cache);std::shared_ptr<PreparedWarp> converted;
        std::optional<media::FileRevision> parsed;
        const bool direct = expectedSource && decoded.file==plan.source;
        auto reader = direct ? std::make_unique<WavReader>(decoded.file,parsed) :
            std::make_unique<WavReader>(decoded.file);
        if (direct && parsed!=expectedSource) throw Failure{WarpError::Io,"the opened Warp source differs from the hashed source"};
        const auto* original = reader.get();
        std::unique_ptr<WavReader> retainedOriginal;
        validate(plan,*reader);
        auto working=plan;
        if(working.mode==WarpMode::Beats && working.transients.empty()) {
            if(timing) {
                working.transients=warpOnsetsInWindow(*timing,reader->sampleRate(),working.sourceStart,working.sourceFrames);
                cancelled(stop);
            } else {
                // Detect on the file grid to avoid shifting attacks with the
                // pre-ringing of the native renderer's resampling stage.
                auto detected=detectTransients(*reader,working.sourceStart,working.sourceFrames,50,stop);
                cancelled(stop);if(!detected)throw Failure{WarpError::Process,"cannot read the source onset map"};
                working.transients=std::move(detected.frames);
            }
            // A known empty map still supplies the slice origin and does not
            // trigger a second analysis after sample-rate conversion.
            if(working.transients.empty() || working.transients.front()!=0)working.transients.insert(working.transients.begin(),0);
        }
        if((plan.mode==WarpMode::Beats || plan.mode==WarpMode::Texture) && reader->sampleRate()!=plan.outputRate) {
            const long double frames=static_cast<long double>(plan.sourceFrames)*plan.outputRate/reader->sampleRate();
            if(frames<0.5L || frames>maxFrames)throw Failure{WarpError::InvalidPlan,"native warp source conversion is outside supported duration"};
            const auto convertedFrames=static_cast<std::uint64_t>(std::llround(frames));auto conversion=plan;
            conversion.mode=WarpMode::RePitch;conversion.transposeSemis=0;conversion.anchors={{0,0},{plan.sourceFrames,convertedFrames}};
            converted=stage(conversion,reader->channels());
            {WavWriter writer(converted->file,converted->rate,converted->channels,WavFormat::Float32);renderRePitch(conversion,*reader,writer,stop);writer.close();}
            auto sourceFrame=[&](std::uint64_t frame){return static_cast<std::uint64_t>(std::llround(static_cast<long double>(frame)*plan.outputRate/reader->sampleRate()));};
            for(auto& anchor:working.anchors)anchor.sourceFrame=sourceFrame(anchor.sourceFrame);
            for(auto& onset:working.transients)onset=sourceFrame(onset);
            working.transients.erase(std::remove_if(working.transients.begin(),working.transients.end(),[&](auto frame){return frame>=convertedFrames;}),working.transients.end());
            working.sourceStart=0;working.sourceFrames=convertedFrames;
            if (parsed) retainedOriginal=std::move(reader);
            reader=std::make_unique<WavReader>(converted->file);validate(working,*reader);
        }
        auto prepared=stage(working,reader->channels());
        {
            WavWriter writer(prepared->file,prepared->rate,prepared->channels,WavFormat::Float32);
            switch(working.mode) {
                case WarpMode::Beats:renderBeats(working,*reader,writer,stop);break;
                case WarpMode::Texture:renderTexture(working,*reader,writer,stop);break;
                case WarpMode::RePitch:renderRePitch(working,*reader,writer,stop);break;
                case WarpMode::Tones:
                case WarpMode::Complex:
                case WarpMode::ComplexPro:renderR3(working,*reader,writer,stop,selectedChannel);break;
                default:throw Failure{WarpError::UnsupportedMode,"unknown warp mode"};
            }
            cancelled(stop);writer.close();
        }
        if (parsed) {
            std::error_code error;
            if (original->revision(error)!=parsed) throw Failure{WarpError::Io,"the opened Warp source changed during rendering"};
        }
        result.prepared=std::move(prepared);
    } catch(const Failure& failure){result.error=failure.code;result.detail=failure.text;}
      catch(const DecodeError& failure) {
          result.error = failure.problem() == DecodeProblem::Cancelled ? WarpError::Cancelled : WarpError::Io;
          result.detail = failure.what();
      }
      catch(const std::exception& failure){result.error=WarpError::Io;result.detail=failure.what();}
    return result;
}

media::FileRevision warpSourceRevision(const fs::path& source) {
    std::error_code error;
    auto revision = media::readFileRevision(source,error);
    if (!revision) {
        // Warp also accepts symlinked media. The native revision query
        // deliberately refuses a final symlink.
        const auto resolved = fs::canonical(source,error);
        if (!error) revision = media::readFileRevision(resolved,error);
    }
    if (!revision) throw std::runtime_error("cannot identify the current Warp source revision");
    return *revision;
}
std::vector<std::uint8_t> warpRecipe(const WarpRenderPlan& plan,std::optional<WarpInputChannel> selectedChannel) {
    nlohmann::json anchors = nlohmann::json::array();
    for (const auto& anchor : plan.anchors) anchors.push_back({anchor.sourceFrame, anchor.outputFrame});
    // Change the recipe version when the generated PCM can change.
    auto recipe = nlohmann::json::array({
        "adi-warp-v1", plan.sourceStart, plan.sourceFrames, plan.outputRate, plan.mode,
        plan.transposeSemis, plan.formantScale, plan.grainSeconds, plan.fluctuation,
        plan.transientEnvelope, plan.transientLoop, plan.seed, plan.transients, std::move(anchors)
    });
    // Original inputs keep their existing recipe and persistent cache keys.
    if (selectedChannel) recipe.push_back(static_cast<std::uint8_t>(*selectedChannel));
    return nlohmann::json::to_cbor(recipe);
}

media::HashResult requestRecipeHash(const std::vector<std::uint8_t>& recipe,
                                    const std::optional<WarpTimingSettings>& settings) {
    if (!settings) return media::blake3Bytes(std::as_bytes(std::span(recipe)));
    const auto configuration = nlohmann::json::to_cbor(nlohmann::json::array({
        settings->numerator, settings->denominator, settings->sensitivity, settings->quarterBpm.value_or(0)
    }));
    auto keyed = recipe;
    keyed.insert(keyed.end(), configuration.begin(), configuration.end());
    return media::blake3Bytes(std::as_bytes(std::span(keyed)));
}

void appendTimingRecipe(std::vector<std::uint8_t>& recipe, const WarpTimingAnalysis& timing, std::stop_token stop) {
    constexpr std::string_view tag = "adi-beats-awtm-v1";
    recipe.reserve(recipe.size() + tag.size() + timing.onsets.size() * sizeof(std::uint64_t));
    recipe.insert(recipe.end(), tag.begin(), tag.end());
    // Beats uses positions only. Encoding the canonical clock explicitly
    // keeps this recipe portable and separates even a known empty AWTM map
    // from a legacy detection made by the renderer.
    for (const auto& onset : timing.onsets) {
        cancelled(stop);
        for (unsigned shift = 0; shift < 64; shift += 8)
            recipe.push_back(static_cast<std::uint8_t>(onset.analysisFrame >> shift));
    }
}
}

WarpResult prepareWarp(const WarpRenderPlan& plan,std::stop_token stop) {
    return prepareWarpWithTiming(plan, stop);
}

struct WarpRenderCache::Worker {
    explicit Worker(DecodeCache& cache,media::AnalysisCache* analysis = nullptr)
        : cache_(cache), analysis_(analysis), worker_([this](std::stop_token stop) { work(stop); }) {}

    std::shared_ptr<const WarpTask> request(WarpRenderPlan plan,std::optional<WarpInputChannel> selectedChannel,
                                           std::optional<WarpTimingSettings> settings = {}) {
        if (!analysis_ || plan.mode != WarpMode::Beats || !plan.transients.empty()) settings.reset();
        auto recipe = warpRecipe(plan,selectedChannel);
        const auto revision = warpSourceRevision(plan.source);
        const auto recipeHash = requestRecipeHash(recipe, settings);
        if (!recipeHash) throw std::runtime_error("cannot hash the Warp recipe");
        const auto key = std::pair{plan.source, recipeHash.hex};

        std::unique_lock lock(mutex_);
        if (++requests_ == 64) {
            requests_ = 0;
            std::erase_if(recent_, [](const auto& entry) { return entry.second.task.expired(); });
        }
        auto& recent = recent_[key];
        if (recent.revision == revision) {
            if (const auto task = recent.task.lock()) {
                const bool stopping = active_ && active_->cancelling && active_->task.lock() == task;
                const auto result = task->result();
                if (!stopping && (!settings || !task->timingLookupStarted_) && (!result || *result)) return task;
            }
        }
        std::erase_if(queue_, [](const Queued& entry) { return entry.task.use_count() == 1; });
        auto task = std::make_shared<WarpTask>();
        queue_.push_back({std::move(plan), std::move(recipe), revision, selectedChannel, task, settings});
        recent = {revision, task};
        std::stop_source abandoned(std::nostopstate);
        if (active_ && !active_->cancelling && active_->task.use_count() == 1) {
            active_->cancelling = true;
            abandoned = active_->stop;
        }
        lock.unlock();
        // The stopping state is visible to new requests before a stop
        // callback can run. Avoid running another component under the mutex.
        (void)abandoned.request_stop();
        wake_.notify_one();
        return task;
    }

private:
    struct Recent {
        std::optional<media::FileRevision> revision;
        std::weak_ptr<WarpTask> task;
    };
    struct Queued {
        WarpRenderPlan plan;
        std::vector<std::uint8_t> recipe;
        media::FileRevision revision;
        std::optional<WarpInputChannel> selectedChannel;
        std::shared_ptr<WarpTask> task;
        std::optional<WarpTimingSettings> settings;
    };
    struct Active {
        std::weak_ptr<WarpTask> task;
        std::stop_source stop;
        bool cancelling = false;
    };

    std::shared_ptr<const PreparedWarp> pinLocked(const std::string& key, const WarpRenderPlan& plan,
                                                  std::optional<std::uint16_t> channels = {}) {
        const auto target = cache_.fileFor(key);
        std::error_code error;
        if (!fs::is_regular_file(fs::symlink_status(target, error))) return {};
        WavReader reader(target);
        if (reader.sampleRate() != plan.outputRate || reader.frames() != plan.anchors.back().outputFrame ||
            reader.channels() < 1 || reader.channels() > 64 || (channels && reader.channels() != *channels)) return {};
        auto& item = cache_.items_[key];
        item.bytes = fs::file_size(target);
        item.lastUse = cache_.stamp();
        cache_.evict(0, key);
        cache_.saveIndex();
        // Allocate the lease before pinning. None of its destructor paths
        // run under the cache lock.
        auto pinned = std::shared_ptr<PreparedWarp>(new PreparedWarp(
            target, reader.sampleRate(), reader.channels(), reader.frames(), PreparedWarp::CachedFile{}));
        ++item.pins;
        pinned->cache_ = &cache_;
        return pinned;
    }

    WarpResult render(Queued& job, std::stop_token stop) {
        auto& plan = job.plan;
        cancelled(stop);
        if (warpSourceRevision(plan.source) != job.revision) throw std::runtime_error("Warp source changed before rendering");
        const auto hash = media::blake3File(plan.source,job.revision,stop);
        cancelled(stop);
        if (!hash || warpSourceRevision(plan.source) != job.revision) throw std::runtime_error("cannot hash the current Warp source");
        job.recipe.insert(job.recipe.end(), hash.hex.begin(), hash.hex.end());
        std::optional<WarpTimingAnalysis> timing;
        if (job.settings) {
            {
                std::lock_guard lock(mutex_);
                job.task->timingLookupStarted_ = true;
            }
            try {
                timing = readWarpTimingByHash(*analysis_, hash.hex, *job.settings, stop);
            } catch (const std::exception&) {
                // A derived-cache problem leaves the legacy render usable.
            }
            cancelled(stop);
            if (timing) appendTimingRecipe(job.recipe, *timing, stop);
            if (warpSourceRevision(plan.source) != job.revision)
                throw std::runtime_error("Warp source changed during timing lookup");
        }
        const auto key = media::blake3Bytes(std::as_bytes(std::span(job.recipe)));
        if (!key) throw std::runtime_error("cannot hash the current Warp render key");
        if (!plan.anchors.empty()) {
            try {
                std::lock_guard lock(cache_.mutex_);
                if (auto complete = pinLocked(key.hex, plan)) return {WarpError::None, {}, std::move(complete)};
            } catch (const std::exception&) {
                // A cache miss or unreadable entry can still play from the
                // current render's private prepared file.
            }
        }

        auto result = prepareWarpWithTiming(plan,stop,job.selectedChannel,job.revision,&cache_,
                                            timing ? &*timing : nullptr);
        if (!result) return result;
        const auto after = media::blake3File(plan.source,job.revision,stop);
        cancelled(stop);
        if (!after || after.hex != hash.hex || warpSourceRevision(plan.source) != job.revision)
            throw std::runtime_error("Warp source changed during rendering");
        try {
            std::shared_ptr<const PreparedWarp> complete;
            {
                std::lock_guard lock(cache_.mutex_);
                cache_.admitSpace(fs::file_size(result.prepared->file), key.hex);
                const auto published = media::publishFile(result.prepared->file, cache_.fileFor(key.hex));
                if (published.status == media::PublishStatus::published || published.status == media::PublishStatus::exists)
                    complete = pinLocked(key.hex, plan, result.prepared->channels);
                if (published.status == media::PublishStatus::published && !complete)
                    return {WarpError::Io, "published Warp render could not be opened", {}};
            }
            if (complete) result.prepared = std::move(complete);
        } catch (const std::exception&) {
            // The existing private result remains useful if publication
            // could not proceed, for example when the cache is full.
            std::error_code error;
            if (!fs::is_regular_file(result.prepared->file, error))
                return {WarpError::Io, "published Warp render could not be retained", {}};
        }
        return result;
    }

    void work(std::stop_token stop) {
        for (;;) {
            Queued job;
            std::stop_source renderStop(std::nostopstate);
            {
                std::unique_lock lock(mutex_);
                if (!wake_.wait(lock, stop, [&] { return !queue_.empty(); }) || stop.stop_requested()) return;
                if (queue_.front().task.use_count() == 1) {
                    // Destroy the unclaimed task under the request mutex so a
                    // new request cannot inherit a job the worker will skip.
                    queue_.pop_front();
                    continue;
                }
                job = std::move(queue_.front());
                queue_.pop_front();
                active_.emplace(Active{job.task, std::stop_source{}});
                renderStop = active_->stop;
            }
            const std::stop_callback stopWithWorker(stop,[&renderStop] { (void)renderStop.request_stop(); });
            WarpResult result;
            try { result = render(job, renderStop.get_token()); }
            catch (const Failure& failure) { result = {failure.code, failure.text, {}}; }
            catch (const std::exception& failure) { result = {WarpError::Io, failure.what(), {}}; }
            auto complete = std::make_shared<const WarpResult>(std::move(result));
            {
                const std::lock_guard lock(mutex_);
                job.task->result_ = std::move(complete);
                job.task->ready_.store(true, std::memory_order_release);
                active_.reset();
            }
        }
    }

    DecodeCache& cache_;
    media::AnalysisCache* analysis_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::deque<Queued> queue_;
    std::optional<Active> active_;
    std::map<std::pair<fs::path, std::string>, Recent> recent_;
    unsigned requests_ = 0;
    std::jthread worker_;
};

struct ReverseTerminalTask::State {
    State(std::uint64_t id,const ReverseTerminalRequest& input) : owner(id), request(input) {}
    const std::uint64_t owner;
    const ReverseTerminalRequest request;
    std::stop_source stop;
    std::optional<ReverseTerminalPcm> pcm;
    std::atomic<bool> complete{false};
};

ReverseTerminalTask::ReverseTerminalTask(std::shared_ptr<State> state) : state_(std::move(state)) {}
ReverseTerminalTask::~ReverseTerminalTask() { (void)state_->stop.request_stop(); }
const ReverseTerminalPcm* ReverseTerminalTask::result() const noexcept {
    if (!state_->complete.load(std::memory_order_acquire) || state_->stop.stop_requested() || !state_->pcm)
        return nullptr;
    return &*state_->pcm;
}

struct WarpRenderCache::ReverseTerminalWorker {
    using State = ReverseTerminalTask::State;

    std::shared_ptr<const ReverseTerminalTask> request(std::uint64_t owner,const ReverseTerminalRequest& input) {
        auto state = std::make_shared<State>(owner,input);
        auto task = std::shared_ptr<const ReverseTerminalTask>(new ReverseTerminalTask(state));
        {
            const std::lock_guard lock(mutex_);
            if ((active_ && active_->owner != owner) || (pending_ && pending_->owner != owner)) return {};
            // This stop source does not register callbacks. Replacing a
            // draft never executes or waits for its codec on this thread.
            if (active_) (void)active_->stop.request_stop();
            if (pending_) (void)pending_->stop.request_stop();
            pending_ = std::move(state);
        }
        wake_.notify_one();
        return task;
    }

private:
    static std::optional<ReverseTerminalPcm> render(const State& state) {
        if (state.stop.stop_requested()) return {};
        const auto& input = state.request;
        const auto& span = input.span;
        if (!exactReverseTerminal(span,input.selectedChannel)) return {};
        std::optional<media::FileRevision> parsed;
        WavReader reader(input.source,parsed);
        if (parsed != input.revision || reader.sampleRate() != 96000 ||
            reader.channels() != 2 || reader.frames() < span.sourceStart+span.sourceFrames) return {};
        struct Read {
            WavReader& reader;
            const media::FileRevision& revision;
            std::optional<WarpInputChannel> selectedChannel;
        } read{reader,input.revision,input.selectedChannel};
        const WarpPcmReader source{&read,[](void* context,std::uint64_t first,float* pcm,std::uint32_t frames) {
            auto& inputRead = *static_cast<Read*>(context);
            std::error_code error;
            if (inputRead.reader.revision(error) != inputRead.revision) throw std::runtime_error("stale Warp terminal source");
            inputRead.reader.seek(first);
            if (inputRead.reader.read(pcm,frames) != frames || inputRead.reader.revision(error) != inputRead.revision)
                throw std::runtime_error("changed Warp terminal source");
            if (inputRead.selectedChannel) selectStereoWarpInput(pcm,frames,*inputRead.selectedChannel);
        }};
        ReverseTerminalPcm pcm{};
        const std::span output{pcm.data(),static_cast<std::size_t>(span.frames)*2};
        if (span.outputFrames==span.sourceFrames) {
            renderReversedUnityR3Page(source,span.sourceStart,span.sourceFrames,96000,span.mode,2,span.first,output);
        } else {
            WarpRenderPlan plan;
            plan.sourceStart=span.sourceStart;
            plan.sourceFrames=span.sourceFrames;
            plan.outputRate=96000;
            plan.mode=span.mode;
            plan.anchors={{0,0},{span.sourceFrames,span.outputFrames}};
            const auto budget=span.sourceFrames%5==0 && span.outputFrames==span.sourceFrames/5*4
                ? reverseTerminalFourFiveSourceBudget : affineReverseSourceBudget;
            if (!renderReversedAffinePrefix(plan,source,96000,2,span.first,output,budget)) return {};
        }
        std::error_code error;
        if (state.stop.stop_requested() || reader.revision(error) != input.revision ||
            media::readFileRevision(input.source,error) != input.revision ||
            reader.revision(error) != input.revision) return {};
        return pcm;
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::shared_ptr<State> job;
            {
                std::unique_lock lock(mutex_);
                if (!wake_.wait(lock,stop,[this] { return pending_ != nullptr; }) || stop.stop_requested()) return;
                active_ = std::exchange(pending_,{});
                job = active_;
            }
            std::optional<ReverseTerminalPcm> result;
            try { result = render(*job); }
            catch (const std::exception&) {}
            {
                const std::lock_guard lock(mutex_);
                if (!stop.stop_requested() && !job->stop.stop_requested()) {
                    job->pcm = std::move(result);
                    job->complete.store(true,std::memory_order_release);
                }
                active_.reset();
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::shared_ptr<State> active_, pending_;
    std::jthread worker_{[this](std::stop_token stop) { run(stop); }};
};

std::shared_ptr<const ReverseTerminalTask> WarpRenderCache::requestReverseTerminal(
    std::uint64_t owner,const ReverseTerminalRequest& input) noexcept {
    if (onAudioThread || !owner || !exactReverseTerminal(input.span,input.selectedChannel)) return {};
    try {
        static ReverseTerminalWorker worker;
        return worker.request(owner,input);
    } catch (const std::exception&) { return {}; }
}

WarpRenderCache::WarpRenderCache(DecodeCache& cache) : worker_(std::make_unique<Worker>(cache)) {}
WarpRenderCache::WarpRenderCache(DecodeCache& cache,media::AnalysisCache& analysis)
    : worker_(std::make_unique<Worker>(cache,&analysis)) {}
WarpRenderCache::~WarpRenderCache() = default;

std::shared_ptr<const WarpTask> WarpRenderCache::request(
    WarpRenderPlan plan,std::optional<WarpInputChannel> selectedChannel) {
    if (onAudioThread) return {};
    return worker_->request(std::move(plan),selectedChannel);
}
std::shared_ptr<const WarpTask> WarpRenderCache::request(WarpRenderPlan plan,WarpTimingSettings settings) {
    if (onAudioThread) return {};
    return worker_->request(std::move(plan),std::nullopt,settings);
}

std::shared_ptr<const WarpResult> WarpTask::result() const noexcept {
    if (!ready_.load(std::memory_order_acquire)) return {};
    return result_;
}
namespace {
WarpRenderCache& defaultWarpRenderCache() {
    // Both dependencies outlive the worker during process shutdown.
    static WarpRenderCache cache(defaultDecodeCache(), media::defaultAnalysisCache());
    return cache;
}
}
std::shared_ptr<const WarpTask> requestWarp(WarpRenderPlan plan) {
    return requestWarp(std::move(plan),std::nullopt);
}
std::shared_ptr<const WarpTask> requestWarp(WarpRenderPlan plan,std::optional<WarpInputChannel> selectedChannel) {
    if (onAudioThread) return {};
    return defaultWarpRenderCache().request(std::move(plan),selectedChannel);
}
std::shared_ptr<const WarpTask> requestWarp(WarpRenderPlan plan, WarpTimingSettings settings) {
    if (onAudioThread) return {};
    return defaultWarpRenderCache().request(std::move(plan),settings);
}
} // namespace adi::audio
