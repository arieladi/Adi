// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/engine/play_quantize.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <thread>
namespace { std::atomic<long> allocations{0}; std::atomic<bool> counting{false}; }
void* operator new(std::size_t n) {
    if(counting.load(std::memory_order_relaxed)) allocations.fetch_add(1,std::memory_order_relaxed);
    if(void* p=std::malloc(n?n:1))return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) {return operator new(n);}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete[](void* p) noexcept {std::free(p);}
void operator delete(void* p,std::size_t) noexcept {std::free(p);}
void operator delete[](void* p,std::size_t) noexcept {std::free(p);}
namespace {
using namespace adi::engine;
int checks=0, failures=0;
void check(bool ok,const char* name) {++checks;if(!ok){++failures;std::printf("FAIL %s\n",name);}}
constexpr std::array<PlayTempoPoint,1> steady{{{0,120}}};
void effectiveRamp() {
    constexpr auto quarter = adi::textproj::kPPQ;
    const TempoMap tempo{{{0,90,1}, {4*quarter,210,0}}};
    check(playQuantizeReleaseOnTempoMap(1,tempo,48000,1920)==49040,
          "ramp release rounds the integrated two-quarter line up to the first sample");
    check(playQuantizeReleaseOnTempoMap(49040,tempo,48000,1920)==49040,
          "the first physical sample of the rounded ramp line is immediate");
    check(playQuantizeReleaseOnTempoMap(49042,tempo,48000,1920,2)==49042,
          "ramp lines honor the same two-sample forgiveness window");
    check(playQuantizeReleaseOnTempoMap(49043,tempo,48000,1920,2)==81341,
          "just past forgiveness waits for the next integrated line");
    const WarpArrangementClock clock(tempo,48000);
    check(playQuantizeReleaseOnClock(1,clock,1920)==49040 &&
          playQuantizeReleaseOnClock(49040,clock,1920)==49040 &&
          playQuantizeReleaseOnClock(49042,clock,1920,2)==49042 &&
          playQuantizeReleaseOnClock(49043,clock,1920,2)==81341,
          "the indexed ramp keeps the project grid ceiling and forgiveness boundaries");
    const TempoMap fixed{{{0,120,0}}};
    const WarpArrangementClock fractional(fixed,44100);
    check(playQuantizeReleaseOnClock(5512,fractional,240)==5513 &&
          playQuantizeReleaseOnClock(5513,fractional,240)==5513,
          "the indexed clock rounds fractional grid lines up and releases on that sample");
    allocations.store(0);
    counting.store(true);
    bool valid = true;
    for (std::int64_t frame=49000;frame<49100;++frame)
        valid &= playQuantizeReleaseOnClock(frame,clock,1920,2).has_value();
    counting.store(false);
    check(valid && allocations.load()==0,"indexed ramp release allocates nothing");
}
void fractionalProjectTickRamp() {
    struct Probe { int curve; double tension; std::uint32_t rate; std::int64_t eighth, quarter, half, whole; };
    // Independent integration of the positive, saved one-tick ramp.
    constexpr std::array probes{
        Probe{1,0,44100,121,151,182,214}, Probe{1,0,48000,131,164,198,233}, Probe{1,0,96000,262,328,396,465},
        Probe{2,.4,44100,195,254,310,352}, Probe{2,.4,48000,213,277,337,383}, Probe{2,.4,96000,425,553,674,766}
    };
    constexpr auto projectTick = static_cast<double>(playQuantizePpq)/adi::textproj::kPPQ;
    for (const auto& probe : probes) {
        const TempoMap tempo{{{0,.0001,probe.curve,probe.tension},{1,.01,0,0}}};
        const WarpArrangementClock indexed(tempo,probe.rate);
        struct Check { std::int64_t input, due; double grid; };
        const std::array cases{
            Check{1,probe.eighth,projectTick/8}, Check{probe.eighth-1,probe.eighth,projectTick/8},
            Check{probe.eighth,probe.eighth,projectTick/8}, Check{probe.eighth+1,probe.quarter,projectTick/8},
            Check{1,probe.half,projectTick/2}, Check{probe.half-1,probe.half,projectTick/2},
            Check{probe.half,probe.half,projectTick/2}, Check{probe.half+1,probe.whole,projectTick/2}
        };
        bool raw = true, index = true;
        allocations.store(0);
        counting.store(true);
        for (const auto& item : cases) {
            raw &= playQuantizeReleaseOnTempoMap(item.input,tempo,probe.rate,item.grid)==item.due;
            index &= playQuantizeReleaseOnClock(item.input,indexed,item.grid)==item.due;
        }
        counting.store(false);
        std::printf("Fractional projected grid curve %d rate %u: raw first %lld, prepared first %lld, exact %lld\n",
                    probe.curve,probe.rate,
                    static_cast<long long>(playQuantizeReleaseOnTempoMap(1,tempo,probe.rate,projectTick/8).value_or(-1)),
                    static_cast<long long>(playQuantizeReleaseOnClock(1,indexed,projectTick/8).value_or(-1)),
                    static_cast<long long>(probe.eighth));
        check(index,"the prepared clock follows all independently integrated fractional grids and adjacent samples");
        check(raw && allocations.load()==0,"the raw tempo clock follows the same fractional grid without allocations");
        check(tempo.positionAtSeconds(tempo.ticksToSeconds(1))==1,
              "the integrated inverse still returns a saved authored endpoint exactly");
    }
}
void rawClockFractionalBounds() {
    const TempoMap shortRamp{{{0,.0001,1},{31,.01,0}}};
    for (const long double tick : {15.L,31.L}) {
        const auto at = shortRamp.secondsAtPosition(tick);
        check(shortRamp.secondsAtPosition(std::nextafter(tick,0.L))<=at &&
              at<=shortRamp.secondsAtPosition(std::nextafter(tick,32.L)),
              "fractional ramp time is monotone on both sides of a rounded integer position");
    }
    const TempoMap steadyClock{{{0,120,0}}};
    const auto last = static_cast<long double>(std::numeric_limits<std::int64_t>::max());
    check(steadyClock.secondsAtPosition(std::nextafter(last,0.L))<=steadyClock.secondsAtPosition(last),
          "a fractional steady position cannot exceed the saturated final integer anchor");
    const TempoMap longRamp{{{0,120,2,.375},{std::int64_t{1}<<62,210,0}}};
    const auto expected = static_cast<long double>(adi::textproj::kPPQ) * 2 / 48000;
    // The first sample traverses too little of this authored span to alter
    // the initial 120 BPM by even one ULP. The first tick is exact at this scale.
    check(std::abs(longRamp.positionAtSeconds(1.L/48000)-expected)<1e-6L,
          "a single elapsed sample in a very wide Bézier ramp inverts to its local tick");
    constexpr auto smallest = std::numeric_limits<double>::denorm_min();
    const TempoMap slowLinear{{{0,smallest,1},{std::int64_t{1}<<62,2*smallest,0}}};
    const WarpArrangementClock slowIndexed(slowLinear,48000);
    const auto raw = slowLinear.positionAtSeconds(1.L/48000);
    const auto indexed = slowIndexed.tickAtFrame(1);
    check(std::isfinite(raw) && raw>=0 && raw<1 && std::isfinite(indexed) && indexed>=0 && indexed<1,
          "a subnormal linear slope takes the finite starting BPM tangent in both clocks");
    const TempoMap wideRising{{{0,1e-18,2,1.},{std::int64_t{1}<<62,120,0}}};
    constexpr double subTickGrid = 3e-18 * playQuantizePpq / adi::textproj::kPPQ;
    check(playQuantizeReleaseOnTempoMap(1,wideRising,48000,subTickGrid)==2,
          "a long rising Bézier ramp keeps the grid local to its extremely slow start");
}
void basic() {
    check(playQuantizeRelease(0,steady,48000,240)==0,"origin is a grid line");
    check(playQuantizeRelease(6000,steady,48000,240)==6000,"sixteenth exact line");
    check(playQuantizeRelease(1,steady,48000,240)==6000,"sixteenth next line");
    check(playQuantizeRelease(5999,steady,48000,240)==6000,"sixteenth just before");
    check(playQuantizeRelease(6001,steady,48000,240)==12000,"sixteenth just after");
    check(playQuantizeRelease(1,steady,48000,160)==4000,"triplet next line");
    check(playQuantizeRelease(4000,steady,48000,160)==4000,"triplet exact line");
    check(playQuantizeRelease(4001,steady,48000,160)==8000,"triplet just after");
    check(playQuantizeRelease(1,steady,44100,240)==5513,"fractional line rounds up");
    check(playQuantizeRelease(5513,steady,44100,240)==5513,"rounded fractional line is now");
    constexpr std::array<PlayTempoPoint,3> map{{{0,120},{3000,60},{15000,240}}};
    check(playQuantizeRelease(2000,map,48000,240)==9000,"tempo change before next line");
    check(playQuantizeRelease(3000,map,48000,240)==9000,"event at tempo boundary");
    check(playQuantizeRelease(9000,map,48000,240)==9000,"phase continues through change");
    check(playQuantizeRelease(9001,map,48000,240)==16500,"second tempo change before next line");
    check(playQuantizeRelease(16500,map,48000,240)==16500,"post-change exact line");
    constexpr std::array<PlayTempoPoint,3> multiple{{{0,120},{1000,60},{2000,120}}};
    check(playQuantizeRelease(1,multiple,48000,240)==6500,"two changes before next line");
    check(playQuantizeRelease(6099,steady,48000,240,100)==6099,"forgiveness inside");
    check(playQuantizeRelease(6100,steady,48000,240,100)==6100,"forgiveness inclusive edge");
    check(playQuantizeRelease(6101,steady,48000,240,100)==12000,"forgiveness just past edge");
    check(playQuantizeRelease(8999,map,48000,240,100)==9000,"forgiveness never early");
    check(playQuantizeRelease(9100,map,48000,240,100)==9100,"forgiveness after changed grid");
}
void blocksAndAllocations() {
    constexpr std::array<PlayTempoPoint,3> map{{{0,120},{3000,60},{15000,240}}};
    constexpr std::array<std::int64_t,9> events{0,1,2999,3000,8999,9000,9100,9101,17000};
    constexpr std::array<std::int64_t,9> expected{0,1,9000,9000,9000,9000,9100,16500,19500};
    for(const std::int64_t block:{32,64,128,256,512,1024,2048,4096}) {
        bool same=true;
        for(std::int64_t start=0;start<20000;start+=block) {
            for(std::size_t i=0;i<events.size();++i) if(events[i]>=start && events[i]<start+block) {
                const auto local=events[i]-start;
                same &= playQuantizeRelease(start+local,map,48000,240,100)==expected[i];
            }
        }
        check(same,"absolute releases invariant across block sizes");
    }
    allocations.store(0);counting.store(true);bool valid=true;
    for(std::int64_t i=0;i<20000;++i)valid &= playQuantizeRelease(i,map,48000,240,100).has_value();
    counting.store(false);check(valid && allocations.load()==0,"zero allocations across map and forgiveness paths");
    // Shared immutable inputs can be evaluated on independent threads.
    std::array<bool,2> ok{};
    auto run=[&](std::size_t slot){bool good=true;for(int i=0;i<1000;++i)good &= playQuantizeRelease(9101,map,48000,240,100)==16500;ok[slot]=good;};
    std::thread a(run,0),b(run,1);a.join();b.join();check(ok[0]&&ok[1],"concurrent pure calls");
}
void invalid() {
    check(!playQuantizeRelease(-1,steady,48000,240),"negative event rejected");
    check(!playQuantizeRelease(1,{},48000,240),"empty map rejected");
    check(!playQuantizeRelease(1,steady,0,240),"zero rate rejected");
    check(!playQuantizeRelease(1,steady,48000,0),"zero grid rejected");
    check(!playQuantizeRelease(1,steady,48000,240,-1),"negative forgiveness rejected");
    const std::array<PlayTempoPoint,2> bad{{{0,120},{0,60}}};
    check(!playQuantizeRelease(1,bad,48000,240),"unordered map rejected");
    const std::array<PlayTempoPoint,1> nan{{{0,std::numeric_limits<double>::quiet_NaN()}}};
    check(!playQuantizeRelease(1,nan,48000,240),"nonfinite tempo rejected");
    check(!playQuantizeRelease(1,steady,48000,std::numeric_limits<double>::infinity()),"nonfinite grid rejected");
    check(!playQuantizeRelease(1,steady,48000,1e300),"unrepresentable release rejected");
}
}
int main() {basic();effectiveRamp();fractionalProjectTickRamp();rawClockFractionalBounds();blocksAndAllocations();invalid();std::printf("%s -- %d checks, %d failure(s)\n",failures?"FAIL":"PASS",checks,failures);return failures?1:0;}
