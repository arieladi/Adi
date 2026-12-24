// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/builtin_catalog.hpp"
#include "adi/sampler_declarations.hpp"
#include <array>
#if ADI_WITH_PD
#include "adi_native_pd_patches.hpp"
#endif
namespace adi {
namespace {
constexpr BuiltinRange vocoderRanges[]{{12,12,4./9.,0}, {25,44,60./72.,0}};
// The lower endpoints stay fixed, so both expanded logarithmic ranges
// scale positions by log(oldMax/min) / log(newMax/min).
constexpr BuiltinRange overdriveRanges[]{{1,1,0.9268007335273929,0}, {2,2,0.9098928315164927,0}};
// Input and Feedback are linear. LfoRate keeps its log floor at .01 Hz,
// so its positions scale by log(20/.01) / log(40/.01).
constexpr BuiltinRange echoRanges[]{{13,13,48./139.,76./139.}, {15,15,95./150.,0.}, {24,24,0.9164283780978891,0.}};
constexpr BuiltinRange phaserFlangerRanges[]{{2, 2, 7. / 41., 0.}};
#if ADI_WITH_PD
constexpr bool ready=true;
#else
constexpr bool ready=false;
#endif
constexpr BuiltinRange resonatorsRanges[]{{8,8,72./92.,0}, {9,9,2,-.5}, {14,14,2,-.5}, {18,18,2,-.5}, {22,22,2,-.5}, {26,26,2,-.5}, {28,28,2,0}};
constexpr BuiltinInfo entries[]={
 {.uid="org.adidaw.builtin.adi-shaper",.name="ADI-Shaper",.category="ADI",.group="Audio Effects",
  .inputs=2,.available=ready,.usesTransportPosition=true,.resetMissingParameters=true},
 {.uid="org.adidaw.builtin.auto-filter",.name="Auto Filter",.category="Audio Effects",.group="EQ & Filters",
  .inputs=4,.available=ready,.parameterVersion="2"},
 {"org.adidaw.builtin.chord-comb","Chord Comb","ADI","Audio Effects",2,ready,false},
 {"org.adidaw.builtin.chorus-ensemble","Chorus-Ensemble","Audio Effects","Pitch & Modulation",2,ready,false},
 {"org.adidaw.builtin.color-cab","Color Cab","ADI","Audio Effects",2,ready,false},
 {"org.adidaw.builtin.delay","Delay","Audio Effects","Delay & Loop",2,ready,false},
 {kBuiltinEqUid,kBuiltinEqName,"Audio Effects","EQ & Filters",2,ready,false},
 {.uid="org.adidaw.builtin.echo",.name="Echo",.category="Audio Effects",.group="Delay & Loop",
  .inputs=2,.available=ready,.oldRanges=echoRanges},
 {"org.adidaw.builtin.hybrid-reverb","Hybrid Reverb","Audio Effects","Reverb & Resonance",2,ready,false},
 {"org.adidaw.builtin.multiband-dynamics","Multiband Dynamics","Audio Effects","Dynamics",4,ready,false},
 {.uid="org.adidaw.builtin.overdrive",.name="Overdrive",.category="Audio Effects",.group="Drive & Color",
  .inputs=2,.available=ready,.oldRanges=overdriveRanges},
 {.uid="org.adidaw.builtin.phaser-flanger",.name="Phaser-Flanger",.category="Audio Effects",
  .group="Pitch & Modulation",.inputs=2,.available=ready,.oldRanges=phaserFlangerRanges},
 {"org.adidaw.builtin.redux","Redux","Audio Effects","Drive & Color",2,ready,false},
 {.uid="org.adidaw.builtin.resonators",.name="Resonators",.category="Audio Effects",.group="Reverb & Resonance",
  .inputs=2,.available=ready,.oldRanges=resonatorsRanges},
 {.uid="org.adidaw.builtin.reverb",.name="Reverb",.category="Audio Effects",.group="Reverb & Resonance",
  .inputs=2,.available=ready,.parameterVersion="2"},
 {"org.adidaw.builtin.saturator","Saturator","Audio Effects","Drive & Color",2,ready,false},
 {"org.adidaw.builtin.shifter","Shifter","Audio Effects","Pitch & Modulation",2,ready,true},
 {.uid="org.adidaw.builtin.utility",.name="Utility",.category="Audio Effects",.group="Utilities",
  .inputs=2,.available=ready,.parameterVersion="2"},
 {.uid="org.adidaw.builtin.vocoder",.name="Vocoder",.category="Audio Effects",.group="Pitch & Modulation",
  .inputs=4,.available=ready,.oldRanges=vocoderRanges},
 // DEV-21: the first of the two authorized instruments; no audio in, notes in.
 {"org.adidaw.builtin.oneshot","OneShot","Instruments","Instruments",0,ready,true,true},
 // DEV-21: the second authorized instrument; its declarations are not a canvas.
 {"org.adidaw.builtin.sampler","Sampler","Instruments","Instruments",0,ready,true,true},
 {"org.adidaw.builtin.compressor","Compressor","Audio Effects","Dynamics",4,ready,false},
 {"org.adidaw.builtin.limiter","Limiter","Audio Effects","Dynamics",2,ready,false},
 {"org.adidaw.builtin.gate","Gate","Audio Effects","Dynamics",2,ready,false},
 {"org.adidaw.builtin.glue-compressor","Glue Compressor","Audio Effects","Dynamics",2,ready,false},
 {"org.adidaw.builtin.pitch","Pitch","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.scale","Scale","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.random","Random","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.velocity","Velocity","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.chord","Chord","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.note-length","Note Length","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.note-echo","Note Echo","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.arpeggiator","Arpeggiator","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.cc-control","CC Control","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.midi-monitor","MIDI Monitor","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 {"org.adidaw.builtin.mpe-control","MPE Control","MIDI Effects","MIDI Effects",2,true,true,false,true,true},
 // SC-307. Only the Browser offers these four empty containers.
 {.uid="org.adidaw.rack.audio-effect", .name="Audio Effect Rack", .category="Audio Effects", .group="Utilities",
  .available=true, .rackKind="audio_effect"},
 {.uid="org.adidaw.rack.instrument", .name="Instrument Rack", .category="Instruments", .group="Instruments",
  .inputs=0, .available=true, .midi=true, .instrument=true, .rackKind="instrument"},
 {.uid="org.adidaw.rack.drum", .name="Drum Rack", .category="Instruments", .group="Instruments",
  .inputs=0, .available=true, .midi=true, .instrument=true, .rackKind="drum"},
 {.uid="org.adidaw.rack.midi-effect", .name="MIDI Effect Rack", .category="MIDI Effects", .group="MIDI Effects",
  .available=true, .midi=true, .rackKind="midi_effect"},
};
constexpr auto hostedCount = [] {
    std::size_t count = 0;
    for (const auto& entry : entries) {
        if (!entry.rackKind.empty()) break;
        ++count;
    }
    return count;
}();
}
std::span<const BuiltinInfo> browserCatalog() noexcept{return entries;}
std::span<const BuiltinInfo> builtinCatalog() noexcept{return {entries, hostedCount};}
const BuiltinInfo* findBrowserDevice(std::string_view uid) noexcept {
    for(const auto& entry:entries)if(entry.uid==uid)return &entry;
    return nullptr;
}
const BuiltinInfo* findBuiltin(std::string_view uid) noexcept {
    for(const auto& entry:builtinCatalog())if(entry.uid==uid)return &entry;
    return nullptr;
}
std::string_view builtinDisplayName(std::string_view format, std::string_view uid, std::string_view savedName) noexcept {
    return format == "internal" && uid == kBuiltinEqUid && savedName == kLegacyBuiltinEqName ? kBuiltinEqName : savedName;
}
std::string_view builtinCanvas(std::string_view uid) noexcept {
#if ADI_WITH_PD
    using namespace device::canonical;
    constexpr std::array<std::string_view,25> canvases={adiShaper,autoFilter,chordComb,chorusEnsemble,colorCab,delay,eqEight,echo,
        hybridReverb,multibandDynamics,overdrive,phaserFlanger,redux,resonators,reverb,saturator,shifter,utility,vocoder,
        oneShot,std::string_view{},compressor,liveLimiter,liveGate,glueCompressor};
    for(std::size_t i=0;i<canvases.size();++i)if(entries[i].uid==uid)return canvases[i];
#else
    (void)uid;
#endif
    return {};
}
std::string_view builtinDeclarations(std::string_view uid) noexcept {
#if ADI_WITH_PD
    if (uid == device::samplerUid) {
        return device::samplerDeclarations;
    }
#endif
    return builtinCanvas(uid);
}
}
