// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/engine/link_playback.hpp"
#include "adi/engine/audio_io_slice.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/textproj.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace adi::engine {
namespace {
constexpr double ppq=static_cast<double>(textproj::kPPQ);
constexpr std::int64_t maximumAge=2000000;
constexpr std::int64_t clockLimit=std::int64_t{1}<<50;
void silence(const AudioIo& io)noexcept {
    SilenceProcessor silent;
    if(io.frames>0 && io.numOut>=0 && io.numOut<=AudioIoSlice::maximumChannels)
        silent.process(io);
}
bool validFrame(const LinkFrame& frame,double quantum)noexcept {
    return frame.valid && std::isfinite(frame.tempo) && frame.tempo>=20 && frame.tempo<=999 &&
        std::isfinite(frame.beat) && std::abs(frame.beat)<=1e9 && std::isfinite(quantum) &&
        quantum>=1.0/1024 && quantum<=256 && frame.audibleMicros>=-clockLimit && frame.audibleMicros<=clockLimit &&
        frame.transportChangeMicros>=-clockLimit && frame.transportChangeMicros<=clockLimit &&
        (!frame.capturedMicros || (*frame.capturedMicros>=-clockLimit && *frame.capturedMicros<=clockLimit)) &&
        (!frame.hasLaunchTime || (frame.launchMicros>=-clockLimit && frame.launchMicros<=clockLimit));
}
bool equalTempo(std::optional<double> a,std::optional<double> b)noexcept {
    return a.has_value()==b.has_value() && (!a || std::abs(*a-*b)<1e-8);
}
bool validCommand(const LinkCommand& command)noexcept {
    if(command.tempo!=0 && (!std::isfinite(command.tempo) || command.tempo<20 || command.tempo>999))return false;
    if(command.requestBeat && (!std::isfinite(command.beat) || std::abs(command.beat)>1e9))return false;
    return command.transport==LinkTransport::Keep || command.transport==LinkTransport::Play || command.transport==LinkTransport::Stop;
}
std::int32_t offsetAt(std::int64_t time,std::int64_t origin,double rate,std::int32_t frames)noexcept {
    const double offset=static_cast<double>(time-origin)*rate/1000000.0;
    if(offset<=0)return 0;
    if(offset>=static_cast<double>(frames))return frames;
    return static_cast<std::int32_t>(std::llround(offset));
}
}
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
LinkPlayback::LinkPlayback(Session& session,LinkSession& link)
    :session_(session),link_(link),requested_(std::make_shared<std::atomic<std::uint64_t>>(std::uint64_t{0})){}
LinkPlayback::~LinkPlayback() {
    requested_->fetch_add(1,std::memory_order_acq_rel);
    if(ownerPreparation_)session_.cancelExternalTempo(ownerPreparation_->serial);
}
bool LinkPlayback::setLaunchTick(std::int64_t tick)noexcept {
    if(tick<0 || static_cast<double>(tick)>1e9*ppq)return false;
    launchTick_=tick;return true;
}
LinkPlayback::Result LinkPlayback::process(const AudioIo& io,const LinkBuffer& input,const LinkCommand& command)noexcept {
    auto block=session_.beginRender();
    AudioIoSlice whole(io,0,io.frames);
    if(!block.valid() || !whole.valid() || io.frames<=0 || io.frames>block.maxFrames() ||
       block.sampleRate()<=0){silence(io);return {};}
    LinkBuffer buffer=input;
    const auto graphLatency=static_cast<std::int64_t>(std::llround(
        static_cast<double>(block.latencySamples())*1000000.0/block.sampleRate()));
    if(buffer.outputLatencyMicros<0 || buffer.outputLatencyMicros>10000000-graphLatency){silence(io);return {};}
    buffer.outputLatencyMicros+=graphLatency;
    buffer.queryLaunch=true;buffer.launchBeat=static_cast<double>(launchTick_)/ppq;
    return consume(block,io,link_.process(buffer,command),buffer.quantum,command,true);
}
LinkPlayback::Result LinkPlayback::processCaptured(const AudioIo& io,const LinkFrame& frame,
                                                  double quantum,const LinkCommand& command)noexcept {
    auto block=session_.beginRender();return consume(block,io,frame,quantum,command,false);
}
LinkPlayback::Result LinkPlayback::consume(Session::RenderBlock& block,const AudioIo& io,
                                          const LinkFrame& frame,double quantum,const LinkCommand& command,bool live)noexcept {
    Result result;result.frame=frame;
    AudioIoSlice whole(io,0,io.frames);
    if(!block.valid() || !whole.valid() || io.frames<=0 || io.frames>block.maxFrames() ||
       !validFrame(frame,quantum) || !validCommand(command)){silence(io);return result;}
    result.valid=true;
    const double rate=block.sampleRate();
    auto& transport=session_.transport();
    const bool continuous=haveEnd_ && expectedSample_==transport.position() && expectedRevision_==transport.revision();
    if(!continuous) {
        performedBeat_=block.beatAtSample(transport.sampleAt(0));
        if(haveEnd_ && anchored_)beatOffset_=frame.beat-performedBeat_;
        if(haveEnd_ && frame.enabled) {
            repairTick_=block.tick();
            requested_->fetch_add(1,std::memory_order_acq_rel);pending_={};
        }
    } else if(lastGeneration_!=block.generation()) {
        performedBeat_+=block.beatAtSample(transport.sampleAt(0))-endBeat_;
    }
    if(block.externalTempoBpm() && std::abs(block.bpmAtTick(block.tick())-*block.externalTempoBpm())>1e-8) {
        if(transport.looping())repairTick_=block.loopBeginTick().value_or(block.tickAtSample(transport.loopBegin()));
        else if(!repairTick_)repairTick_=block.tick();
    }
    const auto changedIntent = [&](std::optional<double> tempo, bool reset) {
        return pendingLinkTempo_ != frame.tempo || pending_.tempo.has_value() != tempo.has_value() ||
            pending_.reset != reset || pending_.live != live ||
            (reset && pendingStart_ && pending_.boundaryTick != launchTick_) ||
            (!reset && repairTick_ && pending_.boundaryTick != *repairTick_);
    };
    const auto request=[&](std::optional<double> tempo,bool reset) {
        // Coalesce drifting estimates while the same peer intent is fresh.
        // The driver retires stale captures even while the owner warms pages.
        const bool inFlight=pending_ && prepared_.load(std::memory_order_acquire)!=pending_.serial;
        const bool intentChanged=changedIntent(tempo,reset);
        const auto captured=frame.capturedMicros.value_or(frame.audibleMicros);
        if(pending_ && !inFlight && !intentChanged && !reset && tempo &&
           captured>=pending_.capturedMicros && captured-pending_.capturedMicros<250000)
            return; // bound drift-preparation churn without delaying peer tempo changes
        if(!pending_ || prepared_.load(std::memory_order_acquire)==pending_.serial ||
           (!inFlight && !equalTempo(pending_.tempo,tempo)) || intentChanged ||
           captured<pending_.capturedMicros || captured-pending_.capturedMicros>maximumAge) {
            const auto boundary=reset && pendingStart_ ? launchTick_ : repairTick_.value_or(block.tick());
            pending_={requested_->fetch_add(1,std::memory_order_acq_rel)+1,block.generation(),captured,boundary,tempo,reset,live};
            pendingLinkTempo_=frame.tempo;
        }
        result.preparation=pending_;result.waiting=true;
    };
    if(!frame.enabled) {
        if(linked_){requested_->fetch_add(1,std::memory_order_acq_rel);pending_={};}
        pendingStart_=false;pendingStop_=false;anchored_=false;haveChange_=false;linked_=false;repairTick_.reset();
        deferredStartBeat_.reset();
        if(block.externalTempoBpm())request(std::nullopt,!transport.playing());
        if(command.transport!=LinkTransport::Keep)transport.play(command.transport==LinkTransport::Play);
        (void)block.process(io);haveEnd_=false;return result;
    }
    if(!linked_){requested_->fetch_add(1,std::memory_order_acq_rel);pending_={};linked_=true;haveChange_=false;anchored_=false;}
    const bool explicitTransport=command.transport!=LinkTransport::Keep;
    const bool follow=explicitTransport || frame.startStopSync;
    const bool newTransportChange=!haveChange_ || frame.transportChangeMicros!=lastChange_;
    if(follow && (newTransportChange || explicitTransport)) {
        haveChange_=true;lastChange_=frame.transportChangeMicros;
        const bool play=explicitTransport?command.transport==LinkTransport::Play:frame.requestedPlaying;
        // A newer Play supersedes a scheduled Stop even when playback is
        // already running. Idempotence must not retain the older intention.
        if(play && transport.playing()){pendingStart_=false;pendingStop_=false;}
        if(play && !transport.playing()) {
            if(!pendingStart_ || newTransportChange) {
                deferredStartBeat_.reset();
                launchMicros_=frame.hasLaunchTime?frame.launchMicros:frame.transportChangeMicros;
            }
            pendingLocal_=explicitTransport;
            pendingStart_=true;pendingStop_=false;
        } else if(!play) {
            pendingLocal_=explicitTransport;
            pendingStart_=false;pendingStop_=true;stopMicros_=frame.transportChangeMicros;
        }
    }
    if(!frame.startStopSync && !pendingLocal_) {
        pendingStart_=false;pendingStop_=false;
    }
    if(!pendingStart_) deferredStartBeat_.reset();
    if(pendingStart_ && !deferredStartBeat_ && frame.hasLaunchTime && frame.transportChangeMicros==lastChange_)
        launchMicros_=frame.launchMicros;
    double target=frame.tempo;
    if(transport.playing() && !pendingStart_) {
        const double nativeBeat=performedBeat_;
        if(!anchored_) {
            beatOffset_=std::round((frame.beat-nativeBeat)/quantum)*quantum;
            anchored_=true;
        }
        result.phaseErrorFrames=(frame.beat-beatOffset_-nativeBeat)*60.0/frame.tempo*rate;
        if(std::abs(result.phaseErrorFrames)>2)
            target=std::clamp(frame.tempo*(1+std::clamp(result.phaseErrorFrames/(2*rate),-.005,.005)),20.0,999.0);
    }
    const bool clockReady=block.externalTempoBpm() &&
        std::abs(*block.externalTempoBpm()-target)<1e-8 &&
        std::abs(block.bpmAtTick(block.tick())-*block.externalTempoBpm())<1e-8 &&
        (!repairTick_ || std::abs(block.bpmAtTick(*repairTick_)-target)<1e-8) &&
        (!pendingStart_ || block.constantExternalTempo());
    const double microsPerBeat=60000000.0/frame.tempo;
    const auto launchTime=[&] {
        if(!deferredStartBeat_) return launchMicros_;
        const auto delta=std::llround((*deferredStartBeat_-frame.beat)*microsPerBeat);
        return frame.audibleMicros+static_cast<std::int64_t>(delta);
    };
    const auto deferStart=[&] {
        // Keep the missed boundary's phase. Later SDK captures may keep
        // returning the original launch time, so retain the new beat here.
        const auto beat=deferredStartBeat_.value_or(
            frame.beat+static_cast<double>(launchMicros_-frame.audibleMicros)/microsPerBeat);
        const auto quanta=std::floor(std::max(0.0,frame.beat-beat)/quantum)+1.0;
        deferredStartBeat_=beat+quanta*quantum;
    };
    if(pendingStart_ && static_cast<double>(frame.audibleMicros-launchTime())*rate/1000000.0>=0.5)
        deferStart();
    if(!clockReady) {
        if(pendingStart_ && offsetAt(launchTime(),frame.audibleMicros,rate,io.frames)<io.frames)
            deferStart();
        request(target,pendingStart_);
    } else if(pending_) {
        const bool reverted = changedIntent(target,pendingStart_) || !equalTempo(pending_.tempo,target);
        if(reverted) requested_->fetch_add(1,std::memory_order_acq_rel);
        if(reverted || prepared_.load(std::memory_order_acquire)==pending_.serial) {
            pending_={};
            repairTick_.reset();
        } else if(pendingStart_ && pending_.reset) {
            // The clock can already be ready while a deferred start is still
            // warming its source pages. Keep its packet in the owner mailbox.
            request(target,true);
        }
    }
    if(!result.valid){silence(io);return result;}

    std::int32_t cursor=0;
    const auto render=[&](std::int32_t end) {
        if(end<=cursor)return;
        if(transport.playing()) {
            if(transport.looping()) {
                const auto frames=end-cursor;
                const bool wraps=transport.contiguousFrames(0,frames)<frames ||
                    transport.sampleAt(frames)==transport.loopBegin();
                const auto begin=block.loopBeginTick().value_or(block.tickAtSample(transport.loopBegin()));
                if(wraps && block.externalTempoBpm() &&
                   std::abs(block.bpmAtTick(begin)-*block.externalTempoBpm())>1e-8)
                    repairTick_=begin;
            }
            const auto frames=static_cast<std::int64_t>(end-cursor);
            const auto first=transport.contiguousFrames(0,frames);
            const auto sample=transport.sampleAt(0);
            if(sample<=std::numeric_limits<std::int64_t>::max()-first)
                performedBeat_+=block.beatAtSample(sample+first)-block.beatAtSample(sample);
            const auto remaining=frames-first;
            if(remaining>0 && transport.looping()) {
                const auto begin=transport.loopBegin(),length=transport.loopEnd()-begin;
                if(length>0) {
                    const auto cycles=remaining/length,tail=remaining%length;
                    const auto beginBeat=block.beatAtSample(begin);
                    performedBeat_+=static_cast<double>(cycles)*(block.beatAtSample(transport.loopEnd())-beginBeat);
                    performedBeat_+=block.beatAtSample(begin+tail)-beginBeat;
                }
            }
        }
        AudioIoSlice slice(io,cursor,end-cursor);
        if(slice.valid())(void)block.process(slice.io());
        cursor=end;
    };
    if(pendingStart_ && clockReady) {
        const auto offset=offsetAt(launchTime(),frame.audibleMicros,rate,io.frames);
        if(offset<io.frames) {
            render(offset);
            Transport launch=transport;launch.locate(block.sampleAtTick(launchTick_));launch.play();
            if(block.sourcesReady(launch,io.frames-offset)) {
                transport.locate(launch.position());transport.play();
                performedBeat_=static_cast<double>(launchTick_)/ppq;
                beatOffset_=frame.beat+(static_cast<double>(offset)/rate)*frame.tempo/60.0-performedBeat_;
                anchored_=true;pendingStart_=false;deferredStartBeat_.reset();result.started=true;result.startOffset=offset;
                requested_->fetch_add(1,std::memory_order_acq_rel);pending_={};
                result.preparation={};result.waiting=false;
            } else {
                deferStart();
                request(target,true);
            }
        }
    }
    if(pendingStop_) {
        const auto offset=offsetAt(stopMicros_,frame.audibleMicros,rate,io.frames);
        if(offset<io.frames) {
            render(offset);transport.play(false);pendingStop_=false;
            anchored_=false;result.stopped=true;result.stopOffset=offset;
        }
    }
    render(io.frames);
    expectedSample_=transport.position();expectedRevision_=transport.revision();
    endBeat_=block.beatAtSample(transport.sampleAt(0));lastGeneration_=block.generation();haveEnd_=true;
    result.waiting=result.waiting || pendingStart_;
    return result;
}
bool LinkPlayback::prepare(const Store& store,const Preparation& packet,std::int64_t nowMicros) {
    if(audio::onAudioThread)return false;
    const auto clockFor=[&](const Preparation& candidate) {
        return candidate.live?link_.clockMicros():nowMicros;
    };
    const auto fresh=[&](const Preparation& candidate,std::int64_t clock) {
        return candidate && clock>=-clockLimit && clock<=clockLimit &&
            candidate.capturedMicros>=-clockLimit && candidate.capturedMicros<=clockLimit &&
            clock>=candidate.capturedMicros && clock-candidate.capturedMicros<=maximumAge &&
            requested_->load(std::memory_order_acquire)==candidate.serial &&
            prepared_.load(std::memory_order_acquire)!=candidate.serial;
    };
    const auto retire=[&] {
        if(ownerPreparation_ && !fresh(*ownerPreparation_,clockFor(*ownerPreparation_))) {
            session_.cancelExternalTempo(ownerPreparation_->serial);
            ownerPreparation_.reset();
        }
    };
    retire();
    const auto steadyNow=std::chrono::steady_clock::now();
    const auto clock=clockFor(packet);
    if(!fresh(packet,clock))return false;
    std::optional<std::chrono::steady_clock::time_point> workerDeadline;
    if(packet.live)workerDeadline=steadyNow+std::chrono::microseconds(maximumAge-(clock-packet.capturedMicros));
    const auto workerGuard=[requested=requested_,serial=packet.serial,workerDeadline] {
        return requested->load(std::memory_order_acquire)==serial &&
            (!workerDeadline || std::chrono::steady_clock::now()<=*workerDeadline);
    };
    ownerPreparation_=packet;
    const auto guard=[&] { return fresh(packet,clockFor(packet)); };
    if(!session_.pollExternalTempo(store,packet.tempo,packet.boundaryTick,packet.reset,packet.serial,guard,workerGuard)) {
        retire();
        return false;
    }
    ownerPreparation_.reset();
    prepared_.store(packet.serial,std::memory_order_release);
    return true;
}
} // namespace adi::engine
