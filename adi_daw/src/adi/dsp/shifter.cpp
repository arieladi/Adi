/*
 * sst-effects - an open source library of audio effects
 * built by Surge Synth Team.
 *
 * Copyright 2018-2023, various authors, as described in the GitHub
 * transaction log.
 *
 * sst-effects is released under the GNU General Public Licence v3
 * or later (GPL-3.0-or-later). The license is found in the "LICENSE"
 * file in the root of this repository, or at
 * https://www.gnu.org/licenses/gpl-3.0.en.html
 *
 * The majority of these effects at initiation were factored from
 * Surge XT, and so git history prior to April 2023 is found in the
 * surge repo, https://github.com/surge-synthesizer/surge
 *
 * All source in sst-effects available at
 * https://github.com/surge-synthesizer/sst-effects
 */

// SPDX-License-Identifier: GPL-3.0-or-later
// Freq mode adapts Surge Synth Team's sst-effects FreqShiftMod analytic
// modulation (2018-2023, GPL-3-or-later); scalar Hilbert header retains its
// upstream notices. Pitch, modulation and Live-style controls are ADI code.
#include "adi/dsp/shifter.hpp"
#include "adi/dsp/shifter_hilbert.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <stdexcept>
#include <vector>
namespace adi::dsp {
namespace {
constexpr double pi=std::numbers::pi;
double wrap(double x) noexcept {return x-std::floor(x);}
/// Recursive states settle on exact zero instead of decaying into subnormals.
double clean(double x) noexcept {return std::abs(x)<1e-30?0:x;}
struct Ramp {
    double current=0,target=0,step=0;
    std::size_t remaining=0;
    void snap(double v) noexcept {current=target=v;step=0;remaining=0;}
    void set(double v,std::size_t samples) noexcept {
        if(v==target)return;
        target=v;
        if(samples<=1){snap(v);return;}
        remaining=samples;
        step=(target-current)/static_cast<double>(samples);
    }
    double next() noexcept {
        if(remaining>0){
            if(--remaining==0)current=target;
            else current+=step;
        }
        return current;
    }
};

struct CrossfadeDelay {
    std::vector<float> buf;
    std::size_t write=0;
    double curDelay=0,fromDelay=0,toDelay=0,fade=1;
    bool initialized=false;
    void prepare(std::size_t capacity){
        buf.assign(capacity,0.f);
        write=0;curDelay=fromDelay=toDelay=0;fade=1;initialized=false;
    }
    void writeCurrent(float v) noexcept {buf[write]=v;}
    void advance() noexcept {write=(write+1)%buf.size();}
    double readAt(double delaySamples) const noexcept {
        const auto size=buf.size();
        const double clamped=std::clamp(delaySamples,0.0,static_cast<double>(size-2));
        const auto offset=static_cast<std::size_t>(clamped);
        const double frac=clamped-static_cast<double>(offset);
        const auto at=(write+size-offset)%size;
        const auto next=(at+size-1)%size;
        return static_cast<double>(buf[at])*(1.0-frac)+static_cast<double>(buf[next])*frac;
    }
    double readSmoothed(double targetDelay,double fadeStep) noexcept {
        if(!initialized){
            curDelay=fromDelay=toDelay=targetDelay;
            fade=1.0;initialized=true;
            return readAt(curDelay);
        }
        if(fade>=1.0){
            if(std::abs(targetDelay-curDelay)>1e-6){
                fromDelay=curDelay;toDelay=targetDelay;fade=0.0;
            }else{
                return readAt(curDelay);
            }
        }
        fade=std::min(1.0,fade+fadeStep);
        const double w=0.5*(1.0-std::cos(pi*fade));
        const double out=(1.0-w)*readAt(fromDelay)+w*readAt(toDelay);
        if(fade>=1.0)curDelay=toDelay;
        return out;
    }
};

// WSOLA correlation-aligned dual-grain pitch shifter with 4-point cubic Hermite
// interpolation. At unison it rests on a single clean read at Window/2 (matching
// the reported latency of ADR-0283 d13); Window changes and returns to unison
// crossfade over kRestSeconds without clicks or comb artifacts.
struct Pitch {
    static constexpr double kRestSeconds=0.020;
    std::vector<float> line;
    std::size_t write=0;
    double phase=0.5,rest=0;
    std::array<double,2> delay{0.0,0.0};
    double restDelay=0,fadeFromDelay=0,fadeToDelay=0,fadePos=1.0;
    bool resting=true,initialized=false;

    void prepare(double maximumWindow){
        // Hold 3x max window plus correlation template margin so arbitrary pitch
        // sweeps and WSOLA searches always stay strictly within past samples.
        const auto cap=static_cast<std::size_t>(std::ceil(3.0*maximumWindow))+1024;
        line.assign(cap,0.f);
        write=0;phase=0.5;rest=0;
        delay={0.0,0.0};
        restDelay=fadeFromDelay=fadeToDelay=0.0;
        fadePos=1.0;resting=true;initialized=false;
    }

    double readHermite(double d) const noexcept {
        const auto size=line.size();
        const double clamped=std::clamp(d,2.0,static_cast<double>(size-4));
        const double whole=std::floor(clamped);
        const double t=clamped-whole;
        const auto dInt=static_cast<std::size_t>(whole);
        const auto i0=(write+size-dInt)%size;
        if(t==0.0)return static_cast<double>(line[i0]);
        const auto im1=(i0+1)%size;
        const auto i1=(i0+size-1)%size;
        const auto i2=(i0+size-2)%size;
        const double ym1=line[im1],y0=line[i0],y1=line[i1],y2=line[i2];
        const double c1=0.5*(y1-ym1);
        const double c2=ym1-2.5*y0+2.0*y1-0.5*y2;
        const double c3=0.5*(y2-ym1)+1.5*(y0-y1);
        return ((c3*t+c2)*t+c1)*t+y0;
    }

    double templateDiff(std::size_t refIdx,std::size_t candIdx,std::size_t len,std::size_t stride) const noexcept {
        const auto size=line.size();
        double err=0.0;
        std::size_t r=refIdx,c=candIdx;
        for(std::size_t k=0;k<len;k+=stride){
            const double diff=static_cast<double>(line[r])-static_cast<double>(line[c]);
            err+=diff*diff;
            r=(r+size-stride)%size;
            c=(c+size-stride)%size;
        }
        return err;
    }

    void alignGrain(std::size_t grain,double ratio,double windowSamples,double sampleRate) noexcept {
        const auto size=line.size();
        const double searchLen=std::min(windowSamples*0.45,sampleRate*0.022);
        const double sweep=std::max(32.0,windowSamples-searchLen);
        const double dMin=ratio>1.0?sweep+3.0:35.0;
        const double dMax=dMin+searchLen;
        const double dMid=0.5*(dMin+dMax);
        const auto tmpl=std::clamp(static_cast<std::size_t>(windowSamples*0.25),std::size_t{48},std::size_t{256});
        const std::size_t other=1-grain;
        const double maxSafeD=static_cast<double>(size-tmpl-8);
        const double refD=std::clamp(delay[other],3.0,maxSafeD);
        const auto refIdx=(write+size-static_cast<std::size_t>(std::llround(refD)))%size;

        double refEnergy=0.0;
        {
            std::size_t r=refIdx;
            for(std::size_t k=0;k<tmpl;k+=4){
                const double v=line[r];
                refEnergy+=v*v;
                r=(r+size-4)%size;
            }
        }
        if(refEnergy<1e-12){
            delay[grain]=dMid;
            return;
        }

        const auto lo=static_cast<std::size_t>(std::ceil(dMin));
        const auto hi=static_cast<std::size_t>(std::min(std::floor(dMax),maxSafeD));
        if(lo>=hi){
            delay[grain]=dMid;
            return;
        }
        const std::size_t coarseStep=searchLen>300.0?4u:2u;
        const std::size_t coarseTmplStep=4u;
        std::size_t bestLag=lo;
        double bestErr=1e300;
        for(std::size_t lag=lo;lag<=hi;lag+=coarseStep){
            const auto candIdx=(write+size-lag)%size;
            const double err=templateDiff(refIdx,candIdx,tmpl,coarseTmplStep);
            if(err<bestErr){bestErr=err;bestLag=lag;}
        }

        const std::size_t fineLo=bestLag>lo+coarseStep?bestLag-coarseStep:lo;
        const std::size_t fineHi=std::min(hi,bestLag+coarseStep);
        const std::size_t fineTmplStep=tmpl>128u?2u:1u;
        bestErr=1e300;
        std::size_t fineBest=bestLag;
        for(std::size_t lag=fineLo;lag<=fineHi;++lag){
            const auto candIdx=(write+size-lag)%size;
            const double err=templateDiff(refIdx,candIdx,tmpl,fineTmplStep);
            if(err<bestErr){bestErr=err;fineBest=lag;}
        }

        double bestD=static_cast<double>(fineBest);
        if(fineBest>lo && fineBest<hi){
            const double ePrev=templateDiff(refIdx,(write+size-(fineBest-1))%size,tmpl,fineTmplStep);
            const double eNext=templateDiff(refIdx,(write+size-(fineBest+1))%size,tmpl,fineTmplStep);
            const double denom=ePrev-2.0*bestErr+eNext;
            if(denom>1e-18){
                const double frac=std::clamp(0.5*(ePrev-eNext)/denom,-0.5,0.5);
                bestD+=frac;
            }
        }
        delay[grain]=std::clamp(bestD,dMin,dMax);
    }

    double liveGrains() const noexcept {
        const double g0=std::sin(pi*phase);
        const double g1=std::sin(pi*wrap(phase+0.5));
        return g0*g0*readHermite(delay[0])+g1*g1*readHermite(delay[1]);
    }

    float sample(float in,double ratio,double windowSamples,double sampleRate,double restStep) noexcept {
        line[write]=in;
        const double targetRestDelay=windowSamples*0.5;
        if(!initialized){
            restDelay=fadeFromDelay=fadeToDelay=targetRestDelay;
            delay={targetRestDelay,targetRestDelay};
            phase=0.5;rest=0.0;fadePos=1.0;resting=true;initialized=true;
        }
        if(fadePos>=1.0){
            if(std::abs(targetRestDelay-restDelay)>1e-9){
                fadeFromDelay=restDelay;fadeToDelay=targetRestDelay;fadePos=0.0;
            }
        }else{
            fadePos=std::min(1.0,fadePos+restStep);
            if(fadePos>=1.0)restDelay=fadeToDelay;
        }
        const auto readRest=[&]() noexcept -> double {
            if(fadePos>=1.0)return readHermite(restDelay);
            const double w=0.5*(1.0-std::cos(pi*fadePos));
            return (1.0-w)*readHermite(fadeFromDelay)+w*readHermite(fadeToDelay);
        };

        const bool isUnison=std::abs(ratio-1.0)<1e-12;
        double out=0.0;
        if(isUnison){
            if(resting){
                out=readRest();
                const double synced=fadePos>=1.0?restDelay:fadeToDelay;
                delay={synced,synced};
                phase=0.5;
            }else{
                rest=std::min(1.0,rest+restStep);
                const double w=0.5*(1.0-std::cos(pi*rest));
                out=(1.0-w)*liveGrains()+w*readRest();
                if(rest>=1.0){
                    resting=true;rest=0.0;phase=0.5;
                    const double synced=fadePos>=1.0?restDelay:fadeToDelay;
                    delay={synced,synced};
                }
            }
        }else{
            if(resting){
                const bool fadingWindow=fadePos<1.0;
                const double startD=fadingWindow?fadeToDelay:restDelay;
                phase=0.5;
                delay[0]=startD;
                alignGrain(1,ratio,windowSamples,sampleRate);
                resting=false;
                rest=fadingWindow?std::max(0.0,1.0-restStep):0.0;
            }else if(rest>0.0){
                rest=std::max(0.0,rest-restStep);
            }
            if(rest>0.0){
                const double w=0.5*(1.0-std::cos(pi*rest));
                out=(1.0-w)*liveGrains()+w*readRest();
            }else{
                out=liveGrains();
            }
            const double searchLen=std::min(windowSamples*0.45,sampleRate*0.022);
            const double sweep=std::max(32.0,windowSamples-searchLen);
            const double prev0=phase;
            const double prev1=wrap(phase+0.5);
            double effectiveSweep=sweep;
            if(ratio>1.0){
                const double rem0=1.0-prev0;
                const double rem1=1.0-prev1;
                if(rem0>1e-6)effectiveSweep=std::min(effectiveSweep,std::max(32.0,(delay[0]-3.0)/rem0));
                if(rem1>1e-6)effectiveSweep=std::min(effectiveSweep,std::max(32.0,(delay[1]-3.0)/rem1));
            }
            const double step=std::abs(1.0-ratio)/effectiveSweep;
            const double maxD=static_cast<double>(line.size()-4);
            delay[0]=std::clamp(delay[0]+(1.0-ratio),2.0,maxD);
            delay[1]=std::clamp(delay[1]+(1.0-ratio),2.0,maxD);
            phase=wrap(phase+step);
            if(prev0+step>=1.0)alignGrain(0,ratio,windowSamples,sampleRate);
            if(prev1+step>=1.0)alignGrain(1,ratio,windowSamples,sampleRate);
        }
        write=(write+1)%line.size();
        return static_cast<float>(out);
    }

    void feed(float in,double windowSamples) noexcept {
        line[write]=in;
        const double targetRestDelay=windowSamples*0.5;
        restDelay=fadeFromDelay=fadeToDelay=targetRestDelay;
        delay={targetRestDelay,targetRestDelay};
        phase=0.5;rest=0.0;fadePos=1.0;resting=true;initialized=true;
        write=(write+1)%line.size();
    }
};

struct Lane {
    shifter_detail::HilbertTransformMonoFloat hilbert;
    Pitch pitch;
    CrossfadeDelay delay,dry;
    double oscillator=0,lfo=0,randPhase=0,envelope=0,tone=0,randomFrom=0,randomTo=0,widthRandomFrom=0,widthRandomTo=0,lastWet=0,modeFromWet=0;
    std::uint32_t random=0x12345678u,widthRandom=0x9E3779B9u;
    bool randInit=false;
};
}
struct Shifter::State {
    std::array<double,Count> p{};
    std::array<Lane,2> lanes;
    double rate=48000,bpm=120,noteTarget=60,noteCurrent=60,bendValue=0;
    std::uint64_t clock=0;  // samples since prepare: the Hilbert states settle on every 64th
    std::size_t rampSamples=384;
    Ramp smCoarse,smFine,smSpread,smWide,smDelayOn,smFeedback,smTone,smLfoAmount,smEnvOn,smEnvAmount,smDriveOn,smDrive,smMix;
    int activeMode=0;
    double modeFade=1.0;
    bool prepared=false,smoothedInit=false;
    State(){for(int i=0;i<Count;++i)p[static_cast<std::size_t>(i)]=ranges[i].initial;}
    double window()const noexcept {return p[Window]*rate/1000.0;}
};
Shifter::Shifter():state_(std::make_unique<State>()){}
Shifter::~Shifter()=default;
void Shifter::prepare(double rate){
    auto& s=*state_;s.rate=std::isfinite(rate)&&rate>0?rate:48000;
    s.rampSamples=static_cast<std::size_t>(std::max<long>(1L,std::lround(0.008*s.rate)));
    const auto dryCap=static_cast<std::size_t>(std::ceil(ranges[Window].high*s.rate/2000.0))+64;
    const auto delayCap=static_cast<std::size_t>(s.rate*30)+4;
    for(std::size_t c=0;c<2;++c){auto& l=s.lanes[c];
        l.hilbert.setSampleRate(static_cast<float>(s.rate));
        l.pitch.prepare(ranges[Window].high*s.rate/1000.0);
        l.delay.prepare(delayCap);
        l.dry.prepare(dryCap);
        l.oscillator=l.lfo=l.randPhase=l.envelope=l.tone=l.randomFrom=l.randomTo=l.widthRandomFrom=l.widthRandomTo=l.lastWet=l.modeFromWet=0;
        l.random=0x12345678u;l.widthRandom=0x9E3779B9u;l.randInit=false;
    }
    s.noteCurrent=s.noteTarget;s.clock=0;s.modeFade=1.0;
    s.activeMode=static_cast<int>(std::round(s.p[Mode]));
    s.smoothedInit=false;s.prepared=true;
}
void Shifter::set(Param p,double value) noexcept {
    if(p<0 || p>=Count || !std::isfinite(value))return;
    state_->p[static_cast<std::size_t>(p)]=std::clamp(value,ranges[p].low,ranges[p].high);
}
void Shifter::tempo(double bpm) noexcept {if(std::isfinite(bpm))state_->bpm=std::clamp(bpm,20.,999.);}
void Shifter::note(double n,double velocity) noexcept {if(std::isfinite(n)&&velocity>0)state_->noteTarget=std::clamp(n,0.,127.);}
void Shifter::bend(double v) noexcept {if(std::isfinite(v))state_->bendValue=std::clamp(v,-1.,1.);}
// ADR-0283 d13 / SC-603: Pitch mode reports its half-Window delay so track delay
// compensation lines the track up; Freq and Ring modes report zero latency.
int Shifter::latency()const noexcept{
    const auto& s=*state_;
    const int mode=static_cast<int>(std::round(s.p[Mode]));
    if(mode!=0)return 0;
    return static_cast<int>(std::lround(s.p[Window]*s.rate/2000.0));
}
void Shifter::process(const float* inL,const float* inR,float* outL,float* outR,std::size_t frames) noexcept {
    auto& s=*state_;auto& p=s.p;
    if(!s.prepared){std::fill(outL,outL+frames,0.f);std::fill(outR,outR+frames,0.f);return;}
    if(frames==0)return;
    const int mode=static_cast<int>(std::round(p[Mode]));
    if(!s.smoothedInit){
        s.smCoarse.snap(p[Coarse]);
        s.smFine.snap(p[Fine]);
        s.smSpread.snap(p[Spread]);
        s.smWide.snap(p[Wide]>=0.5?1.0:0.0);
        s.smDelayOn.snap(p[Delay]>=0.5?1.0:0.0);
        s.smFeedback.snap(p[Feedback]/100.0);
        s.smTone.snap(p[Tone]);
        s.smLfoAmount.snap(p[LfoAmount]);
        s.smEnvOn.snap(p[EnvOn]>=0.5?1.0:0.0);
        s.smEnvAmount.snap(p[EnvAmount]);
        s.smDriveOn.snap(p[DriveOn]>=0.5?1.0:0.0);
        s.smDrive.snap(p[Drive]);
        s.smMix.snap(p[Mix]/100.0);
        s.activeMode=mode;
        s.modeFade=1.0;
        s.smoothedInit=true;
    }else{
        const auto n=s.rampSamples;
        s.smCoarse.set(p[Coarse],n);
        s.smFine.set(p[Fine],n);
        s.smSpread.set(p[Spread],n);
        s.smWide.set(p[Wide]>=0.5?1.0:0.0,n);
        s.smDelayOn.set(p[Delay]>=0.5?1.0:0.0,n);
        s.smFeedback.set(p[Feedback]/100.0,n);
        s.smTone.set(p[Tone],n);
        s.smLfoAmount.set(p[LfoAmount],n);
        s.smEnvOn.set(p[EnvOn]>=0.5?1.0:0.0,n);
        s.smEnvAmount.set(p[EnvAmount],n);
        s.smDriveOn.set(p[DriveOn]>=0.5?1.0:0.0,n);
        s.smDrive.set(p[Drive],n);
        s.smMix.set(p[Mix]/100.0,n);
        if(mode!=s.activeMode){
            s.activeMode=mode;
            s.modeFade=0.0;
            for(auto& l:s.lanes)l.modeFromWet=l.lastWet;
        }
    }
    const double lfoHz=p[LfoSync]>=0.5?s.bpm/(60.0*p[LfoBeats]):p[LfoRate];
    const double delaySeconds=p[DelaySync]>=0.5?60.0*p[DelayBeats]/s.bpm:p[DelayRate]/1000.0;
    const double targetDelaySamples=std::min(s.rate*29.0,delaySeconds*s.rate);
    const double windowSamples=s.window();
    const double targetDryDelay=mode==0?windowSamples*0.5:0.0;
    const double restStep=1.0/(Pitch::kRestSeconds*s.rate);
    const double modeFadeStep=1.0/static_cast<double>(s.rampSamples);

    for(std::size_t frame=0;frame<frames;++frame){
        const double coarseVal=s.smCoarse.next();
        const double fineVal=s.smFine.next();
        const double spreadVal=s.smSpread.next();
        const double wideGain=s.smWide.next();
        const double delayGain=s.smDelayOn.next();
        const double feedbackVal=s.smFeedback.next();
        const double toneHz=s.smTone.next();
        const double lfoAmountVal=s.smLfoAmount.next();
        const double envGain=s.smEnvOn.next();
        const double envAmountVal=s.smEnvAmount.next();
        const double driveGain=s.smDriveOn.next();
        const double driveDb=s.smDrive.next();
        const double mixVal=s.smMix.next();
        const double toneAlpha=1.0-std::exp(-2.0*pi*std::min(toneHz,s.rate*0.45)/s.rate);
        const double driveLinear=driveGain>0.0?std::pow(10.0,driveDb/20.0):1.0;
        if(s.modeFade<1.0)s.modeFade=std::min(1.0,s.modeFade+modeFadeStep);
        const double modeWeight=s.modeFade<1.0?0.5*(1.0-std::cos(pi*s.modeFade)):1.0;

        const double glide=p[Glide]<=0?1.0:1.0-std::exp(-1000.0/(p[Glide]*s.rate));
        s.noteCurrent+=(s.noteTarget-s.noteCurrent)*glide;
        if(std::abs(s.noteTarget-s.noteCurrent)<1e-12){s.noteCurrent=s.noteTarget;}
        double leftRandom=0;
        // A non-finite sample enters as silence, and a finite one is bounded
        // at 1e6 (120 dB over full scale): the pitch, delay and dry lines
        // would keep a NaN for good, and near the float's limit the Hilbert
        // filters' products overflow into one.
        const auto finite=[](float v){return std::isfinite(v)?std::clamp(v,-1e6f,1e6f):0.f;};
        const std::array<float,2> inputs{finite(inL[frame]),finite(inR[frame])};
        for(std::size_t channel=0;channel<2;++channel){auto& l=s.lanes[channel];
            const double input=inputs[channel];
            l.dry.writeCurrent(static_cast<float>(input));
            const double dry=l.dry.readSmoothed(targetDryDelay,restStep);
            l.dry.advance();

            const int shape=static_cast<int>(std::round(p[LfoShape]));
            const double speed=lfoHz*(shape<8 && channel==1 && p[StereoMode]>=0.5 && p[StereoMode]<1.5?1.0+p[Spin]/100.0:1.0);
            l.lfo=wrap(l.lfo+speed/s.rate);
            const double rawPhase=wrap(l.lfo+(p[LfoSync]>=0.5?p[Offset]/360.0:0.0)+(channel==1 && p[StereoMode]<0.5?p[Phase]/360.0:0.0));
            const bool randomStepped=l.randInit && (l.randPhase-rawPhase>0.5);
            l.randPhase=rawPhase;
            l.randInit=true;
            if(randomStepped){
                l.randomFrom=l.randomTo;
                l.random^=l.random<<13;l.random^=l.random>>17;l.random^=l.random<<5;
                l.randomTo=2.0*static_cast<double>(l.random)/4294967295.0-1.0;
                l.widthRandomFrom=l.widthRandomTo;
                l.widthRandom^=l.widthRandom<<13;l.widthRandom^=l.widthRandom>>17;l.widthRandom^=l.widthRandom<<5;
                l.widthRandomTo=2.0*static_cast<double>(l.widthRandom)/4294967295.0-1.0;
            }
            double phase=rawPhase;
            if(shape<8){
                const double duty=p[Duty]/100.0;
                phase=phase<duty?phase/(2.0*duty):0.5+(phase-duty)/(2.0*(1.0-duty));
            }
            double modulation=std::sin(2.0*pi*phase);
            const double triangle=1.0-4.0*std::abs(phase-0.5);
            if(shape==1)modulation=triangle;
            if(shape==2)modulation=std::sin(triangle*pi/2.0);
            if(shape==3 || shape==4){const double steps=shape==3?8.0:16.0;modulation=std::round(triangle*steps)/steps;}
            if(shape==5)modulation=2.0*phase-1.0;
            if(shape==6)modulation=1.0-2.0*phase;
            if(shape==7)modulation=phase<0.5?1.0:-1.0;
            if(shape>=8){
                modulation=shape==8?l.randomFrom+(l.randomTo-l.randomFrom)*phase:l.randomTo;
                if(channel==0)leftRandom=modulation;
                else if(p[StereoMode]>=1.5){
                    const double w=p[Width]/100.0;
                    const double indep=shape==8?l.widthRandomFrom+(l.widthRandomTo-l.widthRandomFrom)*phase:l.widthRandomTo;
                    modulation=leftRandom*(1.0-w)+indep*w;
                }
            }
            const double target=std::abs(input);
            const double time=target>l.envelope?p[Attack]:p[Release];
            l.envelope+=(target-l.envelope)*(1.0-std::exp(-1000.0/(s.rate*time)));
            if(l.envelope<1e-30){l.envelope=0;}

            // Wide gates Spread: when Wide is off, Spread applies zero shift on both channels.
            // When Wide is on, left gets +Spread and right gets -Spread.
            const double spreadSigned=wideGain*spreadVal*(channel==1?-1.0:1.0);
            const double tunedNote=s.noteCurrent+s.bendValue*p[BendRange];
            double shift=0.0;
            if(mode==0){
                const double motion=lfoAmountVal*modulation+envGain*envAmountVal*l.envelope;
                if(p[MidiMode]>=0.5)shift=(tunedNote-60.0)+spreadSigned/100.0+motion;
                else shift=coarseVal+(fineVal+spreadSigned)/100.0+motion;
            }else{
                const double motion=freqLfoAmountHz(lfoAmountVal)*modulation+envGain*freqEnvAmountHz(envAmountVal)*l.envelope;
                if(p[MidiMode]>=0.5)shift=440.0*std::exp2((tunedNote-69.0)/12.0)+spreadSigned+motion;
                else if(mode==1)shift=freqCoarseHz(coarseVal)+fineHz(fineVal)+spreadSigned+motion;
                else shift=ringCoarseHz(coarseVal)+fineHz(fineVal)+spreadSigned+motion;
            }

            const double delayed=l.delay.readSmoothed(targetDelaySamples,restStep);
            l.tone=clean(l.tone+(delayed-l.tone)*toneAlpha);
            const double feed=input+delayGain*l.tone*feedbackVal;
            double wet=0.0;
            if(mode==0){
                const double ratio=shift==0.0?1.0:std::exp2(std::clamp(shift,-48.0,48.0)/12.0);
                wet=l.pitch.sample(static_cast<float>(feed),ratio,windowSamples,s.rate,restStep);
            }else{
                l.pitch.feed(static_cast<float>(feed),windowSamples);
                const double minHz=mode==2?0.0:-s.rate*0.45;
                const double oscHz=std::clamp(shift,minHz,s.rate*0.45);
                l.oscillator=wrap(l.oscillator+oscHz/s.rate);
                if(mode==1){
                    const auto [re,im]=l.hilbert.stepPair(static_cast<float>(feed));
                    wet=re*std::cos(2.0*pi*l.oscillator)+im*std::sin(2.0*pi*l.oscillator);
                }else{
                    const double ringOut=feed*std::sin(2.0*pi*l.oscillator);
                    if(driveGain>0.0){
                        const double driven=std::tanh(ringOut*driveLinear);
                        wet=ringOut+(driven-ringOut)*driveGain;
                    }else{
                        wet=ringOut;
                    }
                }
            }
            l.delay.writeCurrent(static_cast<float>(clean(wet)));
            l.delay.advance();
            wet=wet+(delayed-wet)*delayGain;
            if(s.modeFade<1.0)wet=l.modeFromWet+(wet-l.modeFromWet)*modeWeight;
            l.lastWet=wet;
            const float output=static_cast<float>(dry+(wet-dry)*mixVal);
            if(channel==0)outL[frame]=output;else outR[frame]=output;
        }
        // The vendored Hilbert all-pass states settle on every 64th sample
        // since prepare: a grid of absolute positions, so where the host cuts
        // its blocks never changes a sample (a found defect at block ends).
        if((++s.clock&63u)==0){
            for(auto& l:s.lanes){
                for(auto& row:l.hilbert.allpass){
                    for(auto& bq:row){
                        if(std::abs(bq.reg0)<1e-30f){bq.reg0=0.f;}
                        if(std::abs(bq.reg1)<1e-30f){bq.reg1=0.f;}
                    }
                }
            }
        }
    }
}
}
