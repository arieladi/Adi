// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/clip_modulation.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/textproj.hpp"
#include <algorithm>
#include <cmath>

namespace adi::engine {
// AU-06. One immutable evaluator per Arrangement placement. The unfolded
// musical clock advances even while a linked lane repeats the sample loop.
class ClipModulation {
    const WarpArrangementClock& clock;
    clip_mod::Lanes lanes;
    double origin,offset,loopStart,loopLength,base;
    std::vector<double> phase;
    double maxPitch=1,early=8,late=-8;
    double value(clip_mod::Lane lane,double tick) const noexcept {
        const auto& e=lanes[lane];
        if(e.points.empty())return clip_mod::neutral[lane];
        const auto local=tick-origin;
        const auto folded=loopLength>0 && local>=loopStart+loopLength ?
            loopStart+std::fmod(local-loopStart,loopLength):local;
        return e.at(e.time(folded,local-offset));
    }
    double ratio(double semis) const noexcept {
        return std::exp2((std::clamp(base+semis,-48.,48.)-base)/12.);
    }
    // Integrate speed, not semitones. Multiplying the distance since a
    // transient by the current pitch would double the slope of a pitch ramp.
    double integral(double first,double last) const noexcept {
        if(std::abs(first-last)<1e-8)return ratio(first);
        const auto primitive=[&](double x) {
            const auto edge=std::clamp(base+x,-48.,48.);
            return ratio(x)*(12./std::log(2.)+base+x-edge);
        };
        return (primitive(last)-primitive(first))/(last-first);
    }
    double distance(double tick) const noexcept {
        const auto& e=lanes[clip_mod::Transpose];
        const auto next=std::upper_bound(e.points.begin(),e.points.end(),tick,
            [](double t,const auto& p){return t<static_cast<double>(p.time);});
        if(next==e.points.begin())return tick*ratio(next->value);
        const auto& left=next[-1];
        const auto i=static_cast<std::size_t>(next-e.points.begin()-1);
        const auto part=tick-static_cast<double>(left.time);
        return phase[i]+part*(left.curve && next!=e.points.end()?integral(left.value,e.at(tick)):ratio(left.value));
    }
    double unrolled(double tick) const noexcept {
        const auto& e=lanes[clip_mod::Transpose];
        const auto t=tick-origin+(e.linked?0.:static_cast<double>(e.start)-offset);
        if(!e.linked && !e.loop) {
            const auto end=static_cast<double>(e.end);
            return t>end?distance(end)+(t-end)*ratio(e.at(end)):distance(t);
        }
        const auto begin=e.linked?loopStart:static_cast<double>(e.loopStart);
        const auto length=e.linked?loopLength:static_cast<double>(e.length);
        if(length<=0 || t<begin+length)return distance(t);
        const auto laps=std::floor((t-begin)/length);
        return laps*(distance(begin+length)-distance(begin))+distance(t-laps*length);
    }
public:
    ClipModulation(const WarpArrangementClock& tempo,const clip_mod::Lanes& data,double sourceOrigin,
                   double start,double loop,double length,double semis)
        :clock(tempo),lanes(data),origin(sourceOrigin),offset(start),loopStart(loop),loopLength(length),base(semis) {
        for(const auto& point:lanes[clip_mod::Offset].points) {
            early=std::min(early,point.value);
            late=std::max(late,point.value);
        }
        const auto& p=lanes[clip_mod::Transpose].points;
        for(const auto& point:p)maxPitch=std::max(maxPitch,ratio(point.value));
        if(p.empty())return;
        phase.resize(p.size());
        phase[0]=static_cast<double>(p[0].time)*ratio(p[0].value);
        for(std::size_t i=1;i<p.size();++i) {
            const auto& a=p[i-1];
            phase[i]=phase[i-1]+static_cast<double>(p[i].time-a.time)*
                     (a.curve?integral(a.value,p[i].value):ratio(a.value));
        }
    }
    double pitchBound() const noexcept {return maxPitch;}
    std::pair<std::int64_t,std::int64_t> bounds(std::int64_t first,std::int64_t last) const noexcept {
        const auto frame=[&](std::int64_t at,double amount) {
            const auto target=clock.tickAtFrame(static_cast<double>(at))+amount*(textproj::kPPQ/4.);
            return static_cast<std::int64_t>(std::llround(std::clamp(clock.frameAtTick(target),-0x1p50,0x1p50)));
        };
        return {frame(first,early),frame(last,late)};
    }
    bool pitched() const noexcept {return !phase.empty();}
    bool displaced() const noexcept {return !lanes[clip_mod::Offset].points.empty();}
    double gain(std::int64_t frame) const noexcept {
        return value(clip_mod::Gain,clock.tickAtFrame(static_cast<double>(frame)));
    }
    double launchGain(std::int64_t frame,double sourceOrigin) const noexcept {
        return value(clip_mod::Gain,clock.tickAtFrame(static_cast<double>(frame))-sourceOrigin);
    }
    double pitch(double tick) const noexcept {return ratio(value(clip_mod::Transpose,tick));}
    double pitchIntegral(double a,double b) const noexcept {return unrolled(b)-unrolled(a);}
    double meanPitch(double a,double b) const noexcept {
        return std::abs(a-b)<1e-6?pitch(a):(unrolled(b)-unrolled(a))/(b-a);
    }
    std::int64_t displacedFrame(std::int64_t frame,double launchOrigin=0.) const noexcept {
        const auto tick=clock.tickAtFrame(static_cast<double>(frame));
        auto target=tick+value(clip_mod::Offset,tick-launchOrigin)*(textproj::kPPQ/4.);
        if(loopLength>0 && tick>=origin+loopStart && target<origin+loopStart)
            target+=loopLength*std::ceil((origin+loopStart-target)/loopLength);
        return std::llround(std::clamp(clock.frameAtTick(target),-0x1p50,0x1p50));
    }
};
} // namespace adi::engine
