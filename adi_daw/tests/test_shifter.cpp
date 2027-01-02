// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/dsp/shifter.hpp"
#include "adi/dsp/spectrum.hpp"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numbers>
#include <limits>
#include <vector>
namespace { bool counting=false; std::size_t allocations=0; }
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(counting) ++allocations;
}


namespace {
using S=adi::dsp::Shifter;
int checks=0,failures=0;
void check(bool c,const char* t){++checks;if(!c){++failures;std::printf("FAIL %s\n",t);}}
std::vector<float> tone(double hz,std::size_t n=131072){std::vector<float> a(n);for(std::size_t i=0;i<n;++i)a[i]=static_cast<float>(0.3*std::sin(2*std::numbers::pi*hz*static_cast<double>(i)/48000));return a;}
std::vector<float> render(S& s,const std::vector<float>& in,std::size_t block=64){std::vector<float> l(in.size()),r(in.size());for(std::size_t i=0;i<in.size();i+=block)s.process(in.data()+i,in.data()+i,l.data()+i,r.data()+i,std::min(block,in.size()-i));return l;}
double bin(const std::vector<float>& x,double hz){std::complex<double> z=0,ph=1,step=std::polar(1.,-2*std::numbers::pi*hz/48000);for(std::size_t i=x.size()/2;i<x.size();++i){z+=static_cast<double>(x[i])*ph;ph*=step;}return 4*std::abs(z)/static_cast<double>(x.size());}
double fftPeak(const std::vector<float>& x,double hz){adi::dsp::Spectrum fft(65536);std::vector<float> bins(32769);fft.analyse(std::span<const float>(x).last(65536),bins);const int center=static_cast<int>(hz*65536/48000);int at=center;for(int i=center-8;i<=center+8;++i)if(bins[static_cast<std::size_t>(i)]>bins[static_cast<std::size_t>(at)])at=i;
 const double a=std::log(std::max(1e-20f,bins[static_cast<std::size_t>(at-1)])),b=std::log(std::max(1e-20f,bins[static_cast<std::size_t>(at)])),c=std::log(std::max(1e-20f,bins[static_cast<std::size_t>(at+1)]));return (at+0.5*(a-c)/(a-2*b+c))*48000/65536;}
void measured(){const auto input=tone(1000);
 for(double cents:{-1200.,-700.,13.,700.,1200.}){S s;s.prepare(48000);s.set(S::Fine,cents-std::floor(cents/100)*100);s.set(S::Coarse,std::floor(cents/100));auto out=render(s,input);const double expected=1000*std::exp2(cents/1200),found=fftPeak(out,expected),error=1200*std::log2(found/expected);std::printf("METRIC pitch %.0f cents: %.5f Hz error %.4f cents\n",cents,found,error);check(std::abs(error)<2,"FFT pitch error below 2 cents");check(bin(out,expected)>0.03,"pitch produces energy at expected frequency");}
 const double freq250=24.0*std::log(1.0+250.0/10.0)/std::log(501.0);
 const double ring250=-24.0+48.0*std::log(250.0/10.0)/std::log(500.0);
 S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::Coarse,freq250);auto freq=render(s,input);check(bin(freq,1250)>0.25,"Freq translates 1 kHz upward by 250 Hz");check(bin(freq,750)<0.01,"Freq rejects opposite sideband");
 s.prepare(48000);s.set(S::Mode,2);s.set(S::Coarse,ring250);auto ring=render(s,input);check(bin(ring,750)>0.14 && bin(ring,1250)>0.14,"Ring produces sum and difference");s.set(S::DriveOn,1);s.set(S::Drive,24);auto driven=render(s,input);check(bin(driven,2250)>bin(ring,2250)+0.01,"Ring Drive creates distortion harmonics");
 s.prepare(48000);s.set(S::Mode,1);s.set(S::DriveOn,0);s.set(S::MidiMode,1);s.note(69,100);auto midi=render(s,input);check(bin(midi,1440)>0.25,"MIDI note tunes Freq carrier");s.bend(1);s.set(S::BendRange,12);auto bend=render(s,input);check(bin(bend,1880)>0.25,"pitch bend applies configured range");
 s.prepare(48000);s.set(S::MidiMode,0);s.set(S::Coarse,freq250);s.set(S::Delay,1);s.set(S::DelaySync,1);s.set(S::DelayBeats,1);s.tempo(120);auto delayed=render(s,input);check(std::all_of(delayed.begin(),delayed.begin()+24000,[](float v){return v==0;}),"sync delay holds first quarter note at 120 BPM");check(bin(delayed,1250)>0.25,"delayed signal remains audible");
}
void invariants(){auto input=tone(733,32768);std::vector<float> expected;
 for(std::size_t block:{32u,64u,128u,256u,512u,1024u,2048u,4096u}){S s;s.prepare(48000);s.set(S::Coarse,7);s.set(S::LfoAmount,0.2);s.set(S::EnvOn,1);s.set(S::EnvAmount,0.1);auto out=render(s,input,block);if(expected.empty())expected=out;check(out==expected,"pitch/modulation identical across block sizes");}
 S s;s.prepare(48000);std::vector<float> l(input.size()),r(input.size());allocations=0;counting=true;s.process(input.data(),input.data(),l.data(),r.data(),input.size());counting=false;check(allocations==0,"zero processing allocations including FFT");
 for(int shape=0;shape<10;++shape){s.set(S::LfoShape,shape);s.set(S::LfoAmount,1);auto out=render(s,input);check(std::all_of(out.begin(),out.end(),[](float v){return std::isfinite(v);}),"all ten LFO waveforms remain finite");}
 s.prepare(48000);s.set(S::Mode,1);s.set(S::LfoAmount,0);s.set(S::EnvAmount,0);s.set(S::Spread,10);s.set(S::Wide,1);s.process(input.data(),input.data(),l.data(),r.data(),input.size());check(l!=r,"Wide inverts stereo Spread");
 s.prepare(48000);s.set(S::Spread,0);s.process(input.data(),input.data(),l.data(),r.data(),input.size());check(l==r,"Wide has no effect at zero Spread");
 s.set(S::Mode,0);s.set(S::Window,10);check(s.latency()==240,"Pitch reports half-Window latency at 10 ms (ADR-0283 d13)");s.set(S::Window,80);check(s.latency()==1920,"Pitch reports half-Window latency at 80 ms (ADR-0283 d13)");s.set(S::Window,350);check(s.latency()==8400,"Pitch reports half-Window latency at 350 ms (ADR-0283 d13)");
 s.set(S::Mode,1);check(s.latency()==0,"Freq mode reports zero latency");
 s.set(S::Mode,2);check(s.latency()==0,"Ring mode reports zero latency");
}
// Pitch mode Window runs 10..350 ms (default 80 ms); at unison the output is
// the input alone, half the Window late (240, 1920, 8400 samples at 48 kHz),
// and Pitch reports that half-Window delay (ADR-0283 d13, SC-603).
void liveUnison(){
 for(const auto& [ms,gap]:{std::pair{10.,240},std::pair{80.,1920},std::pair{350.,8400}}){
  S s;s.prepare(48000);s.set(S::Window,ms);s.set(S::Mix,50);
  std::vector<float> in(1000+static_cast<std::size_t>(gap)+1000,0.f);in[1000]=0.5f;
  const auto out=render(s,in);
  bool clean=true;for(std::size_t i=0;i<out.size();++i)clean&=out[i]==(i==1000+static_cast<std::size_t>(gap)?0.5f:0.f);
  std::printf("METRIC Shifter unison Window %.0f ms: delay %d samples, latency %d, clean copy %s\n",ms,gap,s.latency(),clean?"yes":"no");
  check(clean && s.latency()==gap,"at unison the output is the input alone, half the Window late, and latency() reports it");
  // Mix 50% at unison aligns dry and wet at the reported half-Window delay
  // (including Window=350 ms, which exceeds 8192 samples at 48 kHz).
  S m;m.prepare(48000);m.set(S::Window,ms);m.set(S::Mix,50);
  const auto mixed=render(m,in);
  bool cleanMix=true;for(std::size_t i=0;i<mixed.size();++i)cleanMix&=std::abs(mixed[i]-(i==1000+static_cast<std::size_t>(gap)?0.5f:0.f))<1e-6f;
  check(cleanMix,"Mix 50% at unison aligns dry and wet cleanly with no comb or buffer overflow");
 }
 S fractional; fractional.prepare(44100); fractional.set(S::Window,10); fractional.set(S::Mix,50);
 std::vector<float> click(512);click[0]=1;
 const auto out=render(fractional,click);
 check(fractional.latency()==221 && std::abs(out[220]-out[221])<1e-6f && out[220]>0.5f,
       "SC-603: at 44.1 kHz a fractional half-window stays aligned and reports the nearest sample");
 fractional.set(S::Mode,2);
 check(fractional.latency()==0,"SC-603: Ring has no window delay");
 check(S::ranges[S::Window].low==10 && S::ranges[S::Window].high==350 && S::ranges[S::Window].initial==80,"Window runs 10..350 ms, default 80 ms");
 // Away from unison the shape depends on the sweep's phase when the sound
 // arrives; print metrics without claiming exact Live phase.
 for(const double ms:{10.,80.,350.}){S p;p.prepare(48000);p.set(S::Window,ms);p.set(S::Coarse,7);
  std::vector<float> in(48000+40000,0.f);in[48000]=0.5f;const auto shifted=render(p,in);
  std::size_t onset=0,peak=0;double energy=0,moment=0;for(std::size_t i=48000;i<shifted.size();++i){const double v=shifted[i];if(!onset&&std::abs(v)>1e-6)onset=i-48000;if(std::abs(v)>std::abs(shifted[peak]))peak=i;energy+=v*v;moment+=static_cast<double>(i-48000)*v*v;}
  std::printf("METRIC Shifter +7 st Window %.0f ms: onset +%zu, peak +%zu (%.3f), centre +%.1f\n",ms,onset,peak-48000,static_cast<double>(shifted[peak]),moment/energy);}
}
// Live 12 ranges, curves, Wide/Spread gating, unsynced Delay direction, and LFO/Env scaling.
void liveRangesAndControls(){
 check(S::ranges[S::Coarse].low==-24 && S::ranges[S::Coarse].high==24 && S::ranges[S::Coarse].initial==0,"Coarse range is -24..+24");
 check(S::ranges[S::Fine].low==-50 && S::ranges[S::Fine].high==50 && S::ranges[S::Fine].initial==0,"Fine range is -50..+50");
 check(S::ranges[S::DelayRate].low==1 && S::ranges[S::DelayRate].high==1000,"unsynced Delay range is 1..1000 ms");

 const auto input=tone(1000,131072);
 // Pitch Coarse clamps to +/-24 st.
 {
  S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Coarse,48);
  const auto out=render(s,tone(500,131072));
  const double found=fftPeak(out,2000);
  check(bin(out,2000)>0.05 && bin(out,8000)<0.01 && std::abs(found-2000)<5,
        "Pitch Coarse caps at +24 st (500 Hz -> 2000 Hz, not +48 st)");
 }
 // Pitch Fine clamps to +/-50 ct.
 {
  S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Fine,100);
  const auto out=render(s,input);
  const double expected=1000*std::exp2(50.0/1200.0);
  const double found=fftPeak(out,expected);
  check(std::abs(1200*std::log2(found/expected))<3,"Pitch Fine caps at +50 ct (not +100 ct)");
 }
 // Freq Coarse: curved +/-5 kHz (NOT +/-48 kHz linear).
 {
  S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::Coarse,24);
  const auto hi=render(s,input);
  check(bin(hi,6000)>0.25,"Freq Coarse max shifts 1 kHz by +5 kHz to 6 kHz");
  s.prepare(48000);s.set(S::Mode,1);s.set(S::Coarse,-24);
  const auto lo=render(s,tone(6000,131072));
  check(bin(lo,1000)>0.25,"Freq Coarse min shifts 6 kHz by -5 kHz to 1 kHz");
  // Halfway (+12) must be curved (strictly below 1000 Hz shift, NOT linear 2500 Hz or 12000 Hz).
  s.prepare(48000);s.set(S::Mode,1);s.set(S::Coarse,12);
  const auto mid=render(s,input);
  adi::dsp::Spectrum fft(65536);std::vector<float> bins(32769);
  fft.analyse(std::span<const float>(mid).last(65536),bins);
  std::size_t best=0;for(std::size_t i=1;i<bins.size();++i)if(bins[i]>bins[best])best=i;
  const double midHz=static_cast<double>(best)*48000.0/65536.0;
  std::printf("METRIC Freq Coarse +12 (halfway): %.1f Hz (shift +%.1f Hz)\n",midHz,midHz-1000.0);
  check(midHz>1050.0 && midHz<2000.0,"Freq Coarse +12 uses curved response well below linear 2.5 kHz");
 }
 // Ring Coarse: 10 Hz..5 kHz log.
 {
  S s;s.prepare(48000);s.set(S::Mode,2);s.set(S::Coarse,-24);
  const auto lo=render(s,input);
  check(bin(lo,990)>0.12 && bin(lo,1010)>0.12,"Ring Coarse min is 10 Hz (sidebands at 990 & 1010 Hz)");
  s.prepare(48000);s.set(S::Mode,2);s.set(S::Coarse,0);
  const auto mid=render(s,input);
  const double gm=std::sqrt(10.0*5000.0);
  check(bin(mid,1000-gm)>0.12 && bin(mid,1000+gm)>0.12,"Ring Coarse midpoint is log geometric mean (~223.6 Hz)");
  s.prepare(48000);s.set(S::Mode,2);s.set(S::Coarse,24);
  const auto hi=render(s,input);
  check(bin(hi,4000)>0.12 && bin(hi,6000)>0.12,"Ring Coarse max is 5 kHz (sidebands at 4 kHz & 6 kHz)");
 }
 // Freq and Ring Fine: +/-500 Hz.
 {
  S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::Coarse,0);s.set(S::Fine,50);
  const auto up=render(s,input);
  check(bin(up,1500)>0.25,"Freq Fine +50 shifts by +500 Hz (1000 -> 1500 Hz)");
  s.prepare(48000);s.set(S::Mode,1);s.set(S::Coarse,0);s.set(S::Fine,-50);
  const auto dn=render(s,input);
  check(bin(dn,500)>0.25,"Freq Fine -50 shifts by -500 Hz (1000 -> 500 Hz)");
  s.prepare(48000);s.set(S::Mode,2);s.set(S::Coarse,-24);s.set(S::Fine,50);
  const auto ring=render(s,input);
  check(bin(ring,490)>0.12 && bin(ring,1510)>0.12,"Ring Fine +50 adds +500 Hz to carrier (10+500=510 Hz)");
 }
 // Wide off -> Spread must be completely inactive on BOTH channels in all modes.
 for(int mode=0;mode<3;++mode){
  S base,withSpread;
  base.prepare(48000);base.set(S::Mode,mode);base.set(S::Wide,0);base.set(S::Spread,0);
  withSpread.prepare(48000);withSpread.set(S::Mode,mode);withSpread.set(S::Wide,0);withSpread.set(S::Spread,100);
  const auto probe=tone(1000,16384);
  std::vector<float> bl(probe.size()),br(probe.size()),sl(probe.size()),sr(probe.size());
  base.process(probe.data(),probe.data(),bl.data(),br.data(),probe.size());
  withSpread.process(probe.data(),probe.data(),sl.data(),sr.data(),probe.size());
  check(bl==sl && br==sr,"Wide off makes Spread completely inactive on both channels");
 }
 // Wide on -> L shifts +Spread, R shifts -Spread.
 {
  S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::Wide,1);s.set(S::Spread,50);
  std::vector<float> l(input.size()),r(input.size());
  s.process(input.data(),input.data(),l.data(),r.data(),input.size());
  check(bin(l,1050)>0.25 && bin(r,950)>0.25,"Wide on shifts L by +Spread and R by -Spread");
 }
 // Unsynced Delay runs forward in ms (larger knob value = longer delay).
 {
  const auto delayOnset=[](double ms){
   S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::Delay,1);s.set(S::DelaySync,0);s.set(S::DelayRate,ms);
   std::vector<float> imp(16000,0.f);imp[0]=0.8f;
   const auto out=render(s,imp);
   std::size_t best=0;for(std::size_t i=1;i<out.size();++i)if(std::abs(out[i])>std::abs(out[best]))best=i;
   return best;
  };
  const auto shortAt=delayOnset(10.0),longAt=delayOnset(100.0);
  std::printf("METRIC unsynced delay 10 ms -> +%zu, 100 ms -> +%zu samples\n",shortAt,longAt);
  check(shortAt>=450 && shortAt<=510 && longAt>=4770 && longAt<=4830 && longAt>shortAt,
        "unsynced Delay runs forward in ms (10 ms ~ 480 samples, 100 ms ~ 4800 samples)");
 }
 // LFO and Env amounts in Freq mode: max 5 kHz, NOT 24 kHz (*1000 bug).
 {
  S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::LfoShape,7);s.set(S::LfoRate,0.01);s.set(S::LfoAmount,24);
  const auto out=render(s,input);
  check(bin(out,6000)>0.25,"Freq LFO Amount max is +5 kHz (not +24 kHz)");
 }
 {
  S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::EnvOn,1);s.set(S::Attack,0.1);s.set(S::Release,5000);s.set(S::EnvAmount,24);
  // Square wave at +/-1 has |input| == 1.0 every sample -> envelope settles to 1.0.
  std::vector<float> sq(131072);
  for(std::size_t i=0;i<sq.size();++i)sq[i]=std::sin(2*std::numbers::pi*1000.0*static_cast<double>(i)/48000.0)>=0?1.0f:-1.0f;
  const auto out=render(s,sq);
  // Fundamental (1 kHz) shifts by +5 kHz -> 6 kHz (NOT +24 kHz aliasing!).
  check(bin(out,6000)>0.5,"Freq Env Amount max is +5 kHz (not +24 kHz)");
 }
}
// Pitch engine must not produce deep AM flutter/cancellation dropouts on worst-case
// frequencies where Window/2 is an odd half-integer number of periods (1012.5 Hz @ 80 ms).
void pitchFlutter(){
 for(const double semitones:{7.0,12.0}){
  S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Window,80);s.set(S::Coarse,semitones);
  const auto input=tone(1012.5,96000);
  const auto out=render(s,input);
  double minRms=1e9,maxRms=0;
  constexpr std::size_t win=256;
  for(std::size_t start=16384;start+win<=out.size();start+=win){
   double sum=0;for(std::size_t i=0;i<win;++i)sum+=static_cast<double>(out[start+i])*out[start+i];
   const double rms=std::sqrt(sum/static_cast<double>(win));
   minRms=std::min(minRms,rms);maxRms=std::max(maxRms,rms);
  }
  const double ratio=maxRms>0?minRms/maxRms:0;
  std::printf("METRIC pitch flutter +%.0f st @ 1012.5 Hz: min/max RMS ratio %.4f\n",semitones,ratio);
  check(ratio>0.70,"Pitch engine maintains steady envelope without deep AM flutter");
 }
 auto binSlice=[](const std::vector<float>& x,std::size_t start,std::size_t count,double hz){
  std::complex<double> z=0,ph=1,step=std::polar(1.,-2*std::numbers::pi*hz/48000);
  for(std::size_t i=0;i<count;++i){z+=static_cast<double>(x[start+i])*ph;ph*=step;}
  return 2*std::abs(z)/static_cast<double>(count);
 };
 // Crossing 0 st (-12 -> +12 st) must not slam downward-launched grains into the 2-sample floor.
 {
  const auto x=tone(1000,48000);
  S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Window,350);s.set(S::Coarse,-12);
  std::vector<float> l(x.size()),r(x.size());
  s.process(x.data(),x.data(),l.data(),r.data(),24000);
  s.set(S::Coarse,12);
  s.process(x.data()+24000,x.data()+24000,l.data()+24000,r.data()+24000,x.size()-24000);
  double worstUnshifted=0.0,minShifted=1e9;
  for(std::size_t start=24400;start+2048<=32000;start+=512){
   worstUnshifted=std::max(worstUnshifted,binSlice(l,start,2048,1000.0));
   minShifted=std::min(minShifted,binSlice(l,start,2048,2000.0));
  }
  std::printf("METRIC pitch -12->+12 st (350 ms): worst1k=%.4f min2k=%.4f\n",worstUnshifted,minShifted);
  check(worstUnshifted<0.02 && minShifted>0.18,"Pitch shift crossing 0 st stays shifted without clamping to dry");
 }
 // Expanding Window (10 -> 350 ms) while shifting up must not pin active grains at 2 samples.
 {
  const auto x=tone(1000,40000);
  S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Window,10);s.set(S::Coarse,12);
  std::vector<float> l(x.size()),r(x.size());
  s.process(x.data(),x.data(),l.data(),r.data(),20000);
  s.set(S::Window,350);
  s.process(x.data()+20000,x.data()+20000,l.data()+20000,r.data()+20000,x.size()-20000);
  const double unshifted=binSlice(l,21024,4096,1000.0);
  const double shifted=binSlice(l,21024,4096,2000.0);
  std::printf("METRIC pitch Window 10->350 ms (+12 st): 1k=%.4f 2k=%.4f\n",unshifted,shifted);
  check(unshifted<0.02 && shifted>0.18,"expanding Pitch Window while shifting up does not drop to unshifted pitch");
 }
 // Steady downward pitch shift keeps midpoint delay aligned with reported half-Window latency (SC-603).
 {
  std::vector<float> burst(32000,0.f);
  for(std::size_t i=12000;i<16000;++i)
   burst[i]=static_cast<float>(0.5*std::sin(2*std::numbers::pi*1000.0*static_cast<double>(i)/48000.0));
  S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Window,80);s.set(S::Coarse,-12);
  const auto out=render(s,burst);
  double energy=0.0,weighted=0.0;
  for(std::size_t i=0;i<out.size();++i){const double e=static_cast<double>(out[i])*out[i];energy+=e;weighted+=static_cast<double>(i)*e;}
  const double delaySamples=energy>0.0?weighted/energy-14000.0:0.0;
  std::printf("METRIC pitch -12 st (80 ms): centroid delay=%.1f samples (latency=%d)\n",delaySamples,s.latency());
  check(std::abs(delaySamples-static_cast<double>(s.latency()))<480.0,
        "downward Pitch shift stays aligned to reported half-Window latency");
 }
}
// Silence in -> exact zero out in every mode with all features active (no DC offset).
void silenceNoDc(){
 const std::vector<float> zeros(16384,0.f);
 for(int mode=0;mode<3;++mode){
  S s;s.prepare(48000);s.set(S::Mode,mode);s.set(S::Coarse,7);s.set(S::Fine,25);
  s.set(S::Wide,1);s.set(S::Spread,100);s.set(S::Delay,1);s.set(S::Feedback,90);
  s.set(S::LfoAmount,12);s.set(S::EnvOn,1);s.set(S::EnvAmount,12);
  s.set(S::DriveOn,1);s.set(S::Drive,36);s.set(S::Mix,50);
  std::vector<float> l(zeros.size()),r(zeros.size());
  s.process(zeros.data(),zeros.data(),l.data(),r.data(),zeros.size());
  float peak=0;for(std::size_t i=0;i<zeros.size();++i)peak=std::max({peak,std::abs(l[i]),std::abs(r[i])});
  check(peak==0.f,"silence produces exact zero (no DC) in every mode");
 }
}
// Parameter smoothing: stepping controls mid-stream must never create clicks above a tight bound.
void smoothingNoClicks(){
 const auto x=tone(137,48000);
 const auto maxStepAfter=[&](auto setup,auto move){
  S s;s.prepare(48000);setup(s);
  std::vector<float> l(x.size()),r(x.size());
  s.process(x.data(),x.data(),l.data(),r.data(),24000);
  move(s);
  s.process(x.data()+24000,x.data()+24000,l.data()+24000,r.data()+24000,24000);
  double step=0;
  for(std::size_t i=24000;i<32000;++i){
   step=std::max(step,static_cast<double>(std::abs(l[i]-l[i-1])));
   step=std::max(step,static_cast<double>(std::abs(r[i]-r[i-1])));
  }
  return step;
 };
 const double winStep=maxStepAfter([](S& s){s.set(S::Mode,0);s.set(S::Window,80);},
                                   [](S& s){s.set(S::Window,133);});
 std::printf("METRIC smooth Window 80->133 ms: max step %.5f\n",winStep);
 check(winStep<0.025,"Window move is smoothed (no click)");

 const double coarsePitchStep=maxStepAfter([](S& s){s.set(S::Mode,0);s.set(S::Coarse,0);},
                                           [](S& s){s.set(S::Coarse,24);});
 std::printf("METRIC smooth Pitch Coarse 0->+24 st: max step %.5f\n",coarsePitchStep);
 check(coarsePitchStep<0.04,"Pitch Coarse move is smoothed (no click)");
 {
  // First 64 samples after Pitch Coarse 0->+24 st must glide gradually, not jump immediately to 4x slope (~0.0215).
  S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Coarse,0);
  std::vector<float> l(x.size()),r(x.size());
  s.process(x.data(),x.data(),l.data(),r.data(),24000);
  s.set(S::Coarse,24);
  s.process(x.data()+24000,x.data()+24000,l.data()+24000,r.data()+24000,64);
  double earlyStep=0;for(std::size_t i=24000;i<24064;++i)earlyStep=std::max(earlyStep,static_cast<double>(std::abs(l[i]-l[i-1])));
  std::printf("METRIC smooth Pitch Coarse 0->+24 st early (64 smp): max step %.5f\n",earlyStep);
  check(earlyStep<0.010,"Pitch Coarse ramps smoothly over its opening frames");
 }

 const double coarseFreqStep=maxStepAfter([](S& s){s.set(S::Mode,1);s.set(S::Coarse,0);},
                                          [](S& s){s.set(S::Coarse,12);});
 std::printf("METRIC smooth Freq Coarse 0->+12: max step %.5f\n",coarseFreqStep);
 check(coarseFreqStep<0.04,"Freq Coarse move is smoothed (no click)");

 const double delayTimeStep=maxStepAfter([](S& s){s.set(S::Mode,1);s.set(S::Delay,1);s.set(S::DelaySync,0);s.set(S::DelayRate,13);},
                                         [](S& s){s.set(S::DelayRate,173);});
 std::printf("METRIC smooth Delay time 13->173 ms: max step %.5f\n",delayTimeStep);
 check(delayTimeStep<0.025,"Delay time move is smoothed (no click)");

 const double delayToggleStep=maxStepAfter([](S& s){s.set(S::Mode,1);s.set(S::Delay,0);s.set(S::DelaySync,0);s.set(S::DelayRate,57);},
                                           [](S& s){s.set(S::Delay,1);});
 std::printf("METRIC smooth Delay toggle 0->1: max step %.5f\n",delayToggleStep);
 check(delayToggleStep<0.025,"Delay on/off toggle is smoothed (no click)");

 const double mixStep=maxStepAfter([](S& s){s.set(S::Mode,1);s.set(S::Coarse,6);s.set(S::Mix,0);},
                                   [](S& s){s.set(S::Mix,100);});
 std::printf("METRIC smooth Mix 0->100: max step %.5f\n",mixStep);
 check(mixStep<0.04,"Mix move is smoothed (no click)");

 // Ring DriveOn 0->1 at +12 dB (steady-state driven wave slope ~0.021; unsmoothed jumps >0.6).
 const double driveStep=maxStepAfter([](S& s){s.set(S::Mode,2);s.set(S::Coarse,-24);s.set(S::DriveOn,0);s.set(S::Drive,12);},
                                     [](S& s){s.set(S::DriveOn,1);});
 std::printf("METRIC smooth Ring DriveOn 0->1 (+12 dB): max step %.5f\n",driveStep);
 check(driveStep<0.03,"Ring Drive toggle is smoothed (no click)");
}
}
// DF-E37 (b): after any pitch move, unison must come back clean. The taps'
// phase moved only while the ratio was not 1 and was reset only in prepare(),
// so +7 st for 1,926 samples and back left two half-gain copies (about 0.25 at
// 960 and 2880 for an impulse of 0.5) and nulls every 25 Hz above 12.5 Hz, for
// good. At unison the taps now crossfade to the clean Window/2 read over 20 ms
// (Pitch::kRestSeconds); after that the impulse comes out once, at 1920.
void unisonAfterAMove(){
 S s;s.prepare(48000);s.set(S::Window,80);
 std::vector<float> silence(1926,0.f),l(1926),r(1926);
 s.set(S::Coarse,7);s.process(silence.data(),silence.data(),l.data(),r.data(),silence.size());
 s.set(S::Coarse,0);
 std::vector<float> in(48000,0.f);in[2000]=0.5f;   // 2000 samples: past smoothing + 20 ms return
 const auto out=render(s,in);
 std::size_t peaks=0,at=0;for(std::size_t i=0;i<out.size();++i)if(std::abs(out[i])>1e-6f){++peaks;at=i;}
 std::printf("METRIC Shifter back at unison: %zu nonzero samples, last at +%zu, value %.6f\n",peaks,at>=2000?at-2000:0,at<out.size()?static_cast<double>(out[at]):0.);
 check(peaks==1 && at==2000+1920 && out[at]==0.5f,"back at unison after +7 st: the impulse once, 1920 late, at 0.5 (no lasting comb)");
 // And the return itself does not click: a 100 Hz tone through +7 st and
 // back, its sample-to-sample step never above the shifted tone's steepest.
 S t;t.prepare(48000);t.set(S::Window,80);
 auto x=tone(100,48000);std::vector<float> a(48000),b(48000);
 t.set(S::Coarse,7);t.process(x.data(),x.data(),a.data(),b.data(),24000);
 t.set(S::Coarse,0);t.process(x.data()+24000,x.data()+24000,a.data()+24000,b.data()+24000,24000);
 double step=0;for(std::size_t i=24001;i<48000;++i)step=std::max(step,static_cast<double>(std::abs(a[i]-a[i-1])));
 const double steepest=0.3*2*std::numbers::pi*100/48000;
 std::printf("METRIC Shifter return to unison: largest step %.5f (tone's own %.5f)\n",step,steepest);
 check(step<=steepest*1.6,"the return to unison does not click");
}
// Into a silent tail: Freq mode's Hilbert states settle at the same samples
// whatever the host's blocks (a found defect: they settled at block ends).
void tailAcrossBlocks(){
  std::vector<float> impulse(96000,0.f);impulse[0]=1.f;std::vector<float> first;
  for(std::size_t block:{32u,100u,4096u}){
    S s;s.prepare(48000);s.set(S::Mode,1);s.set(S::Coarse,0.25);
    const auto out=render(s,impulse,block);
    if(first.empty()){first=out;}else{check(out==first,"Freq mode into a silent tail is identical for all block sizes");}
  }
}
/// A NaN or infinite input is silence in every mode, and the signal after
/// it comes out finite (the lines once kept a NaN for good).
void nonFinite(){
    for(double mode:{0.,1.,2.}){
        for(double delay:{0.,1.}){
            adi::dsp::Shifter s;s.set(adi::dsp::Shifter::Mode,mode);s.set(adi::dsp::Shifter::Coarse,5);
            s.set(adi::dsp::Shifter::Delay,delay);s.set(adi::dsp::Shifter::Feedback,50);s.set(adi::dsp::Shifter::Mix,50);s.prepare(48000);
            std::vector<float> bad(64,std::numeric_limits<float>::quiet_NaN()),l(64),r(64);bad[10]=std::numeric_limits<float>::infinity();for(std::size_t k=20;k<40;++k)bad[k]=(k%2?3e38f:-3e38f);
            s.process(bad.data(),bad.data(),l.data(),r.data(),64);
            const auto after=tone(440,48000);std::vector<float> ol(after.size()),orr(after.size());
            s.process(after.data(),after.data(),ol.data(),orr.data(),after.size());
            bool finite=true;for(std::size_t i=0;i<ol.size();++i)finite=finite&&std::isfinite(ol[i])&&std::isfinite(orr[i]);
            check(finite,"a NaN, an inf or a finite 3e38 input: the signal after it stays finite");
        }
    }
}
// Second-round review regressions:
// 1. Freq/Ring -> Pitch must keep Pitch's history warm (no 40 ms dropout or snap click).
// 2. Leaving unison during an active Window crossfade must ramp smoothly instead of snapping.
// 3. Random LFO StereoMode=Width must decorrelate R with an independent RNG (not silence R at 50%).
void reviewRegressions(){
    auto sine220=[](std::size_t n){
        std::vector<float> a(n);
        for(std::size_t i=0;i<n;++i)a[i]=static_cast<float>(0.5*std::sin(2.0*std::numbers::pi*220.0*static_cast<double>(i)/48000.0));
        return a;
    };
    const auto x=sine220(48000);
    // 1. Freq/Ring -> Pitch dropout & click (switch near sine peak at sample 24055)
    constexpr std::size_t kSwitch=24055;
    for(const int fromMode:{1,2}){
        for(const double coarse:{0.0,7.0}){
            S s;s.prepare(48000);s.set(S::Mode,fromMode);s.set(S::Window,80);s.set(S::Coarse,coarse);
            std::vector<float> l(x.size()),r(x.size());
            s.process(x.data(),x.data(),l.data(),r.data(),kSwitch);
            s.set(S::Mode,0);
            s.process(x.data()+kSwitch,x.data()+kSwitch,l.data()+kSwitch,r.data()+kSwitch,x.size()-kSwitch);
            double maxStep=0.0;
            for(std::size_t i=kSwitch;i<kSwitch+8000;++i){
                maxStep=std::max(maxStep,static_cast<double>(std::abs(l[i]-l[i-1])));
                maxStep=std::max(maxStep,static_cast<double>(std::abs(r[i]-r[i-1])));
            }
            double minRms=1e9;
            for(std::size_t start=kSwitch+512;start+256<=kSwitch+8000;start+=256){
                double sum=0.0;
                for(std::size_t k=0;k<256;++k)sum+=static_cast<double>(l[start+k])*l[start+k];
                minRms=std::min(minRms,std::sqrt(sum/256.0));
            }
            std::printf("METRIC mode %d->0 (coarse=%.0f): maxStep %.5f minRms %.5f\n",fromMode,coarse,maxStep,minRms);
            check(maxStep<0.04,"switching Freq/Ring to Pitch produces no snap click");
            check(minRms>0.20,"switching Freq/Ring to Pitch produces no 40 ms dropout");
        }
    }
    // 2. Coarse leaving unison during active Window crossfade
    {
        S s;s.prepare(48000);s.set(S::Mode,0);s.set(S::Window,80);s.set(S::Coarse,0);
        std::vector<float> l(x.size()),r(x.size());
        s.process(x.data(),x.data(),l.data(),r.data(),kSwitch);
        s.set(S::Window,20);
        s.process(x.data()+kSwitch,x.data()+kSwitch,l.data()+kSwitch,r.data()+kSwitch,256);
        s.set(S::Coarse,7);
        s.process(x.data()+kSwitch+256,x.data()+kSwitch+256,l.data()+kSwitch+256,r.data()+kSwitch+256,x.size()-kSwitch-256);
        double maxStep=0.0;
        for(std::size_t i=kSwitch;i<kSwitch+8000;++i){
            maxStep=std::max(maxStep,static_cast<double>(std::abs(l[i]-l[i-1])));
            maxStep=std::max(maxStep,static_cast<double>(std::abs(r[i]-r[i-1])));
        }
        std::printf("METRIC Window 80->20 ms +256 smp Coarse 0->7 st: maxStep %.5f\n",maxStep);
        check(maxStep<0.04,"Coarse leaving unison mid-Window crossfade does not click");
    }
    // 3. Random LFO Width = 0%, 50%, 100%
    {
        const auto probe=tone(1000,48000);
        S ref;ref.prepare(48000);ref.set(S::Mode,1);ref.set(S::Coarse,0);ref.set(S::LfoAmount,0);
        std::vector<float> refL(probe.size()),refR(probe.size());
        ref.process(probe.data(),probe.data(),refL.data(),refR.data(),probe.size());
        auto rmsDiff=[](const std::vector<float>& a,const std::vector<float>& b){
            double sum=0.0;
            for(std::size_t i=8192;i<a.size();++i){const double d=static_cast<double>(a[i])-b[i];sum+=d*d;}
            return std::sqrt(sum/static_cast<double>(a.size()-8192));
        };
        for(const int shape:{8,9}){
            S s0;s0.prepare(48000);s0.set(S::Mode,1);s0.set(S::LfoShape,shape);s0.set(S::LfoRate,20);
            s0.set(S::LfoAmount,12);s0.set(S::StereoMode,2);s0.set(S::Width,0);
            std::vector<float> l0(probe.size()),r0(probe.size());
            s0.process(probe.data(),probe.data(),l0.data(),r0.data(),probe.size());
            check(l0==r0,"Random LFO Width=0% keeps L and R identical");

            S s50;s50.prepare(48000);s50.set(S::Mode,1);s50.set(S::LfoShape,shape);s50.set(S::LfoRate,20);
            s50.set(S::LfoAmount,12);s50.set(S::StereoMode,2);s50.set(S::Width,50);
            std::vector<float> l50(probe.size()),r50(probe.size());
            s50.process(probe.data(),probe.data(),l50.data(),r50.data(),probe.size());
            const double modR50=rmsDiff(r50,refR),stereo50=rmsDiff(l50,r50);
            std::printf("METRIC Random LFO shape=%d Width=50%%: modR=%.5f stereoDiff=%.5f\n",shape,modR50,stereo50);
            check(modR50>0.10,"Random LFO Width=50% keeps right-channel modulation active");
            check(stereo50>0.05,"Random LFO Width=50% decorrelates left and right");

            S s100;s100.prepare(48000);s100.set(S::Mode,1);s100.set(S::LfoShape,shape);s100.set(S::LfoRate,20);
            s100.set(S::LfoAmount,12);s100.set(S::StereoMode,2);s100.set(S::Width,100);
            std::vector<float> l100(probe.size()),r100(probe.size());
            s100.process(probe.data(),probe.data(),l100.data(),r100.data(),probe.size());
            const double modR100=rmsDiff(r100,refR),stereo100=rmsDiff(l100,r100);
            std::printf("METRIC Random LFO shape=%d Width=100%%: modR=%.5f stereoDiff=%.5f\n",shape,modR100,stereo100);
            check(modR100>0.10,"Random LFO Width=100% keeps right-channel modulation active");
            check(stereo100>0.10,"Random LFO Width=100% decorrelates left and right independently");

            // Phase (0 deg) and Spin (0%) must share the left random stream (mono in -> mono out).
            for(const int stereoMode:{0,1}){
                S sm;sm.prepare(48000);sm.set(S::Mode,1);sm.set(S::LfoShape,shape);sm.set(S::LfoRate,20);
                sm.set(S::LfoAmount,12);sm.set(S::StereoMode,stereoMode);sm.set(S::Phase,0);sm.set(S::Spin,0);
                std::vector<float> lm(probe.size()),rm(probe.size());
                sm.process(probe.data(),probe.data(),lm.data(),rm.data(),probe.size());
                double maxDiff=0.0;
                for(std::size_t i=0;i<lm.size();++i)maxDiff=std::max(maxDiff,static_cast<double>(std::abs(lm[i]-rm[i])));
                std::printf("METRIC Random LFO shape=%d stereoMode=%d (zero offset): max|L-R|=%.5f\n",shape,stereoMode,maxDiff);
                check(lm==rm,"Random LFO shares left stream in Phase (0 deg) and Spin (0%) modes");
            }
            // Disabled Duty and Spin controls must not alter Random LFO output.
            {
                S d10,d90;
                d10.prepare(48000);d10.set(S::Mode,1);d10.set(S::LfoShape,shape);d10.set(S::LfoRate,8);d10.set(S::LfoAmount,12);d10.set(S::Duty,10);
                d90.prepare(48000);d90.set(S::Mode,1);d90.set(S::LfoShape,shape);d90.set(S::LfoRate,8);d90.set(S::LfoAmount,12);d90.set(S::Duty,90);
                std::vector<float> l10(probe.size()),r10(probe.size()),l90(probe.size()),r90(probe.size());
                d10.process(probe.data(),probe.data(),l10.data(),r10.data(),probe.size());
                d90.process(probe.data(),probe.data(),l90.data(),r90.data(),probe.size());
                check(l10==l90 && r10==r90,"Random LFO ignores disabled Duty control");

                S sp;sp.prepare(48000);sp.set(S::Mode,1);sp.set(S::LfoShape,shape);sp.set(S::LfoRate,8);
                sp.set(S::LfoAmount,12);sp.set(S::StereoMode,1);sp.set(S::Spin,20);
                std::vector<float> ls(probe.size()),rs(probe.size());
                sp.process(probe.data(),probe.data(),ls.data(),rs.data(),probe.size());
                check(ls==rs,"Random LFO ignores disabled Spin control");
            }
        }
        // S&H (shape 9) must honour Phase and synced Offset.
        {
            S sh;sh.prepare(48000);sh.set(S::Mode,1);sh.set(S::LfoShape,9);sh.set(S::LfoRate,4);
            sh.set(S::LfoAmount,12);sh.set(S::StereoMode,0);sh.set(S::Phase,180);
            std::vector<float> l(probe.size()),r(probe.size());
            sh.process(probe.data(),probe.data(),l.data(),r.data(),probe.size());
            check(rmsDiff(l,r)>0.10,"S&H LFO applies stereo Phase offset between L and R");

            S o0,o180;
            for(auto* inst:{&o0,&o180}){
                inst->prepare(48000);inst->set(S::Mode,1);inst->set(S::LfoShape,9);inst->set(S::LfoSync,1);
                inst->set(S::LfoBeats,1);inst->tempo(120);inst->set(S::LfoAmount,12);
            }
            o0.set(S::Offset,0);o180.set(S::Offset,180);
            std::vector<float> a(probe.size()),b(probe.size()),ra(probe.size()),rb(probe.size());
            o0.process(probe.data(),probe.data(),a.data(),ra.data(),probe.size());
            o180.process(probe.data(),probe.data(),b.data(),rb.data(),probe.size());
            check(rmsDiff(a,b)>0.10,"S&H LFO applies synced Offset");
        }
        // Smooth Random (shape 8) with non-zero Phase must stay continuous across phase wraps.
        {
            const std::vector<float> dc(48000,1.0f);
            S sr;sr.prepare(48000);sr.set(S::Mode,2);sr.set(S::Coarse,24);sr.set(S::LfoShape,8);
            sr.set(S::LfoRate,4);sr.set(S::LfoAmount,18);sr.set(S::StereoMode,0);sr.set(S::Phase,180);
            std::vector<float> l(dc.size()),r(dc.size());
            sr.process(dc.data(),dc.data(),l.data(),r.data(),dc.size());
            double prevAvg=-1.0,maxDelta=0.0;
            for(std::size_t start=1;start+256<=r.size();start+=256){
                double sum=0.0;
                for(std::size_t i=start;i<start+256;++i)sum+=std::abs(static_cast<double>(r[i])-r[i-1]);
                const double avg=sum/256.0;
                if(prevAvg>=0.0)maxDelta=std::max(maxDelta,std::abs(avg-prevAvg));
                prevAvg=avg;
            }
            std::printf("METRIC Smooth Random Phase=180 maxDelta=%.5f\n",maxDelta);
            check(maxDelta<0.015,"Smooth Random LFO with non-zero Phase has no jump discontinuities");
        }
    }
}
int main(){nonFinite();measured();invariants();liveUnison();liveRangesAndControls();pitchFlutter();silenceNoDc();smoothingNoClicks();unisonAfterAMove();tailAcrossBlocks();reviewRegressions();std::printf("%s -- %d checks, %d failure(s)\n",failures?"FAIL":"PASS",checks,failures);return failures?1:0;}
