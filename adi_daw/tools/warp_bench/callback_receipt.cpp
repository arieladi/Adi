// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/io_audit.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/project_document.hpp"
#include "juce/device_core.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using Clock=std::chrono::steady_clock;
using Seconds=std::chrono::duration<double>;
using Micros=std::chrono::duration<double,std::micro>;
constexpr std::uint32_t sampleRate=48000;

struct Options {
    std::filesystem::path project;
    std::string mode,caseId,source,hostVersion;
    std::int32_t blockFrames=512;
    std::int64_t quarters=16,repeat=1;
    std::optional<std::int64_t> expectedFrames,markerFrame;
    float markerLevel=.75F;
    bool smoke=false,header=true,waitForWarp=false,primeStartPages=false;
};

void require(bool condition,std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

template<class Number> Number number(std::string_view input,std::string_view option) {
    Number parsed{};
    const auto end=input.data()+input.size();
    const auto result=std::from_chars(input.data(),end,parsed);
    require(result.ec==std::errc{} && result.ptr==end,option);
    return parsed;
}

template<class Char>
Options parse(int argc,Char** argv) {
    require(argc>=5,"usage: adi_warp_callback_receipt PROJECT MODE CASE SOURCE [--block N] [--quarters N] [--expected-frames N] [--repeat N] [--host-version SHA] [--marker-frame N] [--marker-level X] [--data-only] [--smoke] [--wait-for-warp] [--prime-start-pages]");
    const auto argument=[&](int position) { return adi::media::pathUtf8(std::filesystem::path(argv[position])); };
    Options result;
    result.project=std::filesystem::path(argv[1]);
    result.mode=argument(2);
    result.caseId=argument(3);
    result.source=argument(4);
    result.hostVersion=ADI_VERSION_STRING;
    for (int index=5;index<argc;++index) {
        const auto option=argument(index);
        const auto value=[&] {
            require(index+1<argc,option);
            return argument(++index);
        };
        if (option=="--block") result.blockFrames=number<std::int32_t>(value(),option);
        else if (option=="--quarters") result.quarters=number<std::int64_t>(value(),option);
        else if (option=="--expected-frames") result.expectedFrames=number<std::int64_t>(value(),option);
        else if (option=="--repeat") result.repeat=number<std::int64_t>(value(),option);
        else if (option=="--host-version") result.hostVersion=value();
        else if (option=="--marker-frame") result.markerFrame=number<std::int64_t>(value(),option);
        else if (option=="--marker-level") result.markerLevel=number<float>(value(),option);
        else if (option=="--data-only") result.header=false;
        else if (option=="--smoke") result.smoke=true;
        else if (option=="--wait-for-warp") result.waitForWarp=true;
        else if (option=="--prime-start-pages") result.primeStartPages=true;
        else throw std::runtime_error("unknown option "+option);
    }
    require(result.blockFrames>=1 && result.blockFrames<=4096, "device grant must be 1 to 4096 frames");
    require(result.quarters>=1 && result.quarters<=256 && result.repeat>=1,"quarters or repeat outside the supported range");
    require(!result.markerFrame || *result.markerFrame>=0,"dry marker must be on the nonnegative logical clock");
    require(std::isfinite(result.markerLevel) && std::abs(result.markerLevel)>=.01F,"dry marker level must be a finite nonzero calibration pulse");
    return result;
}

std::optional<double> processSeconds() noexcept {
#if defined(_WIN32)
    FILETIME created{},exited{},kernel{},user{};
    if (!GetProcessTimes(GetCurrentProcess(),&created,&exited,&kernel,&user)) return {};
    const auto units=[](FILETIME stamp) {
        return (static_cast<std::uint64_t>(stamp.dwHighDateTime)<<32) | stamp.dwLowDateTime;
    };
    return static_cast<double>(units(kernel)+units(user))*1.e-7;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF,&usage)!=0) return {};
    return static_cast<double>(usage.ru_utime.tv_sec)+static_cast<double>(usage.ru_stime.tv_sec)+
        (static_cast<double>(usage.ru_utime.tv_usec)+static_cast<double>(usage.ru_stime.tv_usec))*1.e-6;
#endif
}

constexpr std::string_view systemName() noexcept {
#if defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "macOS";
#elif defined(__linux__)
    return "Linux";
#else
    return "unknown";
#endif
}

constexpr std::string_view buildName() noexcept {
#if defined(NDEBUG)
    return "optimized-assertions-off";
#else
    return "assertions-enabled";
#endif
}

void csvText(std::string_view value) {
    std::cout << '"';
    for (const auto character:value) {
        std::cout << character;
        if (character=='"') std::cout << '"';
    }
    std::cout << '"';
}

template<class Number> void optionalField(std::optional<Number> value) {
    if (value) std::cout << *value;
}

struct Receipt {
    std::int64_t musicalFrames=0,processedFrames=0,startupCallbacks=0,rollingCallbacks=0;
    std::int64_t processingOverBudget=0,wakeOverBudget=0,deviceRefusals=0;
    std::int32_t graphDelay=0;
    std::uint32_t underruns=0,readErrors=0;
    std::optional<std::int64_t> firstNonzero,markerObserved;
    std::optional<double> workingCpu,wholeProcessCpu,startupMilliseconds,warpPreparationMilliseconds,pagePreparationMilliseconds;
    std::array<std::optional<double>,3> quantiles;
    double peak=0;
    std::string savedModes;
};

double waitForWarp(adi::engine::ClipPlayback& clips) {
    const auto start=Clock::now();
    std::mutex mutex;
    std::condition_variable_any wake;
    std::stop_source timeout;
    std::jthread timer([&](std::stop_token finished) {
        std::unique_lock lock(mutex);
        wake.wait_for(lock,finished,std::chrono::seconds(30),[]{return false;});
        if (!finished.stop_requested()) timeout.request_stop();
    });
    const bool ready=clips.waitForWarp(timeout.get_token());
    timer.request_stop();
    if (!ready) {
        for (const auto& problem:clips.decodeProblems()) std::cerr << problem << '\n';
        require(!timeout.stop_requested(),"saved comparison Warp preparation timed out");
        require(ready,"saved comparison Warp preparation failed");
    }
    return Micros(Clock::now()-start).count()/1000.;
}

Receipt run(const Options& options) {
    using namespace adi;
    using namespace adi::engine;
    std::string error;
    auto project=ui::ProjectDocument::open(options.project,false,{},error);
    require(static_cast<bool>(project),error.empty()?"cannot open the saved comparison project":error);
    auto& session=project->session();
    device::DeviceCore driver;
    const auto format=driver.open(*project,sampleRate,options.blockFrames,options.blockFrames);
    require(format.opened,format.error ? format.error : "virtual device did not prepare the saved project");
    struct Close { device::DeviceCore& driver; ~Close(){driver.close();} } close{driver};
    require(session.graph().currentGraph()!=nullptr && session.clips()!=nullptr,"no prepared render graph or clip reader");
    require(session.clips()->fatalProblems().empty(),"saved clip source failed preparation");
    require(session.transport().position()==0 && !session.transport().playing() && !session.transport().looping(),
        "comparison requires a stopped, nonlooping saved Arrangement at sample zero");

    Receipt result;
    if (options.waitForWarp) result.warpPreparationMilliseconds=waitForWarp(*session.clips());
    if (options.primeStartPages) {
        // The virtual driver is stopped and has no callback yet. Prime its
        // first real rolling request without advancing the live transport.
        auto first=session.transport();
        first.play();
        const auto start=Clock::now();
        const bool ready=session.clips()->primeAt(first,std::chrono::seconds(10));
        if (!ready) {
            for (const auto& problem:session.clips()->decodeProblems()) std::cerr << problem << '\n';
            require(ready,"could not prime the saved comparison's initial callback pages");
        }
        result.pagePreparationMilliseconds=Micros(Clock::now()-start).count()/1000.;
    }
    const auto tempo=TempoMap::fromRows(session.model().tempo);
    const WarpArrangementClock clock(tempo,sampleRate);
    const auto endTick=options.quarters*textproj::kPPQ;
    result.musicalFrames=clock.exactSampleAtTick(endTick).value_or(std::llround(clock.frameAtTick(static_cast<double>(endTick))));
    require(result.musicalFrames>0 && result.musicalFrames<=sampleRate*240,"the comparison span must be at most four minutes");
    require(!options.expectedFrames || *options.expectedFrames==result.musicalFrames,"saved project clocks disagree with expected export frames");
    require(!options.markerFrame || *options.markerFrame<result.musicalFrames,"dry marker must be within the scheduled Arrangement range");
    result.graphDelay=session.graph().currentGraph()->latencySamples();
    require(result.graphDelay>=0,"invalid advertised graph latency");
    for (const auto& clip:session.model().audioClips) {
        if (!clip.warpEnabled) continue;
        if (!result.savedModes.empty()) result.savedModes += '|';
        result.savedModes += clip.warpMode;
    }
    const auto tailFrame=result.musicalFrames+result.graphDelay;
    const auto capacity=static_cast<std::size_t>((tailFrame+options.blockFrames-1)/options.blockFrames);
    std::vector<double> timings;
    timings.reserve(capacity);
    const auto bufferCount=static_cast<std::size_t>(options.blockFrames);
    std::array<std::vector<float>,2> pcm{std::vector<float>(bufferCount),std::vector<float>(bufferCount)};
    float* output[]{pcm[0].data(),pcm[1].data()};
    const std::array<float,1> unusedInput{};
    const float* input[]{unusedInput.data()};
    require(project->mailbox().post(ui::TransportMailbox::Command::Play),"cannot enqueue normal Play on the project mailbox");
    const auto epoch=Clock::now();
    auto started=false;
    Clock::time_point firstRolling;
    std::optional<double> cpuAtRolling;
    unsigned markerMatches=0;
    double callbackSeconds=0;
    while (result.processedFrames<tailFrame) {
        const auto before=session.transport().position();
        const auto streamOffset=static_cast<double>(driver.streamTime())/sampleRate;
        const auto deadline=epoch+std::chrono::duration_cast<Clock::duration>(Seconds(streamOffset));
        if (!options.smoke) std::this_thread::sleep_until(deadline);
        const auto remaining=tailFrame-result.processedFrames;
        const auto frames=static_cast<std::int32_t>((std::min)(remaining,static_cast<std::int64_t>(options.blockFrames)));
        const auto interval=static_cast<double>(frames)/sampleRate;
        const auto candidateCpu=!started && !options.smoke ? processSeconds() : std::nullopt;
        const auto begin=Clock::now();
        {
            audio::CallbackScope callback;
            driver.process(output,2,input,0,frames,OutputChannelMap{3});
        }
        const auto finished=Clock::now();
        if (!session.transport().playing()) {
            ++result.startupCallbacks;
            require(!started && finished-epoch<std::chrono::seconds(8),"normal Play did not open the saved source readiness gate");
            if (options.smoke) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        if (!started) {
            started=true;
            firstRolling=begin;
            cpuAtRolling=candidateCpu;
            if (!options.smoke) result.startupMilliseconds=Seconds(begin-epoch).count()*1000.;
        }
        require(before==result.processedFrames && session.transport().position()==before+frames,
            "callback did not advance the ordinary Arrangement clock contiguously");
        require(session.graph().renderedLatency()==result.graphDelay,"graph compensation changed during the measured playback");
        ++result.rollingCallbacks;
        if (!options.smoke) {
            const auto seconds=Seconds(finished-begin).count();
            timings.push_back(Micros(finished-begin).count());
            callbackSeconds+=seconds;
            result.processingOverBudget+=seconds>interval;
            result.wakeOverBudget+=Seconds(begin-deadline).count()>interval;
        }
        for (std::int32_t frame=0;frame<frames;++frame) {
            const auto index=static_cast<std::size_t>(frame);
            const auto left=pcm[0][index],right=pcm[1][index];
            require(std::isfinite(left) && std::isfinite(right),"non-finite callback PCM");
            result.peak=(std::max)({result.peak,std::abs(static_cast<double>(left)),std::abs(static_cast<double>(right))});
            if (!result.firstNonzero && (left!=0 || right!=0)) result.firstNonzero=before+frame;
            if (options.markerFrame && right-left==options.markerLevel) {
                result.markerObserved=before+frame;
                ++markerMatches;
            }
        }
        result.processedFrames+=frames;
    }
    if (!options.smoke) {
        const auto timedStop=epoch+std::chrono::duration_cast<Clock::duration>(Seconds(static_cast<double>(driver.streamTime())/sampleRate));
        std::this_thread::sleep_until(timedStop);
        const auto wallSeconds=Seconds(Clock::now()-firstRolling).count();
        const auto cpuEnd=processSeconds();
        if (result.firstNonzero && cpuAtRolling && cpuEnd && wallSeconds>0)
            result.wholeProcessCpu=100.*(*cpuEnd-*cpuAtRolling)/wallSeconds;
        if (result.firstNonzero)
            result.workingCpu=100.*callbackSeconds/(static_cast<double>(result.processedFrames)/sampleRate);
        require(!timings.empty(),"no rolling callbacks were measured");
        std::sort(timings.begin(),timings.end());
        const auto nearestRank=[&](std::size_t percentile) {
            return timings[(timings.size()*percentile+99)/100-1];
        };
        result.quantiles={nearestRank(50),nearestRank(99),timings.back()};
    }
    result.underruns=session.clips()->underrunSamples();
    result.readErrors=session.clips()->readErrors();
    result.deviceRefusals=driver.oversizeRefusals();
    if (!result.firstNonzero) {
        for (const auto& problem:session.clips()->decodeProblems()) std::cerr << problem << '\n';
        std::cerr << "saved comparison produced no audible output\n";
    }
    if (options.markerFrame)
        require(markerMatches==1 && result.markerObserved==*options.markerFrame+result.graphDelay,
                "dry right-minus-left calibration marker does not match the reported graph compensation");
    return result;
}

void writeReceipt(const Options& options,const Receipt& result) {
    if (options.header)
        std::cout << "host,mode,case,source,sample_rate_hz,buffer_frames,device,os,host_version,clock,"
                     "callback_latency_frames,host_cpu_percent,underruns,repeat,graph_pdc_frames,callback_p50_us,"
                     "callback_p99_us,callback_max_us,callback_deadline_misses,callback_wake_budget_misses,"
                     "callback_mean_budget_percent,read_errors,startup_held_callbacks,first_nonzero_frame,"
                     "dry_marker_frame,dry_marker_observed_frame,clock_span_frames,measured_frames,rolling_callbacks,"
                     "device_refusals,peak_fs,saved_warp_modes,play_wait_ms,build,cpu_scope,measurement_scope,"
                     "warp_start_policy,warp_preparation_wait_ms,page_start_policy,page_preparation_wait_ms,audible_pcm\n";
    std::cout << std::setprecision(9) << "adi,";
    for (const auto value:{std::string_view(options.mode),std::string_view(options.caseId),std::string_view(options.source)}) {
        csvText(value);
        std::cout << ',';
    }
    std::cout << sampleRate << ',' << options.blockFrames << ",headless-device-core," << systemName() << ',';
    csvText(options.hostVersion);
    std::cout << ",steady-clock,,";
    optionalField(result.wholeProcessCpu);
    std::cout << ',' << result.underruns << ',' << options.repeat << ',' << result.graphDelay;
    for (const auto value:result.quantiles) { std::cout << ','; optionalField(value); }
    std::cout << ',';
    if (!options.smoke) std::cout << result.processingOverBudget << ',' << result.wakeOverBudget;
    else std::cout << ',';
    std::cout << ',';
    optionalField(result.workingCpu);
    std::cout << ',' << result.readErrors << ',' << result.startupCallbacks << ',';
    optionalField(result.firstNonzero);
    std::cout << ',';
    optionalField(options.markerFrame);
    std::cout << ',';
    optionalField(result.markerObserved);
    std::cout << ',' << result.musicalFrames << ',' << result.processedFrames << ',' << result.rollingCallbacks
        << ',' << result.deviceRefusals << ',' << result.peak << ',';
    csvText(result.savedModes);
    std::cout << ',';
    optionalField(result.startupMilliseconds);
    std::cout << ',' << buildName() << ',';
    csvText("whole process user+kernel CPU over paced rolling wall time");
    std::cout << ',';
    csvText(options.smoke?"unpaced structural smoke":"paced engine callback, no hardware device");
    std::cout << ',';
    csvText(options.waitForWarp?"processor prepared before Play":"cold owner open then Play");
    std::cout << ',';
    optionalField(result.warpPreparationMilliseconds);
    std::cout << ',';
    csvText(options.primeStartPages?"owner primed initial read-ahead":"callback requested pages");
    std::cout << ',';
    optionalField(result.pagePreparationMilliseconds);
    std::cout << ',' << (result.firstNonzero?"true":"false");
    std::cout << '\n';
}
template<class Char>
int runCommand(int argc,Char** argv) try {
    const auto options=parse(argc,argv);
    const auto result=run(options);
    writeReceipt(options,result);
    return result.readErrors || result.deviceRefusals || !result.firstNonzero ? 2 : 0;
} catch (const std::exception& error) {
    std::cerr << "adi_warp_callback_receipt: " << error.what() << '\n';
    return 1;
}
}

#ifdef _WIN32
int wmain(int argc,wchar_t** argv) { return runCommand(argc,argv); }
#else
int main(int argc,char** argv) { return runCommand(argc,argv); }
#endif
