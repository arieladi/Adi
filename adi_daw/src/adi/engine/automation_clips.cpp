// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/automation_clips.hpp"
#include "adi/engine/timeline_clips.hpp"
#include "adi/engine/curves.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>

namespace adi::engine {
struct AutomationClock {
    struct Knot { long double tick=0, seconds=0, ticksPerSecond=0; };
    double rate=0;
    std::vector<Knot> knots;
    std::shared_ptr<const WarpArrangementClock> tempo;
    bool ramps=false;
    long double secondsAt(long double tick) const noexcept {
        if (ramps) return tempo->secondsAtPosition(tick);
        const auto* first = knots.data();
        auto i=std::upper_bound(first,first+knots.size(),tick,[](long double t,const Knot& k){return t<k.tick;});
        if(i!=first)--i;
        return i->seconds+(tick-i->tick)/i->ticksPerSecond;
    }
    long double integratedSecondsAt(long double tick) const noexcept {
        return ramps ? tempo->integratedSecondsAtPosition(tick) : secondsAt(tick);
    }
    long double ticksAt(long double seconds) const noexcept {
        if (ramps) return tempo->tickAtFrame(static_cast<double>(seconds * rate));
        const auto* first = knots.data();
        auto i=std::upper_bound(first,first+knots.size(),seconds,[](long double t,const Knot& k){return t<k.seconds;});
        if(i!=first)--i;
        return i->tick+(seconds-i->seconds)*i->ticksPerSecond;
    }
};
namespace {
constexpr std::size_t budget=1u<<20;
constexpr long double maxTime=static_cast<long double>(std::int64_t{1}<<50);
std::int64_t sampleAt(long double seconds,double rate) {
    const long double n=seconds*static_cast<long double>(rate);
    if(!std::isfinite(n) || n<0 || n>maxTime)throw std::runtime_error("clip time outside supported range");
    return static_cast<std::int64_t>(std::llround(n));
}
// A linear clip's endpoint in samples, exactly. Through `long double` seconds
// the result depends on the platform's long double (64-bit on MSVC, 80-bit on
// x86, 128-bit on AArch64 Linux), and an endpoint on a half-sample tie (35 ms
// at 44.1 kHz is 1543.5) then rounds differently per platform. For a whole
// sample rate the integer split below rounds the tie up, as llround does, on
// every platform; any other rate keeps the floating path.
std::optional<std::int64_t> roundedWholeRateNs(std::int64_t ns,double rate) noexcept {
    constexpr std::int64_t perSecond=1000000000;
    if(ns<0 || !(rate>0) || rate>static_cast<double>(std::int64_t{1}<<31) || std::floor(rate)!=rate) return {};
    const auto r=static_cast<std::int64_t>(rate);
    const auto whole=ns/perSecond, rest=ns%perSecond;
    const auto tail=(rest*r+perSecond/2)/perSecond;
    return whole>(INT64_MAX-tail)/r ? INT64_MAX : whole*r+tail;
}
std::int64_t sampleAtNs(std::int64_t ns,double rate) {
    if(const auto rounded=roundedWholeRateNs(ns,rate)) {
        if(static_cast<long double>(*rounded)>maxTime)throw std::runtime_error("clip time outside supported range");
        return *rounded;
    }
    return sampleAt(static_cast<long double>(ns)*1e-9L,rate);
}
std::shared_ptr<const AutomationClock> clockFor(const rows::Model& model,const std::shared_ptr<const WarpArrangementClock>& tempo,double rate) {
    auto clock=std::make_shared<AutomationClock>();clock->rate=rate;clock->tempo=tempo;
    const auto initialBpm = model.tempo.empty() ? 120.0L : static_cast<long double>(model.tempo.front().bpm);
    clock->knots.push_back({0, 0, 5765760.0L * initialBpm / 60.0L});
    for(const auto& row:model.tempo) {
        if(row.posTicks<0 || !std::isfinite(row.bpm) || row.bpm<=0 ||
            static_cast<long double>(row.posTicks)<clock->knots.back().tick)
            throw std::runtime_error("invalid clip envelope tempo map");
        const auto t=static_cast<long double>(row.posTicks);
        const auto seconds=clock->secondsAt(t);
        AutomationClock::Knot knot{t,seconds,5765760.0L*static_cast<long double>(row.bpm)/60};
        if(!std::isfinite(seconds) || !std::isfinite(knot.ticksPerSecond) || knot.ticksPerSecond<=0)
            throw std::runtime_error("invalid clip envelope tempo map");
        if(t==clock->knots.back().tick)clock->knots.back()=knot;else clock->knots.push_back(knot);
    }
    clock->ramps = std::any_of(model.tempo.begin(), model.tempo.end(),
        [](const rows::TempoEvent& event) { return event.curve == 1 || event.curve == 2; });
    return clock;
}
std::optional<std::int64_t> deviceTrack(const rows::Model& model,std::int64_t device) {
    std::set<std::int64_t> visited;
    while(visited.insert(device).second) {
        const auto d=std::find_if(model.devices.begin(),model.devices.end(),[&](const auto& v){return v.id==device;});
        if(d==model.devices.end())return {};
        const auto c=std::find_if(model.deviceChains.begin(),model.deviceChains.end(),[&](const auto& v){return v.id==d->chainId;});
        if(c==model.deviceChains.end())return {};
        if(c->trackId)return c->trackId;
        if(!c->parentDeviceId)return {};
        device=*c->parentDeviceId;
    }
    return {};
}
std::int64_t roundedSample(long double seconds,double rate) noexcept {
    const auto value=seconds*static_cast<long double>(rate);
    if(value>=static_cast<long double>(INT64_MAX))return INT64_MAX;
    if(value<=static_cast<long double>(INT64_MIN))return INT64_MIN;
    if(!std::isfinite(value))return INT64_MAX;
    return static_cast<std::int64_t>(std::llround(value));
}
std::optional<std::int64_t> musicalSampleAt(const WarpArrangementClock& tempo,long double tick) noexcept {
    if(tick>=0 && tick<0x1p53L && tick==std::trunc(tick))
        return tempo.nearestSampleAtTick(static_cast<std::int64_t>(tick));
    return std::nullopt;
}
std::int64_t integratedSampleAt(const AutomationClock& clock,long double tick) noexcept {
    if(const auto sample=musicalSampleAt(*clock.tempo,tick))return *sample;
    return roundedSample(clock.integratedSecondsAt(tick),clock.rate);
}
long double cycleAt(const ClipEnvelope& e,const AutomationClock& clock,std::int64_t sample,long double tick) noexcept {
    if(!e.loop)return 0;
    auto cycle=tick>=e.loopStart?std::floor((tick-e.loopStart)/e.loopLength):0;
    if(integratedSampleAt(clock,e.originTick+e.loopStart+(cycle+1)*e.loopLength-e.offsetTicks)<=sample)++cycle;
    else if(cycle>0 && integratedSampleAt(clock,e.originTick+e.loopStart+cycle*e.loopLength-e.offsetTicks)>sample)--cycle;
    return cycle;
}
bool wrapBoundary(const ClipEnvelope& e,const AutomationClock& clock,std::int64_t sample,long double cycle) noexcept {
    return e.loop && cycle>0 && integratedSampleAt(clock,e.originTick+e.loopStart+cycle*e.loopLength-e.offsetTicks)==sample;
}
long double sourceTime(const ClipEnvelope& e,const AutomationClock& clock,std::int64_t sample,long double loopTick,
                       long double cycle,bool wrap) noexcept {
    const auto seconds=sample==e.begin?e.originSeconds:static_cast<long double>(sample)/static_cast<long double>(clock.rate);
    if(e.nanos && !e.loop)return (seconds-e.originSeconds+(e.originWithOffsetSeconds-e.originSeconds))*1e9L;
    auto ticks=e.offsetTicks;
    if(sample!=e.begin)ticks=e.loop?loopTick:clock.ticksAt(seconds)-e.originTick+e.offsetTicks;
    if(e.loop) {
        ticks-=cycle*e.loopLength;
        if(cycle>0 || e.offsetTicks>=e.loopStart)ticks=std::clamp(ticks,e.loopStart,e.loopStart+e.loopLength);
        if(wrap)ticks=e.loopStart;
    }
    if(!e.nanos)return ticks;
    if(!wrap && cycle==0 && e.offsetTicks==0 && (sample==e.begin || ticks==loopTick))
        return (seconds-e.originSeconds)*1e9L;
    return (clock.integratedSecondsAt(e.originTick+ticks)-e.originSeconds)*1e9L;
}
long double pointTick(const AutomationPoint& point,const ClipEnvelope& e) noexcept {
    return e.nanos ? e.nanosLoopTicks[static_cast<std::size_t>(&point-e.points.data())] : static_cast<long double>(point.time);
}
long double absolutePointSeconds(const AutomationPoint& point,const ClipEnvelope& e) noexcept {
    return e.originSeconds+static_cast<long double>(point.time)*1e-9L-(e.originWithOffsetSeconds-e.originSeconds);
}
std::int64_t unshiftedPointSample(const AutomationPoint& p,const ClipEnvelope& e,double rate) noexcept {
    if(e.originNanos>=0 && p.time<=INT64_MAX-e.originNanos)
        if(const auto rounded=roundedWholeRateNs(e.originNanos+p.time,rate))return *rounded;
    return roundedSample(e.originSeconds+static_cast<long double>(p.time)*1e-9L,rate);
}
std::int64_t loopPointSample(const AutomationPoint& p,const ClipEnvelope& e,const AutomationClock& clock,long double shift) noexcept {
    // A zero source shift leaves the literal nanosecond knot untouched.
    if(e.nanos && shift==0)return unshiftedPointSample(p,e,clock.rate);
    return integratedSampleAt(clock,e.originTick+pointTick(p,e)+shift);
}
std::int64_t pointSample(const AutomationPoint& p,const ClipEnvelope& e,const AutomationClock& clock,long double cycle) noexcept {
    if(e.loop)return loopPointSample(p,e,clock,cycle*e.loopLength-e.offsetTicks);
    if(e.nanos)return e.offsetTicks==0 ? unshiftedPointSample(p,e,clock.rate)
                                      : roundedSample(absolutePointSeconds(p,e),clock.rate);
    return e.musicalSamples.data()[&p-e.points.data()];
}
long double storedTickAt(const AutomationClock& clock,long double seconds) noexcept {
    if (!clock.ramps) return clock.ticksAt(seconds);
    if (const auto position = clock.tempo->rampTickAtFrame(static_cast<double>(seconds * clock.rate)))
        return *position;
    return clock.tempo->positionAtSeconds(seconds);
}
void changesFor(const ClipEnvelope& e,const AutomationClock& clock,std::vector<std::int64_t>& out) {
    const auto addSample=[&](std::int64_t at) {
        if(at>=e.begin && at<=e.end) {
            if(out.size()>=budget)throw std::runtime_error("clip-envelope boundary budget exceeded");
            out.push_back(at);
        }
    };
    const auto add=[&](long double seconds) {
        const auto n=seconds*static_cast<long double>(clock.rate);
        if(n>=static_cast<long double>(e.begin)-0.5L && n<=static_cast<long double>(e.end)+0.5L)
            addSample(sampleAt(seconds,clock.rate));
    };
    out.push_back(e.begin);out.push_back(e.end);
    const auto elapsedEnd=e.loop ? clock.ticksAt(static_cast<long double>(e.end)/clock.rate)-e.originTick : 0;
    const auto loopEnd=e.loopStart+e.loopLength;
    if(e.loop && elapsedEnd/e.loopLength+2>static_cast<long double>(budget))
        throw std::runtime_error("clip-envelope repeat budget exceeded");
    for(const auto& p:e.points) {
        if(e.nanos && !e.loop) {
            addSample(pointSample(p,e,clock,0));
            continue;
        }
        const auto tick=pointTick(p,e);
        if(!e.loop) {
            if(tick>=e.offsetTicks)addSample(pointSample(p,e,clock,0));
            continue;
        }
        if(e.offsetTicks<e.loopStart && tick>=e.offsetTicks && tick<loopEnd)
            addSample(loopPointSample(p,e,clock,-e.offsetTicks));
        if(tick<e.loopStart || tick>=loopEnd)continue;
        const auto first=e.offsetTicks<e.loopStart?loopEnd-e.offsetTicks:
            -std::fmod(e.offsetTicks-e.loopStart,e.loopLength);
        for(auto base=first;base<elapsedEnd;base+=e.loopLength) {
            const auto local=base+tick-e.loopStart;
            if(local>=0)addSample(loopPointSample(p,e,clock,base-e.loopStart));
        }
    }
    if(e.loop) {
        const auto first=e.offsetTicks<e.loopStart?loopEnd-e.offsetTicks:
            e.loopLength-std::fmod(e.offsetTicks-e.loopStart,e.loopLength);
        for(auto local=first;local<elapsedEnd;local+=e.loopLength) {
            const auto tick=e.originTick+local;
            if(const auto sample=musicalSampleAt(*clock.tempo,tick))addSample(*sample);
            else add(clock.integratedSecondsAt(tick));
        }
    }
}
} // namespace
std::optional<double> clipEnvelopeValue(const AutomationLaneProgram& lane,std::int64_t sample,bool held) noexcept {
    if(!lane.clipClock || lane.clipRegions.empty())return {};
    const auto* regions = lane.clipRegions.data();
    auto r=std::upper_bound(regions,regions+lane.clipRegions.size(),sample,[](auto at,const auto& v){return at<v.begin;});
    if(r==regions)return {};
    --r;if(sample>=r->end)return {};
    const auto& e=lane.clipEnvelopes[r->envelope];
    const auto& clock=*lane.clipClock;
    const auto* first = e.points.data();
    const auto* last = first + e.points.size();
    const auto loopTick=e.loop?clock.ticksAt(static_cast<long double>(sample)/clock.rate)-e.originTick+e.offsetTicks:0;
    const auto cycle=cycleAt(e,clock,sample,loopTick);
    const auto wrap=wrapBoundary(e,clock,sample,cycle);
    auto p=std::upper_bound(first,last,sample,[&](std::int64_t at,const auto& v){return at<pointSample(v,e,clock,cycle);});
    if(p==first)return p->value;
    if(p==last)return (last-1)->value;
    const auto& a=*(p-1);const auto& b=*p;
    if(held || (!wrap && pointSample(a,e,clock,cycle)==sample))return a.value;
    const auto time=sourceTime(e,clock,sample,loopTick,cycle,wrap);
    const auto x=static_cast<double>((time-static_cast<long double>(a.time))/
        (static_cast<long double>(b.time)-static_cast<long double>(a.time)));
    return curveValue(a.value,b.value,x,a.curve,a.tension);
}
void compileClipEnvelopes(AutomationLaneProgram& lane,const rows::AutomationLane& row,
    const rows::Model& model,const std::shared_ptr<const WarpArrangementClock>& tempo,double rate,
    std::shared_ptr<const AutomationClock>& clipClock,
    std::vector<std::string>& problems) {
    const auto prefix="automation_lanes#"+std::to_string(row.id)+": ";
    if(std::none_of(model.automationData.begin(),model.automationData.end(),[&](const auto& d){return d.laneId==row.id && d.clipId.has_value();}))return;
    if(lane.points.size()>budget){problems.push_back(prefix+"clip-envelope boundary budget exceeded");return;}
    if(row.timeBase!=0 && row.timeBase!=1){problems.push_back(prefix+"clip envelope: unknown lane time base");return;}
    std::size_t compiledPoints=0;
    auto playingClips = timelineClips(model);
    for(const auto& p:lane.points)lane.changes.push_back(p.sample);
    for(const auto& data:model.automationData) {
        if(data.laneId!=row.id || !data.clipId)continue;
        const auto name=prefix+"clip envelope (clips#"+std::to_string(*data.clipId)+"): ";
        try {
            const auto matches = [&](const auto& clip) { return clip.id == *data.clipId; };
            const auto c = std::ranges::find_if(playingClips, matches);
            if (c == playingClips.end()) {
                if (std::ranges::none_of(model.clips, matches) &&
                    std::ranges::none_of(model.slotClips, matches)) throw std::runtime_error("missing clip");
                continue;
            }
            if(c->muted)continue;
            if(c->aliasOf)throw std::runtime_error("alias envelope unsupported");
            auto track=row.ownerKind=="track"?std::optional<std::int64_t>(row.ownerId):deviceTrack(model,row.ownerId);
            if(row.ownerKind=="routing") {
                track.reset();
                const auto route=std::find_if(model.routing.begin(),model.routing.end(),[&](const auto& r){return r.id==row.ownerId;});
                if(route!=model.routing.end() && route->kind=="send" && route->srcKind=="track")track=route->srcId;
            }
            if(!track || *track!=c->trackId)throw std::runtime_error("clip does not belong to lane owner's track");
            if (!lane.clipClock) {
                if (!clipClock) clipClock = clockFor(model,tempo,rate);
                lane.clipClock = clipClock;
            }
            const auto& clock=*lane.clipClock;ClipEnvelope e;e.clipId=c->id;e.nanos=row.timeBase==1;e.loop=c->loopEnabled;
            if(c->timeBase==0) {
                if(!c->posTicks || !c->lengthTicks || *c->posTicks<0 || *c->lengthTicks<=0 ||
                    *c->posTicks>INT64_MAX-*c->lengthTicks)throw std::runtime_error("invalid musical placement");
                e.originTick=static_cast<long double>(*c->posTicks);e.originSeconds=clock.secondsAt(e.originTick);
                if(*c->posTicks==0)e.originNanos=0;
                const auto clipBoundary=[&](std::int64_t tick) {
                    if(const auto rounded=tempo->nearestSampleAtTick(tick,static_cast<std::int64_t>(maxTime)))
                        return *rounded;
                    // Retain the existing exact-held exception to the fallback range.
                    if(const auto held=tempo->exactSampleAtTick(tick))return *held;
                    throw std::runtime_error("clip time outside supported range");
                };
                e.begin=clipBoundary(*c->posTicks);
                e.end=clipBoundary(*c->posTicks+*c->lengthTicks);
            } else if(c->timeBase==1) {
                if(!c->posNs || !c->lengthNs || *c->posNs<0 || *c->lengthNs<=0 || *c->posNs>INT64_MAX-*c->lengthNs)
                    throw std::runtime_error("invalid linear placement");
                e.originNanos=*c->posNs;
                e.originSeconds=static_cast<long double>(e.originNanos)*1e-9L;
                const bool projectsSourcePhase=e.loop || (e.nanos && c->contentOffsetTicks!=0);
                e.originTick=projectsSourcePhase ? clock.ticksAt(e.originSeconds) : storedTickAt(clock,e.originSeconds);
                e.begin=sampleAtNs(*c->posNs,rate);e.end=sampleAtNs(*c->posNs+*c->lengthNs,rate);
            } else throw std::runtime_error("unknown clip time base");
            if(e.end<=e.begin || static_cast<long double>(c->contentOffsetTicks)<-maxTime || c->loopStartTicks<0)throw std::runtime_error("invalid clip interval or offset");
            e.offsetTicks=static_cast<long double>(c->contentOffsetTicks);e.loopStart=static_cast<long double>(c->loopStartTicks);
            e.loopLength=static_cast<long double>(c->loopLenTicks.value_or(0));
            if(e.offsetTicks>maxTime || e.loopStart>maxTime || e.loopLength>maxTime ||
                (e.loop && (e.loopLength<=0 || c->loopStartTicks>INT64_MAX-c->loopLenTicks.value_or(0))))
                throw std::runtime_error("invalid clip loop");
            // Project the musical source shift once. The envelope then
            // advances in its original nanosecond units.
            if(e.nanos && !e.loop)
                e.originWithOffsetSeconds=e.offsetTicks==0 ? e.originSeconds
                    : clock.integratedSecondsAt(e.originTick+e.offsetTicks);
            if(e.loop)for(const auto& knot:clock.knots)
                if(e.loopLength/knot.ticksPerSecond*static_cast<long double>(rate)<1)
                    throw std::runtime_error("clip loop shorter than one session sample");
            if(std::any_of(lane.clipEnvelopes.begin(),lane.clipEnvelopes.end(),[&](const auto& old){return old.clipId==e.clipId;}))
                throw std::runtime_error("duplicate clip-envelope address");
            const StreamReader<AutomationPoint> reader(data.blob,FourCC::Automation);
            if(!reader.ok() || reader.count()>budget-compiledPoints || (reader.header().flags&~(StreamFlags::SortedByTime|StreamFlags::TimeIsNanos))!=0 ||
                (((reader.header().flags&StreamFlags::TimeIsNanos)!=0)!=e.nanos))throw std::runtime_error("invalid stream or time unit");
            if(e.nanos && e.loop)e.nanosLoopTicks.reserve(reader.count());
            if(!e.nanos && !e.loop)e.musicalSamples.reserve(reader.count());
            for(std::uint32_t n=0;n<reader.count();++n) {
                const auto p=reader.at(n);
                if(!p || p->time<0 || p->reserved || p->curve>kMaxCurve || !std::isfinite(p->value) || !std::isfinite(p->tension) ||
                    (row.minValue && p->value<*row.minValue) || (row.maxValue && p->value>*row.maxValue) ||
                    (!e.points.empty() && p->time<e.points.back().time))throw std::runtime_error("invalid point; whole clip envelope refused");
                e.points.push_back(*p);
                if(e.nanos && e.loop) {
                    const auto at = e.originSeconds + static_cast<long double>(p->time)*1e-9L;
                    e.nanosLoopTicks.push_back(clock.ticksAt(at)-e.originTick);
                }
                if(!e.nanos && !e.loop) {
                    const auto tick=e.originTick+static_cast<long double>(p->time)-e.offsetTicks;
                    e.musicalSamples.push_back(integratedSampleAt(clock,tick));
                }
            }
            if(e.points.empty())continue; // empty clips do not mask arrangement automation
            if(lane.clipEnvelopes.size()>=16384)throw std::runtime_error("clip-envelope placement budget exceeded");
            std::vector<std::int64_t> boundaries;changesFor(e,clock,boundaries);
            if(lane.changes.size()+boundaries.size()>budget)throw std::runtime_error("lane boundary budget exceeded");
            compiledPoints+=e.points.size();lane.changes.insert(lane.changes.end(),boundaries.begin(),boundaries.end());lane.clipEnvelopes.push_back(std::move(e));
        }catch(const std::exception& ex){problems.push_back(name+ex.what());}
    }
    struct Event {std::int64_t at;bool begin;std::size_t index;};std::vector<Event> events;
    for(std::size_t i=0;i<lane.clipEnvelopes.size();++i) {const auto& e=lane.clipEnvelopes[i];events.push_back({e.begin,true,i});events.push_back({e.end,false,i});}
    std::sort(events.begin(),events.end(),[](const Event& a,const Event& b){return std::tie(a.at,a.begin,a.index)<std::tie(b.at,b.begin,b.index);});
    std::set<std::tuple<std::int64_t,std::int64_t,std::size_t>> active;
    for(std::size_t i=0;i<events.size();) {
        const auto at=events[i].at;
        while(i<events.size() && events[i].at==at) {
            const auto& event=events[i++];const auto& e=lane.clipEnvelopes[event.index];const auto key=std::make_tuple(e.begin,e.clipId,event.index);
            if(event.begin)active.insert(key);else active.erase(key);
        }
        if(i==events.size() || active.empty())continue;
        const auto index=std::get<2>(*active.rbegin());const auto end=events[i].at;
        if(!lane.clipRegions.empty() && lane.clipRegions.back().end==at && lane.clipRegions.back().envelope==index)lane.clipRegions.back().end=end;
        else lane.clipRegions.push_back({at,end,index});
    }
    std::sort(lane.changes.begin(),lane.changes.end());lane.changes.erase(std::unique(lane.changes.begin(),lane.changes.end()),lane.changes.end());
}
} // namespace adi::engine
