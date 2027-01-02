// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/sample_slots.hpp"
#include "adi/sampler_declarations.hpp"
#include "adi/dsp/sampler.hpp"
#include "adi/pd_builtins/oneshot_midi.hpp"
#include "adi/engine/mpe_input.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/pd_builtins/native_devices.hpp"
#include "juce/builtin_samples.hpp"
#include "adi/blob.hpp"
#include "adi/automation_edits.hpp"
#include "adi/automation_lanes.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/track_image.hpp"
#include "adi/library_transfer.hpp"
#include <fstream>
#include "adi/automation_clipboard.hpp"
#include "adi/edit_plan.hpp"
#include "adi/edit_time.hpp"
#include "adi/clip_image.hpp"
#include "adi/edit_rows.hpp"
#include <cstring>
#include "temp_directory.hpp"
#include "replace_operator_new.hpp"
#include "adi/builtin_catalog.hpp"
#include "juce/builtin_host.hpp"
#include "juce/device_model.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <new>
#include <set>
#include <stdexcept>
#include <thread>
#include <map>
#include <utility>
#include <vector>
namespace {
std::atomic<int> allocations{0};thread_local bool counting=false;
}
void adi::test::countReplacedNew() noexcept{if(counting)allocations.fetch_add(1,std::memory_order_relaxed);}
namespace {
using namespace adi;using namespace adi::device;using namespace adi::engine;
int checks=0,failures=0;
void check(bool ok,const char* what){++checks;if(!ok){++failures;std::printf("FAIL %s\n",what);}}
rows::PluginRef reference(std::string uid) {
    rows::PluginRef result;result.id=1;result.format="internal";result.uid=std::move(uid);result.name="Built-in";result.vendor="ADI";result.version="1";return result;
}
#if ADI_WITH_PD
std::unique_ptr<DeviceInstance> load(const char* uid, const char* version = "1") {
    auto ref=reference(uid);ref.version=version;std::string error;DeviceRequest request;request.ref=&ref;
    auto instance=makeBuiltinDevice(request,error);
    if(!instance)throw std::runtime_error(error);
    return instance;
}
#endif
struct Project {
    test::TempDirectory temporary{"builtin_devices","project"};std::unique_ptr<Store> store;
    Project() {
        StoreError error{};store=Store::create(temporary.path()/"song.adi",error);
        if(!store)throw std::runtime_error(toString(error));
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio'),(9,'master','Main')");
    }
};
void browserDynamics(const char* uid, const char* name, const char* control, int samples) {
    const auto* info = findBrowserDevice(uid);
    check(info && info->name == name && info->category == "Audio Effects" &&
              info->group == "Dynamics" && !info->instrument && !info->midi,
          (std::string("SC-88: Audio Effects, Dynamics lists ") + name).c_str());
#if ADI_WITH_PD
    if (!info) return;
    Project project;
    const auto insert = prepareBuiltinInsert(*project.store, uid, 1);
    check(info->available && commitBuiltinInsert(*project.store,insert).ok,
          "SC-88: insert the dynamics device on an audio track");
    const auto original = load(uid);
    if (!original) return;
    check(original->setParam(control, ParamValue::fromNormalized(1.)) &&
              original->setParam("1", ParamValue::fromNormalized(.25)), "SC-88: set two independent controls");
    const auto restored = load(uid);
    check(restored && restored->loadState("state",original->saveState("state")) &&
              std::abs(restored->getParam("1").normalized-.25)<1.e-6 &&
              restored->getParam(control).normalized==1., "SC-88: reopen both dynamics controls");
    if (!restored) return;
    restored->prepare(48000,64);
    check(restored->latencySamples()==samples, "SC-88: report restored latency at 48 kHz");
    DeviceNode node(*restored);
    check(node.latencySamples()==samples, "DEV-22: the active node reports the restored latency");
    node.setBypassed(true);
    check(node.latencySamples()==samples, "DEV-22: bypass keeps the restored latency");
#else
    (void)control; (void)samples;
    check(info && !info->available, "SC-88: the Browser reports an unavailable dynamics device without Pd");
#endif
}
#if ADI_WITH_PD
// DEV-22: Live's Limiter as a device. Its latency for each Lookahead and
// mode (1.5, 3 and 6 ms are 72, 144 and 288 samples at 48 kHz, 10 more in
// True Peak mode), and its ceiling held on +12 dB noise in every link (in
// M/S on mid and side, where a mid-side limiter holds it).
void limiterDevice() {
    const auto idOf=[](DeviceInstance& d,const char* name){
        for(std::int32_t i=0;i<d.paramCount();++i){
            if(d.paramAt(i)->name==name){
                return d.paramAt(i)->id;
            }
        }
        return std::string{};
    };
    std::array<std::array<float,64>,2> input{},output{};float* in[]={input[0].data(),input[1].data()};float* out[]={output[0].data(),output[1].data()};
    NodeIo io;io.in=in;io.out=out;io.channels=2;io.frames=64;
    const int lookahead[3]={72,144,288};
    for(int mode=0;mode<3;++mode){
        for(int choice=0;choice<3;++choice){
            auto limiter=load("org.adidaw.builtin.limiter");
            limiter->prepare(48000,64);
            check(limiter->setParam(idOf(*limiter,"Lookahead"),ParamValue::fromNormalized(choice/2.0)) &&
                  limiter->setParam(idOf(*limiter,"Mode"),ParamValue::fromNormalized(mode/2.0)),"the Limiter's Lookahead and Mode are controls");
            for(int block=0;block<8;++block){
                limiter->process(io);
                limiter->pumpMainThread();
            }
            DeviceNode node(*limiter);
            const int want=lookahead[choice]+(mode==2?10:0);
            const auto active=node.latencySamples();
            node.setBypassed(true);
            check(active==want && node.latencySamples()==want,"the Limiter reports each lookahead (plus 10 in True Peak) and keeps it while bypassed");
        }
    }
    const double ceiling=std::pow(10.0,-1.0/20.0);
    for(int link=0;link<3;++link){
        auto limiter=load("org.adidaw.builtin.limiter");
        limiter->prepare(48000,64);
        check(limiter->setParam(idOf(*limiter,"Gain"),ParamValue::fromNormalized((12.0+24.0)/60.0)), "set Limiter Gain");
        check(limiter->setParam(idOf(*limiter,"Ceiling"),ParamValue::fromNormalized((-1.0+36.0)/36.0)), "set Limiter Ceiling");
        check(limiter->setParam(idOf(*limiter,"Link"),ParamValue::fromNormalized(link/2.0)), "set Limiter Link");
        std::uint32_t seed=2026u;double worst=0;
        for(int block=0;block<400;++block){
            for(auto& channel:input){
                for(auto& v:channel){
                    seed=seed*1664525u+1013904223u;v=static_cast<float>(2.0*(static_cast<double>(seed>>8)/16777216.0-0.5));
                }
            }
            limiter->process(io);
            for(std::size_t i=0;i<64;++i){
                const double l=output[0][i],r=output[1][i];
                worst=std::max(worst,link==2?std::max(std::abs(0.5*(l+r)),std::abs(0.5*(l-r))):std::max(std::abs(l),std::abs(r)));
            }
        }
        check(worst>0.5*ceiling && worst<=ceiling*(1+1e-6),"the Limiter holds a -1 dB ceiling on +12 dB noise in every link");
    }
}
// A dynamics device with saved controls, reopened into a new instance,
// prepared at 48 kHz and fed a constant left and right from its first frame:
// its first 512 output frames, left and right.
std::array<std::vector<float>,2> reopenedRun(const char* uid,const std::vector<std::pair<const char*,double>>& controls,
                                            float left,float right) {
    std::array<std::vector<float>,2> result;
    const auto original=load(uid);
    for(const auto& [name,normalized]:controls){
        std::string id;
        for(std::int32_t i=0;i<original->paramCount();++i){
            if(original->paramAt(i)->name==name){
                id=original->paramAt(i)->id;
            }
        }
        check(!id.empty() && original->setParam(id,ParamValue::fromNormalized(normalized)),"SC-88: set a saved dynamics control");
    }
    const auto restored=load(uid);
    check(restored->loadState("state",original->saveState("state")),"SC-88: reopen the saved dynamics controls");
    restored->prepare(48000,64);
    std::array<std::array<float,64>,2> input{},output{};
    input[0].fill(left);
    input[1].fill(right);
    float* in[]={input[0].data(),input[1].data()};float* out[]={output[0].data(),output[1].data()};
    NodeIo io;io.in=in;io.out=out;io.channels=2;io.frames=64;
    for(int block=0;block<8;++block){
        restored->process(io);
        for(std::size_t c=0;c<2;++c){
            result[c].insert(result[c].end(),output[c].begin(),output[c].end());
        }
    }
    return result;
}
// DEV-22: a reopened Compressor's Output and Dry/Wet hold from the first
// sample (a found defect: both glided from their defaults, so at Output -36 dB
// sample 479 was 0.094 instead of 0.0040, and 0% wet fell to 0.19 instead of
// passing 0.25).
void compressorReopened() {
    const double wetWant=0.25*std::pow(10.0,-36.0/20.0);
    for(const double wet:{1.0,0.0}){
        const auto y=reopenedRun("org.adidaw.builtin.compressor",{{"Threshold",1.0},{"Output",0.0},{"Dry/Wet",wet}},.25f,.25f);
        const double want=wet>0?wetWant:0.25;
        double worst=0;
        for(std::size_t c=0;c<2;++c){
            for(std::size_t i=0;i<480;++i){
                worst=std::max(worst,std::abs(static_cast<double>(y[c][i])-want));
            }
        }
        check(std::abs(y[0][0]-want)<1e-6 && std::abs(y[1][0]-want)<1e-6 && worst<1e-6,
              wet>0?"DEV-22: a reopened Compressor at Output -36 dB, 100% wet, is 0.0040 from sample 0 through 479"
                   :"DEV-22: a reopened Compressor at 0% wet passes 0.25 from sample 0 through 479");
    }
}
// DEV-22: a reopened Limiter's saved L/R or M/S link limits from the first
// audible frame (a found defect: it started in Stereo and faded the saved
// link in, so a quiet right channel came out 0.0077 instead of 0.03).
void limiterReopened() {
    const double ceiling=std::pow(10.0,-18.0/20.0);
    // Standard, 3 ms Lookahead (144 samples), Ceiling -18 dB, default Gain;
    // left 0.5, right 0.03.
    const auto leftRight=reopenedRun("org.adidaw.builtin.limiter",
        {{"Ceiling",(-18.0+36.0)/36.0},{"Lookahead",.5},{"Mode",0.0},{"Link",.5}},.5f,.03f);
    double worst=0;
    for(std::size_t i=144;i<512;++i){
        worst=std::max(worst,std::abs(static_cast<double>(leftRight[1][i])-.03));
    }
    check(std::abs(leftRight[1][144]-.03)<1e-6 && worst<1e-6 && std::abs(leftRight[0][144])<=ceiling*(1+1e-6),
          "DEV-22: a reopened L/R Limiter passes a 0.03 right channel from its first audible frame");
    const auto midSide=reopenedRun("org.adidaw.builtin.limiter",
        {{"Ceiling",(-18.0+36.0)/36.0},{"Lookahead",.5},{"Mode",0.0},{"Link",1.0}},.5f,.03f);
    check(std::abs(midSide[0][144]-2*ceiling)<1e-5 && std::abs(midSide[1][144])<1e-5,
          "DEV-22: a reopened M/S Limiter's first audible pair is mid and side at the ceiling, 0.2518 and 0");
}
#endif
#if ADI_WITH_PD
void compressorKeyMix() {
    const auto device = load("org.adidaw.builtin.compressor");
    const auto set = [&](const char* id, double value) {
        return device->setParam(id, ParamValue::fromNormalized(value));
    };
    check(set("12",1.) && set("13",.625) && set("14",.25) && set("15",1.),
          "SC-302: select +6 dB, 25 percent external and Listen");
    check(set("6",.5) && set("10",0.) && set("11",0.), "SC-302: 1 ms lookahead, output down and completely dry");
    const auto restored = load("org.adidaw.builtin.compressor");
    check(restored->loadState("state",device->saveState("state")) &&
          restored->getParam("13").normalized==.625 && restored->getParam("14").normalized==.25 &&
          restored->getParam("15").normalized==1., "SC-302: reopen the key controls");
    device->prepare(48000,64);
    std::array<float,64> signal{}, left{}, right{}, keyL{}, keyR{};
    signal.fill(.04f); keyL.fill(.2f); keyR.fill(-.3f);
    float* input[]{signal.data(),signal.data()};
    float* side[]{keyL.data(),keyR.data()};
    float* output[]{left.data(),right.data()};
    NodeIo io;
    io.in=input; io.out=output; io.channels=2; io.sidechain=side; io.frames=64;
    device->process(io);
    const double gain=std::pow(10.,6./20.);
    check(device->latencySamples()==48 && left[47]==0.f && right[47]==0.f &&
          std::abs(left[48]-(.03+.05*gain))<1.e-6 && std::abs(right[48]-(.03-.075*gain))<1.e-6,
          "SC-302: hear the stereo trigger delayed by lookahead, independent of main Output and Dry/Wet");
    check(set("14",0.), "SC-302: use only the track");
    device->process(io);
    check(left.back()==.04f && right.back()==.04f, "SC-302: zero sidechain mix ignores key gain");
    check(set("14",1.), "SC-302: use only the external key");
    device->process(io);
    check(std::abs(left.back()-.2*gain)<1.e-6 && std::abs(right.back()+.3*gain)<1.e-6,
          "SC-302: full mix uses the gained external signal alone");
    // The main Output and Dry/Wet smooth for 10 ms even while listening.
    for(int i=0;i<256;++i) device->process(io);
    check(set("15",0.), "SC-302: stop monitoring");
    device->process(io);
    check(left.front()==.04f && right.front()==.04f && left.back()==.04f && right.back()==.04f,
          "SC-302: no delayed key leaks into the dry track when Listen stops");
    check(set("10",.5) && set("11",1.) && set("13",0.), "SC-302: reduce the key to -24 dB");
    // Allow the previous gain reduction to release.
    for(int i=0;i<512;++i) device->process(io);
    check(std::abs(left.back()-.04f)<1.e-6f, "SC-302: quiet key leaves the programme alone");
    check(set("13",.625), "SC-302: raise the key to +6 dB");
    for(int i=0;i<64;++i) device->process(io);
    check(left.back()>.005f && left.back()<.015f && right.back()==left.back(),
          "SC-302: key gain drives compression without amplifying the programme");
}
void compressorKey() {
    const auto compressor = load("org.adidaw.builtin.compressor");
    check(compressor->sidechainInputChannels() == 2 && compressor->configureSidechain(true),
          "SC-293: Compressor accepts a stereo device key");
    for (const char* uid : {"org.adidaw.builtin.auto-filter", "org.adidaw.builtin.vocoder"}) {
        const auto other = load(uid);
        check(other->sidechainInputChannels() == 0 && !other->configureSidechain(true),
              "SC-293: other four-input built-ins offer no device key");
    }
    check(compressor->setParam("12", ParamValue::fromNormalized(1.)),
          "SC-293: switch the detector to the external sidechain");
    compressor->prepare(48000, 64);
    std::array<float,64> signal{}, left{}, right{}, zero{}, key{};
    float* input[]{signal.data(),signal.data()};
    float* side[]{zero.data(),key.data()};
    float* output[]{left.data(),right.data()};
    NodeIo io;
    io.in=input; io.out=output; io.channels=2; io.sidechain=side; io.frames=64;
    key.fill(1.f);
    compressor->process(io);
    check(left.back()==0.f && right.back()==0.f, "SC-293: the key alone stays silent");
    signal.fill(.05f);
    for(int i=0;i<64;++i) compressor->process(io);
    check(left.back()>0.f && left.back()<.02f && right.back()==left.back(),
          "SC-293: the right key channel ducks both output channels");
    key.fill(0.f);
    for(int i=0;i<512;++i) compressor->process(io);
    check(std::abs(left.back()-.05f)<1.e-5f, "SC-293: release when the key falls silent");
    signal.fill(.8f);
    compressor->process(io);
    check(std::abs(left.back()-.8f)<1.e-5f, "SC-293: a silent external key stays distinct from the track");
    check(compressor->setParam("12", ParamValue::fromNormalized(0.)), "SC-293: turn off external detection");
    for(int i=0;i<64;++i) compressor->process(io);
    check(left.back()<.3f, "SC-293: internal detection follows the track again");
    check(compressor->setParam("12", ParamValue::fromNormalized(1.)) &&
          compressor->setParam("9", ParamValue::fromNormalized(1.)), "SC-293: recall Makeup with an external key");
    const auto reopened = load("org.adidaw.builtin.compressor");
    check(reopened->loadState("state",compressor->saveState("state")) &&
          reopened->getParam("12").normalized==1., "SC-293: reopen with external detection");
    reopened->prepare(48000,64);
    io.sidechain=nullptr;
    reopened->process(io);
    check(left.back()==.8f, "SC-293: no automatic Makeup or internal fallback when the key is absent");
    const Payload prior{{"version",1},{"uid","org.adidaw.builtin.compressor"},{"params",Payload::object()}};
    check(reopened->loadState("state",Payload::to_cbor(prior)) && reopened->getParam("12").normalized==0.,
          "SC-293: presets without Sidechain revert to the original internal detector");
}
void multibandDynamicsKey() {
    const auto mb = load("org.adidaw.builtin.multiband-dynamics");
    check(mb->sidechainInputChannels() == 2 && mb->configureSidechain(true),
          "SC-293: Multiband Dynamics accepts a stereo device key");
    const auto set = [&](const char* id, double normalized) {
        return mb->setParam(id, ParamValue::fromNormalized(normalized));
    };
    // Enable external sidechain at 100% mix and compress strongly above -30 dB on all bands.
    check(set("17", 0.625) && set("18", 0.625) && set("19", 0.625) &&
              set("23", 0.0) && set("24", 0.0) && set("25", 0.0) &&
              set("35", 1.0) && set("37", 1.0),
          "SC-293: configure Multiband Dynamics for external sidechain compression");
    mb->prepare(48000, 64);
    std::array<float, 64> signal{}, left{}, right{}, key{};
    float* input[]{signal.data(), signal.data()};
    float* side[]{key.data(), key.data()};
    float* output[]{left.data(), right.data()};
    NodeIo io;
    io.in = input; io.out = output; io.channels = 2; io.sidechain = side; io.frames = 64;
    auto runTone = [&](float progAmp, float keyAmp) {
        double phase = 0.0;
        double sum = 0.0;
        for (int b = 0; b < 400; ++b) {
            for (std::size_t i = 0; i < 64; ++i) {
                const float s = static_cast<float>(std::sin(phase));
                signal[i] = progAmp * s;
                key[i] = keyAmp * s;
                phase += 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
            }
            mb->process(io);
            if (b >= 350)
                for (float v : left) sum += static_cast<double>(v) * v;
        }
        return sum;
    };
    const double silentKey = runTone(0.05f, 0.0f);
    const double loudKey = runTone(0.05f, 0.9f);
    check(silentKey > 0.0 && loudKey < silentKey * 0.25,
          "SC-293: external key ducks Multiband Dynamics programme audio");
    check(set("43", 1.0), "SC-293: enable Multiband Dynamics Sidechain Listen");
    const double listened = runTone(0.0f, 0.5f);
    check(listened > 1.0, "SC-293: Sidechain Listen plays the external key");
    check(set("43", 0.0), "SC-293: disable Sidechain Listen");
    const auto reopened = load("org.adidaw.builtin.multiband-dynamics");
    check(reopened->loadState("state", mb->saveState("state")) &&
              reopened->getParam("35").normalized == 1.0,
          "SC-293: Multiband Dynamics save/load preserves Sidechain On");
}
void glueCompressorAndGateKey() {
    // SC-302: Glue Compressor accepts stereo external sidechain key with Gain, Mix, and Listen.
    {
        const auto glue = load("org.adidaw.builtin.glue-compressor");
        check(glue->sidechainInputChannels() == 2 && glue->configureSidechain(true),
              "SC-302: Glue Compressor accepts a stereo device key");
        const auto set = [&](const char* id, double normalized) {
            return glue->setParam(id, ParamValue::fromNormalized(normalized));
        };
        // Threshold -20 dB (0.5), Ratio 10:1 (1.0), Attack 0.01ms (0.0), Range 70 dB (1.0), Sidechain ON ("9"), Mix 100% ("11").
        check(set("1", 0.5) && set("2", 1.0) && set("3", 0.0) && set("4", 0.0) && set("9", 1.0) && set("11", 1.0),
              "SC-302: configure Glue Compressor external sidechain");
        glue->prepare(48000, 64);
        std::array<float, 64> signal{}, left{}, right{}, zero{}, key{};
        float* input[]{signal.data(), signal.data()};
        float* side[]{zero.data(), key.data()};
        float* output[]{left.data(), right.data()};
        NodeIo io;
        io.in = input; io.out = output; io.channels = 2; io.sidechain = side; io.frames = 64;
        signal.fill(0.04f);
        key.fill(0.9f);
        for (int i = 0; i < 64; ++i) glue->process(io);
        check(left.back() > 0.f && left.back() < 0.015f && right.back() == left.back(),
              "SC-302: Glue Compressor external key ducks programme audio");
        // Listen outputs the scaled/mixed trigger directly.
        check(set("12", 1.0), "SC-302: enable Glue Compressor S/C Listen");
        glue->process(io);
        check(std::abs(left.back()) < 1e-6f && std::abs(right.back() - 0.9f) < 1e-5f,
              "SC-302: Glue Compressor S/C Listen auditions external key");
        // S/C Mix = 50% blends programme and external key; S/C Gain = -24 dB cuts external key.
        check(set("11", 0.5), "SC-302: set Glue Compressor S/C Mix to 50%");
        glue->process(io);
        check(std::abs(left.back() - 0.02f) < 1e-5f && std::abs(right.back() - 0.47f) < 1e-4f,
              "SC-302: Glue Compressor S/C Mix blends programme and external key");
        check(set("12", 0.0) && set("11", 1.0) && set("10", 0.0),
              "SC-302: disable Glue Compressor Listen and lower S/C Gain to -24 dB");
        key.fill(0.3f);
        for (int i = 0; i < 1200; ++i) glue->process(io);
        check(std::abs(left.back() - 0.04f) < 1e-4f,
              "SC-302: Glue Compressor -24 dB key gain leaves quiet programme unducked");
        check(set("10", 0.75), "SC-302: raise Glue Compressor S/C Gain to +12 dB");
        for (int i = 0; i < 64; ++i) glue->process(io);
        check(left.back() < 0.015f, "SC-302: Glue Compressor +12 dB key gain drives reduction");
        // Old preset without Sidechain defaults back to internal detector.
        const Payload prior{{"version", 1}, {"uid", "org.adidaw.builtin.glue-compressor"}, {"params", Payload::object()}};
        const auto reopened = load("org.adidaw.builtin.glue-compressor");
        check(reopened->loadState("state", Payload::to_cbor(prior)) && reopened->getParam("9").normalized == 0.0,
              "SC-302: Glue Compressor presets without Sidechain revert to internal detection");
    }
    // SC-302: Gate accepts stereo external sidechain key with Gain, Mix, and Listen (including lookahead isolation).
    {
        const auto gate = load("org.adidaw.builtin.gate");
        check(gate->sidechainInputChannels() == 2 && gate->configureSidechain(true),
              "SC-302: Gate accepts a stereo device key");
        const auto set = [&](const char* id, double normalized) {
            return gate->setParam(id, ParamValue::fromNormalized(normalized));
        };
        // Threshold -20 dB (0.75), Lookahead 10ms (1.0), Sidechain ON ("9"), Mix 100% ("11").
        check(set("1", 0.75) && set("8", 1.0) && set("9", 1.0) && set("11", 1.0),
              "SC-302: configure Gate external sidechain with 10 ms lookahead");
        gate->prepare(48000, 64);
        std::array<float, 64> signal{}, left{}, right{}, key{};
        float* input[]{signal.data(), signal.data()};
        float* side[]{key.data(), key.data()};
        float* output[]{left.data(), right.data()};
        NodeIo io;
        io.in = input; io.out = output; io.channels = 2; io.sidechain = side; io.frames = 64;
        // Loud programme with silent external key stays gated (closed).
        signal.fill(0.5f);
        key.fill(0.0f);
        for (int i = 0; i < 64; ++i) gate->process(io);
        check(std::abs(left.back()) < 1e-5f,
              "SC-302: silent external key keeps Gate closed despite loud programme");
        // External key above threshold opens Gate to pass programme audio.
        key.fill(0.5f);
        for (int i = 0; i < 64; ++i) gate->process(io);
        check(std::abs(left.back() - 0.5f) < 1e-4f,
              "SC-302: external key above threshold opens Gate to pass programme");
        // S/C Listen plays external key without leaking into dry track after Listen stops.
        signal.fill(0.04f);
        key.fill(0.8f);
        check(set("12", 1.0), "SC-302: enable Gate S/C Listen");
        for (int i = 0; i < 16; ++i) gate->process(io);
        check(std::abs(left.back() - 0.8f) < 1e-5f, "SC-302: Gate S/C Listen auditions external key");
        check(set("12", 0.0), "SC-302: disable Gate S/C Listen");
        gate->process(io);
        check(std::abs(left.front() - 0.04f) < 1e-5f && std::abs(left.back() - 0.04f) < 1e-5f,
              "SC-302: stopping Gate S/C Listen leaks no delayed key into the programme");
        // S/C Gain -24 dB closes Gate on moderate key; +12 dB re-opens it.
        check(set("10", 0.0), "SC-302: lower Gate S/C Gain to -24 dB");
        key.fill(0.3f);
        for (int i = 0; i < 400; ++i) gate->process(io);
        check(std::abs(left.back()) < 1e-4f, "SC-302: Gate -24 dB key gain closes Gate");
        check(set("10", 0.75), "SC-302: raise Gate S/C Gain to +12 dB");
        for (int i = 0; i < 64; ++i) gate->process(io);
        check(std::abs(left.back() - 0.04f) < 1e-4f, "SC-302: Gate +12 dB key gain re-opens Gate");
        // Old preset without Sidechain defaults back to internal detector.
        const Payload prior{{"version", 1}, {"uid", "org.adidaw.builtin.gate"}, {"params", Payload::object()}};
        const auto reopened = load("org.adidaw.builtin.gate");
        check(reopened->loadState("state", Payload::to_cbor(prior)) && reopened->getParam("9").normalized == 0.0,
              "SC-302: Gate presets without Sidechain revert to internal detection");
    }
}
#endif
void catalogueAndHost() {
#if ADI_WITH_PD
    compressorKey();
    compressorKeyMix();
    multibandDynamicsKey();
    glueCompressorAndGateKey();
#endif
#if ADI_WITH_PD
    if (findBrowserDevice("org.adidaw.builtin.limiter")) limiterDevice();
    if (findBrowserDevice("org.adidaw.builtin.limiter")) limiterReopened();
    if (findBrowserDevice("org.adidaw.builtin.compressor")) compressorReopened();
#endif
    browserDynamics("org.adidaw.builtin.limiter", "Limiter", "4", 288);
    browserDynamics("org.adidaw.builtin.gate", "Gate", "8", 480);
    browserDynamics("org.adidaw.builtin.glue-compressor", "Glue Compressor", "8", 0);
    browserDynamics("org.adidaw.builtin.compressor", "Compressor", "6", 480);
    const auto midiEffects = std::count_if(builtinCatalog().begin(), builtinCatalog().end(),
        [](const auto& info) { return info.category == "MIDI Effects"; });
    check(builtinCatalog().size()==25 + static_cast<std::size_t>(midiEffects) && !findBuiltin("unregistered"),"catalogue has stable known entries and rejects unknown UID");
    std::set<std::string_view> identities;int available=0;
    for(const auto& info:builtinCatalog()) {
        check(identities.insert(info.uid).second && !info.name.empty() && !info.category.empty() && !info.group.empty(),"catalogue identities are unique and labels/category/folder are present");
        std::string error;auto ref=reference(std::string(info.uid));DeviceRequest request;request.ref=&ref;
        auto instance=makeBuiltinDevice(request,error);
        if(!info.available){check(!instance && !error.empty(),"unavailable backend refuses by name");continue;}
        ++available;check(instance && instance->loaded() && instance->identity().uid==info.uid && (info.category=="MIDI Effects" ? instance->producesNotes() : !builtinDeclarations(info.uid).empty()),"canonical factory creates supported device without a binary scan or file path");
        if(!instance)continue;
        check(instance->wantsDeviceTransport()==info.usesTransportPosition,
              "host transport demand follows the catalog capability");
        check(instance->paramCount()>0 && instance->paramAt(0) && instance->findParam(instance->paramAt(0)->id),"declared parameter identities and descriptors are readable");
        instance->prepare(48000,64);
        std::array<std::array<float,64>,2> input{},output{};float* in[]={input[0].data(),input[1].data()};float* out[]={output[0].data(),output[1].data()};
        NodeIo io;io.in=in;io.out=out;io.channels=2;io.frames=64;
        instance->process(io);
        allocations.store(0,std::memory_order_relaxed);counting=true;
        {audio::CallbackScope callback;for(int block=0;block<4;++block)instance->process(io);}
        counting=false;
        check(allocations.load(std::memory_order_relaxed)==0,"canonical built-in processing allocates nothing");
    }
#if ADI_WITH_PD
    check(available==25 + midiEffects,"all registered native canonical factories are available");
#else
    check(available==midiEffects,"PD-disabled build loads native MIDI effects");
#endif
    auto fake=reference("not.a.builtin");DeviceRequest request;request.ref=&fake;std::string error;
    check(!makeBuiltinDevice(request,error) && !error.empty(),"unknown internal reference stays a named placeholder failure");
    int delegated=0;
    auto composed=withBuiltinDevices([&](const DeviceRequest&,std::string& message){++delegated;message="external";return std::unique_ptr<DeviceInstance>{};});
    fake.format="clap";(void)composed(request,error);
    check(delegated==1 && error=="external","composition retains external-format loader");
}
void paramsAndState() {
#if ADI_WITH_PD
    {
        const auto dynamics = load("org.adidaw.builtin.multiband-dynamics");
        for (const auto *id : {"23", "24", "25", "26", "27", "28"}) {
            const bool above = std::stoi(id) <= 25;
            const auto four = dynamics->paramValueFromText(id, "1 : 4.00");
            const auto limit = dynamics->paramValueFromText(id, "1 : inf");
            check(dynamics->paramText(id, above ? .5 : .75) == "1 : 1.00" &&
                  dynamics->paramText(id, above ? .125 : .9375) == "1 : 4.00" &&
                  four.normalized && *four.normalized == (above ? .125 : .9375) &&
                  dynamics->paramValueFromText(id, "1:4").normalized == four.normalized &&
                  dynamics->paramValueFromText(id, "4").normalized == four.normalized &&
                  limit.normalized && *limit.normalized == (above ? 0. : 1.) &&
                  dynamics->paramText(id, *limit.normalized) == "1 : inf",
                  "Multiband compression reads and types Live's 1 : ratio");
            const auto expand = dynamics->paramValueFromText(id, "1 : 0.50");
            check(expand.normalized && *expand.normalized == (above ? 1. : .5) &&
                  dynamics->paramText(id, *expand.normalized) == "1 : 0.50" &&
                  !dynamics->paramValueFromText(id, "1:0").normalized &&
                  !dynamics->paramValueFromText(id, "4:1").normalized &&
                  !dynamics->paramValueFromText(id, "1 : nonsense").normalized,
                  "Multiband expansion uses fractional ratios and rejects inverted or invalid input");
            const auto quarter = dynamics->paramValueFromText(id, "1:0.25");
            check(above ? !quarter.normalized : quarter.normalized && *quarter.normalized == 0. &&
                  dynamics->paramText(id, 0.) == "1 : 0.25", "only Below reaches 1 : 0.25");
        }
    }
    {
        const auto echo = load("org.adidaw.builtin.echo");
        for (const auto* id : {"6", "7", "25"}) {
            const auto note = echo->paramValueFromText(id, "1/60");
            check(note.normalized && echo->setParam(id, ParamValue::fromNormalized(*note.normalized)) &&
                  echo->paramText(id, echo->getParam(id).normalized) == "1/60",
                  "Echo's Pd note time accepts and displays a 1/60 division");
            for (const char* odd : {"3/16", "5/16", "7/16"}) {
                const auto div = echo->paramValueFromText(id, odd);
                check(div.normalized && echo->setParam(id, ParamValue::fromNormalized(*div.normalized)) &&
                      echo->paramText(id, echo->getParam(id).normalized) == odd,
                      "Echo preserves odd-sixteenth note divisions without snapping to powers of two");
            }
            const auto eighth = echo->paramValueFromText(id, "1/8");
            check(eighth.normalized && echo->setParam(id, ParamValue::fromNormalized(*eighth.normalized)) &&
                  echo->paramText(id, echo->getParam(id).normalized) == "1/8",
                  "Echo keeps a standard 1/8 synced value at 1/8");
        }
        const auto freeNote = echo->paramValueFromText("6", "0.731 qn");
        check(freeNote.normalized && echo->paramText("6", *freeNote.normalized) == "0.731 qn" &&
              echo->paramText("6", -1.0) == "1/64" && echo->paramText("6", 2.0) == "1/1",
              "Echo keeps an unmatched quarter-note value and clamps positions to the declared range");
        check(echo->paramText("2", echo->getParam("2").normalized).ends_with(" ms") &&
              !echo->paramValueFromText("2", "1/60").normalized &&
              !echo->paramValueFromText("6", "1/0").normalized,
              "Echo distinguishes free delay time from note divisions and refuses a zero denominator");

        const auto *input = echo->findParam("13");
        const auto *feedback = echo->findParam("15");
        const auto *rate = echo->findParam("24");
        check(input && input->minReal == -100 && input->maxReal == 39 &&
              feedback && feedback->maxReal == 150 && rate && rate->maxReal == 40,
              "Echo exposes Live's input, feedback and modulation ranges");
        const auto silent = echo->paramValueFromText("13", "-inf dB");
        check(silent.normalized && *silent.normalized == 0 &&
              echo->setParam("13", ParamValue::fromNormalized(*silent.normalized)) &&
              echo->paramText("13", 0) == "-inf dB" && echo->paramText("13", 1) == "39 dB" &&
              echo->paramText("15", 1) == "150 %" && echo->paramText("24", 1) == "40 Hz",
              "Echo's expanded endpoints display as Live's do, including -inf dB");

        // A song saved before the Live 12 ranges stores old positions and the
        // real values beside them. The real values must win, not be rescaled by
        // the new normalized ranges (ADR-0188 d3), and non-power-of-2 synced
        // divisions (such as 3/16 = 0.75 qn) must stay exact.
        Payload old = Payload::object();
        old["version"] = 1;
        old["uid"] = "org.adidaw.builtin.echo";
        old["params"] = {{"6", std::log(0.75 / 0.0625) / std::log(4.0 / 0.0625)},
                         {"13", 1.}, {"15", 1.}, {"24", 1.}};
        old["real"] = {{"6", .75}, {"13", 24.}, {"15", 95.}, {"24", 20.}};
        old["units"] = {{"6", "qn"}, {"13", "dB"}, {"15", "%"}, {"24", "Hz"}};
        const auto restored = load("org.adidaw.builtin.echo");
        check(restored->loadState("state", Payload::to_cbor(old)) &&
              std::abs(restored->getParam("13").real - 24.) < .001 &&
              std::abs(restored->getParam("15").real - 95.) < .001 &&
              std::abs(restored->getParam("24").real - 20.) < .001 &&
              std::abs(restored->getParam("6").real - .75) < .001 &&
              restored->paramText("6", restored->getParam("6").normalized) == "3/16",
              "old Echo state keeps its input, feedback, LFO rate and odd-sixteenth note values under the new ranges");

        // Pre-real legacy v1 state (positions only, no mappingVersion): must
        // migrate old -24..+24 dB, 0..95%, 0.01..20 Hz positions to the same
        // real values, and re-saving must not double-migrate.
        Payload preReal = Payload::object();
        preReal["version"] = 1;
        preReal["uid"] = "org.adidaw.builtin.echo";
        preReal["params"] = {{"6", std::log(0.75 / 0.0625) / std::log(4.0 / 0.0625)},
                             {"13", 0.5}, {"15", 1.0}, {"24", 1.0}};
        const auto migrated = load("org.adidaw.builtin.echo");
        check(migrated->loadState("state", Payload::to_cbor(preReal)) &&
              std::abs(migrated->getParam("13").real - 0.0) < 1e-3 &&
              std::abs(migrated->getParam("15").real - 95.0) < 1e-3 &&
              std::abs(migrated->getParam("24").real - 20.0) < 1e-2 &&
              std::abs(migrated->getParam("6").real - 0.75) < 1e-4,
              "pre-real legacy Echo state migrates Input 0 dB, Feedback 95%, LfoRate 20 Hz and BeatsL 3/16");
        const auto resaved = migrated->saveState("state");
        const auto reloaded = load("org.adidaw.builtin.echo");
        check(reloaded->loadState("state", resaved) &&
              std::abs(reloaded->getParam("13").real - 0.0) < 1e-3 &&
              std::abs(reloaded->getParam("15").real - 95.0) < 1e-3 &&
              std::abs(reloaded->getParam("24").real - 20.0) < 1e-2 &&
              std::abs(reloaded->getParam("6").real - 0.75) < 1e-4,
              "re-saved Echo state reloads without double migration");

        // Automation on BeatsL (param 6) must hit odd sixteenths (3/16 = 0.75 qn
        // = 18000 samples at 120 BPM, 48 kHz), never snapping to 1/4 (24000).
        const auto automated = load("org.adidaw.builtin.echo");
        check(automated->setParam("4", ParamValue::fromNormalized(1.0)) &&
              automated->setParam("5", ParamValue::fromNormalized(1.0)) &&
              automated->setParam("15", ParamValue::fromNormalized(0.0)) &&
              automated->setParam("49", ParamValue::fromNormalized(1.0)),
              "Echo configured for synced impulse automation check");
        automated->prepare(48000, 64);
        const auto threeSixteenths = automated->paramValueFromText("6", "3/16");
        std::vector<float> inL(25600), inR(25600), outL(25600), outR(25600);
        inL[0] = 1.0f;
        inR[0] = 1.0f;
        TransportInfo transport;
        transport.bpm = 120.0;
        transport.playing = true;
        Event ev{};
        ev.frame = 0;
        ev.type = EventType::ParamValue;
        ev.paramId = 6;
        ev.value = threeSixteenths.normalized.value_or(0.0);
        for (std::size_t pos = 0; pos < inL.size(); pos += 64) {
            const float* inPtrs[2]{inL.data() + pos, inR.data() + pos};
            float* outPtrs[2]{outL.data() + pos, outR.data() + pos};
            NodeIo io;
            io.in = inPtrs;
            io.out = outPtrs;
            io.channels = 2;
            io.frames = 64;
            io.transport = &transport;
            if (pos == 0) io.events = EventSpan{&ev, 1};
            automated->process(io);
        }
        check(std::abs(outL[18000] - 1.0f) < 1e-4f && std::abs(outL[24000]) < 1e-5f,
              "Echo BeatsL automation plays exact 3/16 delay (18000 samples) without snapping to 1/4");
    }
    {
        const auto shifter = load("org.adidaw.builtin.shifter");
        shifter->prepare(48000, 64);
        check(shifter->latencySamples() == 1920, "Shifter host reports 1920 samples latency in default Pitch 80 ms");
        // Pitch mode display & ranges
        check(shifter->paramText("2", 0.0) == "-24.0 st" && shifter->paramText("2", 1.0) == "24.0 st",
              "Shifter Pitch Coarse displays +/-24 st");
        check(shifter->paramText("3", 0.0) == "-50 ct" && shifter->paramText("3", 1.0) == "50 ct",
              "Shifter Pitch Fine displays +/-50 ct");
        check(shifter->paramText("23", 1.0) == "24.0 st" && shifter->paramText("27", 0.0) == "-24.0 st",
              "Shifter Pitch LFO/Env amounts display +/-24 st");
        // Freq mode display & text parsing
        check(shifter->setParam("1", ParamValue::fromNormalized(0.5)), "Shifter switches to Freq mode");
        check(shifter->paramText("2", 0.0) == "-5.00 kHz" && shifter->paramText("2", 0.5) == "0.0 Hz" &&
                  shifter->paramText("2", 1.0) == "5.00 kHz",
              "Shifter Freq Coarse displays +/-5.00 kHz");
        check(shifter->paramText("3", 0.0) == "-500.0 Hz" && shifter->paramText("3", 1.0) == "500.0 Hz",
              "Shifter Freq Fine displays +/-500 Hz");
        check(shifter->paramText("23", 1.0) == "5.00 kHz" && shifter->paramText("27", 0.0) == "-5.00 kHz" &&
                  shifter->paramText("27", 1.0) == "5.00 kHz",
              "Shifter Freq LFO/Env amounts display 0..5 kHz / +/-5 kHz (not 24 kHz)");
        const auto parsedFreq = shifter->paramValueFromText("2", "1 kHz");
        check(parsedFreq.normalized && shifter->paramText("2", *parsedFreq.normalized) == "1.00 kHz",
              "Shifter Freq Coarse parses kHz text onto the curved scale");
        // Ring mode display & text parsing
        check(shifter->setParam("1", ParamValue::fromNormalized(1.0)), "Shifter switches to Ring mode");
        check(shifter->paramText("2", 0.0) == "10.0 Hz" && shifter->paramText("2", 1.0) == "5.00 kHz",
              "Shifter Ring Coarse displays 10.0 Hz .. 5.00 kHz");
        const auto parsedRing = shifter->paramValueFromText("2", "440 Hz");
        check(parsedRing.normalized && shifter->paramText("2", *parsedRing.normalized) == "440.0 Hz",
              "Shifter Ring Coarse parses Hz text onto the log scale");
        // Legacy saved-song migration (v1 state without mappingVersion):
        // 1) Old Pitch state: Coarse +12 (on -48..48 -> norm 0.625), Fine +25 (on -100..100 -> norm 0.625), DelayRate 4 Hz (250 ms)
        Payload legacyPitch = {
            {"version", 1}, {"uid", "org.adidaw.builtin.shifter"},
            {"params", {{"1", 0.0}, {"2", 0.625}, {"3", 0.625}, {"9", std::log(40.0) / std::log(10000.0)}}},
            {"real", {{"1", 0.0}, {"2", 12.0}, {"3", 25.0}, {"9", 4.0}}},
            {"units", {{"1", ""}, {"2", ""}, {"3", ""}, {"9", "Hz"}}}
        };
        check(shifter->loadState("state", Payload::to_cbor(legacyPitch)), "legacy v1 Pitch state loads");
        check(std::abs(shifter->getParam("2").real - 12.0) < 1e-4 &&
                  std::abs(shifter->getParam("3").real - 25.0) < 1e-4 &&
                  std::abs(shifter->getParam("9").real - 250.0) < 0.5,
              "legacy Pitch Coarse +12 st, Fine +25 ct, DelayRate 4 Hz map to +12 st, +25 ct, 250 ms");
        // Re-save and reload must NOT double-migrate.
        const auto resaved = shifter->saveState("state");
        auto reloaded = load("org.adidaw.builtin.shifter");
        check(reloaded->loadState("state", resaved) &&
                  std::abs(reloaded->getParam("2").real - 12.0) < 1e-4 &&
                  std::abs(reloaded->getParam("9").real - 250.0) < 0.5,
              "re-saved Shifter state reloads without double migration");
        // 2) Old Freq state: Coarse 0.25 (old 250 Hz), Fine 50 (old +50 Hz), LfoAmount 0.5 (old 500 Hz), EnvAmount -0.5 (old -500 Hz)
        Payload legacyFreq = {
            {"version", 1}, {"uid", "org.adidaw.builtin.shifter"},
            {"params", {{"1", 0.5}, {"2", (0.25 + 48.0) / 96.0}, {"3", 0.75}, {"23", 0.5 / 24.0}, {"27", (-0.5 + 24.0) / 48.0}}},
            {"real", {{"1", 1.0}, {"2", 0.25}, {"3", 50.0}, {"23", 0.5}, {"27", -0.5}}},
            {"units", {{"1", ""}, {"2", ""}, {"3", ""}, {"23", ""}, {"27", ""}}}
        };
        check(shifter->loadState("state", Payload::to_cbor(legacyFreq)), "legacy v1 Freq state loads");
        check(shifter->paramText("2", shifter->getParam("2").normalized) == "250.0 Hz" &&
                  shifter->paramText("3", shifter->getParam("3").normalized) == "50.0 Hz" &&
                  shifter->paramText("23", shifter->getParam("23").normalized) == "500.0 Hz" &&
                  shifter->paramText("27", shifter->getParam("27").normalized) == "-500.0 Hz",
              "legacy Freq Coarse/Fine/LFO/Env values map to exact equivalent Hz");
        // 3) Old Ring state: Coarse 0.5 (old 500 Hz)
        Payload legacyRing = {
            {"version", 1}, {"uid", "org.adidaw.builtin.shifter"},
            {"params", {{"1", 1.0}, {"2", (0.5 + 48.0) / 96.0}}},
            {"real", {{"1", 2.0}, {"2", 0.5}}},
            {"units", {{"1", ""}, {"2", ""}}}
        };
        check(shifter->loadState("state", Payload::to_cbor(legacyRing)), "legacy v1 Ring state loads");
        check(shifter->paramText("2", shifter->getParam("2").normalized) == "500.0 Hz",
              "legacy Ring Coarse 0.5 maps to 500.0 Hz");
    }
    {
        const auto redux = load("org.adidaw.builtin.redux");
        check(redux->paramText("1", 1.0) == "Off" && redux->paramText("1", 0.0) == "20.0 Hz",
              "Redux Rate displays Off at top and 20.0 Hz at bottom");
        check(redux->paramText("3", 1.0) == "Off" && redux->paramText("3", 0.0) == "1.0 bits",
              "Redux Bits displays Off at top and 1.0 bits at bottom");
        const auto rate40k = redux->paramValueFromText("1", "40 kHz");
        check(rate40k.normalized && redux->paramText("1", *rate40k.normalized) == "40.00 kHz",
              "Redux Rate parses 40 kHz as active 40.00 kHz (distinct from Off)");
        const auto rateOff = redux->paramValueFromText("1", "Off");
        check(rateOff.normalized && *rateOff.normalized == 1.0 && redux->paramText("1", *rateOff.normalized) == "Off",
              "Redux Rate parses Off");
        const auto bits16 = redux->paramValueFromText("3", "16 bits");
        check(bits16.normalized && redux->paramText("3", *bits16.normalized) == "16.0 bits",
              "Redux Bits parses 16 bits as active (distinct from Off)");
        const auto bitsOff = redux->paramValueFromText("3", "Off");
        check(bitsOff.normalized && *bitsOff.normalized == 1.0 && redux->paramText("3", *bitsOff.normalized) == "Off",
              "Redux Bits parses Off");
        // Legacy v1 Redux state: old Rate 48000 -> Off, old Bits 24 -> Off; old Rate 7800, Bits 7 preserved.
        Payload legacyOff = {
            {"version", 1}, {"uid", "org.adidaw.builtin.redux"},
            {"params", {{"1", 1.0}, {"3", 1.0}}},
            {"real", {{"1", 48000.0}, {"3", 24.0}}},
            {"units", {{"1", "Hz"}, {"3", "bits"}}}
        };
        check(redux->loadState("state", Payload::to_cbor(legacyOff)), "legacy v1 Redux max state loads");
        check(redux->paramText("1", redux->getParam("1").normalized) == "Off" &&
                  redux->paramText("3", redux->getParam("3").normalized) == "Off",
              "legacy Redux Rate 48000 Hz and Bits 24 migrate to Off");
        Payload legacyActive = {
            {"version", 1}, {"uid", "org.adidaw.builtin.redux"},
            {"params", {{"1", std::log(7800.0 / 20.0) / std::log(48000.0 / 20.0)}, {"3", 6.0 / 23.0}}},
            {"real", {{"1", 7800.0}, {"3", 7.0}}},
            {"units", {{"1", "Hz"}, {"3", "bits"}}}
        };
        check(redux->loadState("state", Payload::to_cbor(legacyActive)), "legacy v1 Redux active state loads");
        check(std::abs(redux->getParam("1").real - 7800.0) < 1.0 &&
                  std::abs(redux->getParam("3").real - 7.0) < 1e-4,
              "legacy Redux Rate 7800 Hz and Bits 7 keep exact active values");
        const auto resaved = redux->saveState("state");
        auto reloaded = load("org.adidaw.builtin.redux");
        check(reloaded->loadState("state", resaved) &&
                  std::abs(reloaded->getParam("1").real - 7800.0) < 1.0 &&
                  std::abs(reloaded->getParam("3").real - 7.0) < 1e-4,
              "re-saved Redux state reloads cleanly");
    }
    {
        auto blank = load("org.adidaw.builtin.reverb", "");
        check(blank->findParam("2")->name == "LowCut" && blank->findParam("29")->minReal == -60 &&
              Payload::from_cbor(blank->saveState("state")).value("parameterVersion", 0) == 1,
              "DF-E130: blank Reverb refs play and save as v1");
        auto old = load("org.adidaw.builtin.reverb");
        check(old->findParam("23")->maxReal == 20 && old->findParam("2")->name == "LowCut" &&
              old->findParam("4")->name == "HighCut" && old->findParam("29")->minReal == -60,
              "v1 Reverb automation retains its original normalized domains");
        auto ref = reference("org.adidaw.builtin.reverb");
        ref.version = "2";
        DeviceRequest req;
        req.ref = &ref;
        std::string why;
        auto live = makeBuiltinDevice(req,why);
        check(old->setParam("23",ParamValue::fromNormalized(.5)) &&
              live && live->loadState("state",old->saveState("state")) &&
              std::abs(live->getParam("23").real-std::sqrt(2.)) < 1e-5 &&
              std::abs(live->getParam("2").real-std::sqrt(1200000.)) < .01 &&
              std::abs(live->getParam("4").real-std::log2(120.)) < 1e-4,
              "v1 Reverb preset keeps decay and the original input band edges");
        for (bool lowOnly : {false, true}) {
            old->setParam("1", ParamValue::fromNormalized(lowOnly ? 1 : 0));
            old->setParam("2", ParamValue::fromNormalized(1));
            old->setParam("3", ParamValue::fromNormalized(lowOnly ? 0 : 1));
            old->setParam("4", ParamValue::fromNormalized(0));
            check(live && live->loadState("state",old->saveState("state")) &&
                  std::abs(live->getParam("2").real * std::exp2(live->getParam("4").real *
                      (lowOnly ? -.5 : .5)) - (lowOnly ? 2000. : 1000.)) < .01,
                  "a crossed v1 cutoff preserves the active edge");
            auto impulse = [lowOnly](DeviceInstance& device, bool automate) {
                std::array<float,512> input{}, left{}, right{};
                input.front() = 1;
                float* in[]{input.data(),input.data()};
                float* out[]{left.data(),right.data()};
                NodeIo io;
                io.in=in; io.out=out; io.channels=2; io.frames=512;
                Event mod{};
                mod.type=EventType::ParamMod; mod.paramId=lowOnly ? 2u : 4u;
                mod.value=lowOnly ? 1. : -1.;
                if (automate) io.events={&mod,1};
                device.prepare(48000,512);
                device.process(io);
                device.release();
                return left;
            };
            const auto before = impulse(*old,true);
            const auto after = impulse(*live,false);
            check(std::any_of(before.begin()+120,before.end(),[](float x) { return std::abs(x) > .001f; }) &&
                  std::equal(before.begin(),before.end(),after.begin(),
                             [](float a,float b) { return std::abs(a-b) < 1.e-5f; }),
                  "v1 edge modulation clamps and sounds like the imported preset");
        }
        check(live && live->findParam("23")->maxReal == 60 && live->findParam("2")->name == "Freq" &&
              live->findParam("4")->name == "Width" && live->paramText("29",0) == "-inf dB" &&
              live->paramValueFromText("30","-inf dB").normalized == 0., "new Reverb uses Live ranges and silence");
    }
    {
        const auto phaser = load("org.adidaw.builtin.phaser-flanger");
        const auto *notches = phaser->findParam("2");
        const auto *rate = phaser->findParam("8");
        const auto *feedback = phaser->findParam("20");
        const auto *offset = phaser->findParam("31");
        const auto *warmth = phaser->findParam("29");
        check(notches && notches->maxReal == 42 && rate && rate->maxReal == 40 &&
              feedback && feedback->maxReal == 99 && warmth && warmth->maxReal == 100 &&
              offset && offset->name == "LFO 1 Offset" && offset->maxReal == 360,
              "Phaser-Flanger exposes Live's notches, rate, feedback, LFO offset and Warmth ranges");

        Payload old = Payload::object();
        old["version"] = 1;
        old["uid"] = "org.adidaw.builtin.phaser-flanger";
        old["params"] = {{"2", 1.}, {"8", 1.}, {"20", 1.}, {"29", .5}};
        old["real"] = {{"2", 8.}, {"8", 20.}, {"20", 95.}, {"29", 50.}};
        old["units"] = {{"2", ""}, {"8", "Hz"}, {"20", "%"}, {"29", "%"}};
        const auto restored = load("org.adidaw.builtin.phaser-flanger");
        check(restored->loadState("state", Payload::to_cbor(old)) &&
              std::abs(restored->getParam("2").real - 8.) < .001 &&
              std::abs(restored->getParam("8").real - 20.) < .001 &&
              std::abs(restored->getParam("20").real - 95.) < .001 &&
              std::abs(restored->getParam("29").real - 50.) < .001 &&
              restored->getParam("31").real == 0,
              "old Phaser-Flanger state keeps its ranges and defaults the newly exposed LFO Offset");
    }
    auto instance=load("org.adidaw.builtin.utility");
    const auto roundTrip = [&](const char* id, double position, const char* text) {
        const auto parsed = instance->paramValueFromText(id,text);
        check(instance->paramText(id,position) == text && parsed.normalized &&
              std::abs(*parsed.normalized-position) < 1e-8, text);
    };
    roundTrip("11",0.,"-inf dB");
    roundTrip("12",.25,"25L");
    roundTrip("12",.5,"C");
    roundTrip("12",1.,"50R");
    roundTrip("6",.25,"50M");
    roundTrip("6",.5,"0");
    roundTrip("6",1.,"100S");
    check(!instance->paramValueFromText("12","51L").normalized &&
          !instance->paramValueFromText("6","50R").normalized, "Utility refuses invalid directional values");
    check(instance->findParam("1")->shape==ParamShape::Switch && instance->findParam("3")->shape==ParamShape::Menu &&
          instance->findParam("11")->shape==ParamShape::Continuous && instance->findParam("11")->hasRealRange,"control shapes and real units follow declarations");
    check(instance->paramText("3",1)=="Stereo" && instance->paramText("9",0).find("Hz")!=std::string::npos,"host renders menu items and declared units");
    check(instance->setParam("11",ParamValue::fromNormalized(0.8)) && std::abs(instance->getParam("11").real-4)<1e-4,"normalized setter exposes its real value before the next process block");
    const auto saved=instance->saveState("state");auto payload=Payload::from_cbor(saved);payload["future"]={{"kept",7}};payload["params"]["future-param"]=0.3;
    check(instance->loadState("state",Payload::to_cbor(payload)),"known state accepts and retains future fields and unknown parameter IDs");
    const auto kept=Payload::from_cbor(instance->saveState("state"));
    check(kept.at("future")==payload.at("future") && kept.at("params").at("future-param")==0.3,"state round trip preserves future opaque fields");
    payload["params"]["1"]=1.0;payload["params"]["11"]=-1.0;
    const auto before=instance->getParam("1").normalized;
    check(!instance->loadState("state",Payload::to_cbor(payload)) && instance->getParam("1").normalized==before,"bad later state value refuses before any parameter changes");
    check(!instance->setParam("missing",ParamValue{}) && !instance->setParam("11",ParamValue::fromNormalized(2)) &&
          !instance->loadState("state",{1,2,3}) && !instance->loadState("component",saved),"missing parameters, bad values and unsupported/malformed state refuse");
    {
        auto blank = load("org.adidaw.builtin.auto-filter", "");
        check(blank->paramText("2", 0) == "6" && blank->paramText("38", .8) == "BP" &&
              Payload::from_cbor(blank->saveState("state")).value("parameterVersion", 0) == 1,
              "DF-E130: blank Auto Filter refs play and save as v1");
        auto old = load("org.adidaw.builtin.auto-filter");
        check(old->paramText("2",0) == "6" && old->paramText("2",1) == "48" &&
              old->paramText("38",.8) == "BP", "v1 Auto Filter lanes retain their old choices");
        auto ref = reference("org.adidaw.builtin.auto-filter");
        ref.version = "2";
        DeviceRequest req;
        req.ref = &ref;
        std::string why;
        auto live = makeBuiltinDevice(req,why);
        check(live && live->findParam("2")->shape == ParamShape::Menu && live->paramText("2",0) == "12" &&
              live->paramText("2",1) == "24" && live->paramText("38",.8) == "Notch",
              "new Auto Filter presents a two-item Slope menu and Notch");
        check(old->setParam("2",ParamValue::fromNormalized(1./3)) && live &&
              live->loadState("state",old->saveState("state")) && live->getParam("2").normalized == 0.,
              "a v1 12 dB preset stays at 12 dB");
        check(live && live->findParam("1")->stepCount == 11 && live->paramText("1", 1.) == "Low + High" &&
              live->findParam("43") && live->findParam("43")->unit == "Hz",
              "SC-480: append Low + High to Type and a second cutoff to the parameter list");
        for (int ordinal = 0; ordinal < 10; ++ordinal) {
            Payload preset{{"uid", ref.uid}, {"version", 1}, {"parameterVersion", 2},
                           {"params", {{"1", ordinal / 9.}}}};
            check(live && live->loadState("state", Payload::to_cbor(preset)) &&
                  std::abs(live->getParam("1").normalized - ordinal / 10.) < 1.e-6,
                  "SC-480: a normalized-only preset decodes through the original ten choices");
        }
    }
    auto restored=load("org.adidaw.builtin.utility");
    check(restored->loadState("state",saved) && restored->getParam("11").normalized==instance->getParam("11").normalized,"stored state restores parameter intent exactly");
    check(!restored->setExpressionRoute(RouteChoice::NoteExpression) && restored->setExpressionRoute(RouteChoice::MpeMidi),"format route supports its declared MIDI boundary");
    // DF-E57: a partial state (a newer version's added parameters, a partial
    // preset) resets what it omits to the default, not to the value before.
    {
        auto device=load("org.adidaw.builtin.utility");
        check(device->setParam("11",ParamValue::fromNormalized(0.8)) && device->setParam("12",ParamValue::fromNormalized(0.9)),
              "two parameters moved from their defaults");
        const auto held=device->getParam("12").normalized;
        auto partial=Payload::from_cbor(device->saveState("state"));
        // Omitted everywhere the state can carry it: its position, its real value, its unit.
        for(const char* part:{"params","real","units"}) {
            if(partial.contains(part)) {
                partial[part].erase("11");
            }
        }
        check(device->loadState("state",Payload::to_cbor(partial)),"a state without one parameter loads");
        check(std::abs(device->getParam("11").normalized-device->findParam("11")->defaultValue.normalized)<1e-6 &&
              device->getParam("12").normalized==held,
              "the omitted parameter returns to its default; the one the state holds keeps its value (DF-E57)");
    }
#endif
}
void utilityVersions() {
#if ADI_WITH_PD
    constexpr auto uid = "org.adidaw.builtin.utility";
    auto current = load(uid, "2");
    check(current->paramText("3", 0) == "Left" && current->paramText("3", 1./3) == "Stereo" &&
          current->paramText("3", 2./3) == "Right" && current->paramText("3", 1) == "Swap" &&
          std::abs(current->findParam("3")->defaultValue.normalized - 1./3) < 1.e-6,
          "v2 menu order and Stereo default");
    check(current->paramText("3", 1./6 - .0001) == "Left" && current->paramText("3", 1./6) == "Stereo" &&
          current->paramText("3", .4999) == "Stereo" && current->paramText("3", .5) == "Right" &&
          current->paramText("3", 5./6 - .0001) == "Right" && current->paramText("3", 5./6) == "Swap",
          "Channel retains the three half-step switches");
    for (const auto *version : {"1", ""}) {
        auto old = load(uid, version);
        check(old->paramText("3", 1./3) == "Right" && old->paramText("3", 1) == "Stereo" &&
              old->getParam("3").normalized == 1., "v1 and blank keep the old menu and default");
        constexpr int live[] = {0, 2, 3, 1};
        for (int mode = 0; mode < 4; ++mode) {
            old->setParam("3", ParamValue::fromNormalized(mode / 3.));
            auto state = Payload::from_cbor(old->saveState("state"));
            check(state.value("parameterVersion", 0) == 1, "even a blank Utility ref saves an explicit v1 preset");
            if (!*version) state.erase("parameterVersion"); // also cover files saved before versioning
            check(current->loadState("state", Payload::to_cbor(state)) &&
                  std::abs(current->getParam("3").normalized - live[mode] / 3.) < 1.e-6,
                  "old preset loads the same channel into v2");
            const auto saved = current->saveState("state");
            const auto rebased = Payload::from_cbor(saved);
            old->setParam("3", ParamValue::fromNormalized(.5));
            check(rebased.value("parameterVersion", 0) == 2 && rebased.at("real").at("3") == live[mode] &&
                  old->loadState("state", saved) && std::abs(old->getParam("3").normalized - mode / 3.) < 1.e-6,
                  "v2 saves the converted real value and loads back into the old order");
        }
    }
#endif
}
void lowHighMarker() {
#if ADI_WITH_PD
    Project project;
    auto& store = *project.store;
    const auto added = prepareBuiltinInsert(store, "org.adidaw.builtin.auto-filter", 1);
    const auto marked = [&] {
        return store.db().execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.builtin.auto-filter' "
            "AND key='low_high' AND criticality='essential' AND scope_kind='project' AND scope_id IS NULL").getInt() == 1;
    };
    const auto edit = [&](const char* param, double norm, double real) {
        OpRequest op;
        op.opType = "device.setParam";
        op.payload = {{"dev",added.deviceId},{"param",param},{"norm",norm},{"real",real}};
        return OpJournal(store).commit(op).ok;
    };
    check(commitBuiltinInsert(store, added).ok && !marked() && edit("1", 1., 9.) && !marked(),
          "SC-480: an ordinary Auto Filter and the old last Type need no extra marker");
    check(edit("1", 1., 10.) && marked() && store.essentialExtensionProblem().empty(),
          "SC-480: Low + High sets its own essential marker and this reader recognises it");
    check(History(store).undo().ok && !marked() && History(store).redo().ok && marked(),
          "SC-480: undo and redo follow the new Type choice");
    check(edit("1", 0., 0.) && !marked() && edit("43", .5, 632.4555) && marked(),
          "SC-480: the second cutoff also needs the marker independently");
    OpRequest remove;
    remove.opType = "device.remove";
    remove.payload = {{"id", added.deviceId}};
    check(OpJournal(store).commit(remove).ok && !marked() && History(store).undo().ok && marked(),
          "SC-480: deleting and restoring the last user releases and restores the marker");
#endif
}
void parameterMarkers() {
#if ADI_WITH_PD
    Project project;
    auto& store = *project.store;
    const auto marked = [&](const char* uid) {
        SQLite::Statement query(store.db(), "SELECT count(*) FROM extensions WHERE ns=? AND key='parameter_version' "
            "AND scope_kind='project' AND scope_id IS NULL AND criticality='essential' AND min_reader=0 AND data IS NULL");
        query.bind(1, uid);
        return query.executeStep() && query.getColumn(0).getInt() == 1;
    };
    constexpr auto utility = "org.adidaw.builtin.utility";
    check(commitBuiltinInsert(store, prepareBuiltinInsert(store, utility, 1)).ok, "register Utility first");
    for (const auto* uid : {"org.adidaw.builtin.auto-filter", "org.adidaw.builtin.reverb"}) {
        const auto prepared = prepareBuiltinInsert(store, uid, 1);
        check(commitBuiltinInsert(store, prepared).ok && marked(uid), "DF-E130: registration marks each v2 ref");
        check(History(store).undo().ok && !marked(uid) && marked(utility), "DF-E130: undo removes only its own marker");
        check(History(store).redo().ok && marked(uid), "DF-E130: redo restores the device's marker");
        OpRequest remove;
        remove.opType = "device.remove";
        remove.payload = {{"id", prepared.deviceId}};
        check(OpJournal(store).commit(remove).ok && marked(uid), "DF-E130: marker outlives the last device");
    }
    constexpr auto echo = "org.adidaw.builtin.echo";
    check(commitBuiltinInsert(store, prepareBuiltinInsert(store, echo, 1)).ok && !marked(echo),
          "DF-E130: a range upgrade alone has no parameter version marker");
#endif
}
void unusedUtilityReference() {
#if ADI_WITH_PD
    constexpr auto uid = "org.adidaw.builtin.utility";
    for (const std::string version : {"1", ""}) {
        Project project;
        auto &store = *project.store;
        auto &db = store.db();
        db.exec("INSERT INTO plugin_refs(id,format,uid,name,version,subtype,vendor) "
                "VALUES(91,'internal','org.adidaw.builtin.utility','Utility','" + version + "','effect','Legacy');"
                "INSERT INTO device_chains(id,track_id) VALUES(72,1);"
                "INSERT INTO devices(id,chain_id,plugin_ref_id,ord,name) VALUES(85,72,91,0,'Old Utility')");
        const auto original = [&] {
            return db.execAndGet("SELECT version FROM plugin_refs WHERE id=91").getString() == version &&
                   db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.builtin.utility' "
                                 "AND key='parameter_version'").getInt() == 0;
        };
        const auto upgraded = [&] {
            return db.execAndGet("SELECT count(*) FROM plugin_refs WHERE id=91 AND version='2' AND vendor='Legacy'").getInt() == 1 &&
                   db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.builtin.utility' "
                                 "AND key='parameter_version' AND criticality='essential'").getInt() == 1 &&
                   db.execAndGet("SELECT count(*) FROM devices WHERE plugin_ref_id=91").getInt() == 1;
        };
        History history(store);
        auto beside = prepareBuiltinInsert(store, uid, 1);
        check(beside.ok && commitBuiltinInsert(store, beside).ok && original() && history.undo().ok,
              "DF-E129: an existing Utility keeps its order and an insertion beside it uses that order");
        OpRequest remove;
        remove.opType = "device.remove";
        remove.payload = {{"id", 85}};
        check(OpJournal(store).commit(remove).ok && original(), "DF-E129: removal alone leaves the old ref");
        const auto next = prepareBuiltinInsert(store, uid, 1);
        check(next.ok && next.referenceId == 91 && original() && commitBuiltinInsert(store, next).ok && upgraded(),
              "DF-E129: next insertion upgrades the unused ref in place and registers the essential marker");
        check(history.undo().ok && original() && db.execAndGet("SELECT count(*) FROM devices").getInt() == 0,
              "DF-E129: one Undo restores the exact unused legacy version without the marker");
        check(history.undo().ok && original() &&
                  db.execAndGet("SELECT count(*) FROM devices WHERE id=85 AND plugin_ref_id=91").getInt() == 1,
              "DF-E129: Undo of removal then restores the old device on its original ref");
        check(history.redo().ok && original() && history.redo().ok && upgraded(),
              "DF-E129: Redo upgrades only with the new insertion");
    }
#endif
}

void insertionAndHistory() {
    {
        Project project;auto& store=*project.store;auto& db=store.db();
        rows::PluginRef ref;
        ref.uid="test.shell";ref.name="Third-party effect";ref.vendor="Test vendor";ref.version="2.1";
        ref.subtype="effect";ref.pathHint="fixture/shell.vst3";ref.format="vst3";ref.isShell=true;ref.shellId=71;
        const auto added=preparePluginInsert(store,ref,1);
        check(added.ok && commitBuiltinInsert(store,added).ok &&
              db.execAndGet("SELECT shell_id FROM plugin_refs").getInt64()==71 &&
              db.execAndGet("SELECT path_hint FROM plugin_refs").getString()==ref.pathHint,
              "third-party insertion commits the exact resolved plugin identity, path and channel");
        check(History(store).undo().ok && db.execAndGet("SELECT count(*) FROM devices").getInt()==0 &&
              db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==0 &&
              db.execAndGet("SELECT count(*) FROM device_chains").getInt()==0,
              "one Undo removes only the external insertion and its new ref/chain");
        check(History(store).redo().ok && preparePluginInsert(store,ref,1).referenceId==added.referenceId,
              "redo and another insertion reuse the resolved third-party identity");
        db.exec("INSERT INTO tracks(id,kind,name) VALUES (8,'vca','VCA')");
        const auto vca = preparePluginInsert(store, ref, 8);
        check(!vca.ok && vca.error.find("VCA") != std::string::npos && vca.requests.empty(),
              "hosted insertion refuses a VCA before preparing any edits");
        ref.format="au";check(!preparePluginInsert(store,ref,1).ok,"unsupported external formats refuse before mutation");
    }
#if ADI_WITH_PD
    Project project;auto& store=*project.store;auto& db=store.db();
    const auto prepared=prepareBuiltinInsert(store,"org.adidaw.builtin.utility",1);
    check(prepared.ok && prepared.options.expectHead && !prepared.options.expectHead->has_value() &&
          db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==0 && db.execAndGet("SELECT count(*) FROM devices").getInt()==0,"browser preparation captures root/head/ref/chain/IDs without project writes");
    const auto result=commitBuiltinInsert(store,prepared);
    if(!result.ok)std::printf("insert: %s\n",result.error.c_str());
    check(result.ok && result.seqs.size()==3 && db.execAndGet("SELECT count(*) FROM devices").getInt()==1,"missing plug-in ref, chain and device are one native undo step");
    const auto markers = [&] {
        return db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.builtin.utility' "
                             "AND key='parameter_version' AND scope_kind='project' AND scope_id IS NULL "
                             "AND criticality='essential' AND min_reader=0 AND data IS NULL").getInt();
    };
    check(markers() == 1 && db.execAndGet("SELECT version FROM plugin_refs").getString() == "2",
          "first Utility registers v2 and its essential project marker");
    check(History(store).undo().ok && db.execAndGet("SELECT count(*) FROM devices").getInt()==0 &&
          db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==0 && db.execAndGet("SELECT count(*) FROM device_chains").getInt()==0,"undo removes exactly the rows the insertion created");
    check(markers() == 0, "Undo of registration removes the marker");
    check(History(store).redo().ok && db.execAndGet("SELECT plugin_ref_id FROM devices").getInt64()==prepared.referenceId,"redo restores captured identities and links");
    check(markers() == 1, "Redo restores the marker with the ref");
    OpRequest erase;
    erase.opType = "device.remove";
    erase.payload = {{"id", prepared.deviceId}};
    check(OpJournal(store).commit(erase).ok && db.execAndGet("SELECT count(*) FROM devices").getInt() == 0 &&
          markers() == 1 && db.execAndGet("SELECT count(*) FROM plugin_refs").getInt() == 1,
          "removing the last Utility retains both ref and marker");
    check(History(store).undo().ok, "restore Utility after removing it");
    const auto second=prepareBuiltinInsert(store,"org.adidaw.builtin.utility",1,prepared.deviceId);
    check(second.ok && second.referenceId==prepared.referenceId && second.chainId==prepared.chainId &&
          commitBuiltinInsert(store,second).ok,"reuse existing ref/chain and insert before selected device");
    check(db.execAndGet("SELECT id FROM devices ORDER BY ord,id LIMIT 1").getInt64()==second.deviceId &&
          db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==1,"browser ordering and reference deduplication are deterministic");
    check(markers() == 1, "reusing the ref keeps a single marker");
    db.exec("UPDATE devices SET ord=9223372036854775807");
    const auto tied=prepareBuiltinInsert(store,"org.adidaw.builtin.delay",1,prepared.deviceId);
    check(tied.ok && commitBuiltinInsert(store,tied).ok && History(store).undo().ok &&
        db.execAndGet("SELECT count(*) FROM devices WHERE ord=9223372036854775807").getInt()==2,
        "insertion normalizes tied maximum ordinals and undo restores exact original values");
    db.exec("ALTER TABLE plugin_refs ADD COLUMN future_data BLOB");
    db.exec("UPDATE plugin_refs SET future_data=x'00ff00'");
    OpRequest remove;remove.opType="pluginRef.unregister";remove.payload={{"id",prepared.referenceId}};
    check(!OpJournal(store).commit(remove).ok && db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==1,
        "used reference removal refuses atomically through foreign keys");
    const auto future=prepareBuiltinInsert(store,"org.adidaw.builtin.reverb",1);
    check(future.ok && future.requests.front().payload.at("row").at("future_data").is_null(),
        "new reference captures defaults of future typed columns");
    const auto stale=prepareBuiltinInsert(store,"org.adidaw.builtin.reverb",1);
    OpRequest rename;rename.opType="track.rename";rename.payload={{"id",1},{"name","Newer"}};
    check(OpJournal(store).commit(rename).ok,"intervening browser insertion fixture edit");
    const auto refused=commitBuiltinInsert(store,stale);
    check(!refused.ok && refused.stale && db.execAndGet("SELECT count(*) FROM devices").getInt()==2,"stale browser result refuses all new rows");
    check(!prepareBuiltinInsert(store,"unknown",1).ok && !prepareBuiltinInsert(store,"org.adidaw.builtin.utility",999).ok &&
          !prepareBuiltinInsert(store,"org.adidaw.builtin.utility",9,prepared.deviceId).ok,"unknown devices, a missing track and a selection on another track refuse (every catalogue entry is available with Pd; the PD-disabled build refuses them all)");
    db.exec("INSERT INTO tracks(id,kind,name) VALUES (8,'vca','VCA')");
    const auto vca = prepareBuiltinInsert(store, "org.adidaw.builtin.utility", 8);
    check(!vca.ok && vca.error.find("VCA") != std::string::npos && vca.requests.empty(),
          "built-in insertion refuses a VCA before preparing any edits");
#endif
}
void thirdPartyPlacement() {
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    const auto plugin = [](const char* uid, const char* name, const char* kind) {
        rows::PluginRef ref;
        ref.format = "clap";
        ref.uid = uid;
        ref.name = name;
        ref.subtype = kind;
        return ref;
    };
    const auto order = [&] {
        std::vector<std::int64_t> result;
        SQLite::Statement rows(db,"SELECT devices.id FROM devices JOIN device_chains ON device_chains.id=devices.chain_id "
                                 "WHERE device_chains.track_id=1 ORDER BY devices.ord,devices.id");
        while (rows.executeStep()) result.push_back(rows.getColumn(0).getInt64());
        return result;
    };
    const auto effect = plugin("test.audio","Audio effect","effect");
    const auto midi = plugin("test.midi","MIDI effect","midi_effect");
    const auto instrument = plugin("test.instrument","Existing synth","instrument");
    const auto replacement = plugin("test.replacement","Replacement synth","instrument");
    check(!preparePluginInsert(store, instrument, 1).ok && !preparePluginInsert(store, midi, 1).ok,
          "the insertion entry point refuses instruments and MIDI effects on audio tracks");
    db.exec("UPDATE tracks SET kind='midi' WHERE id=1");
    const auto add = [&](const rows::PluginRef& ref,std::optional<std::int64_t> before = {},
                         const PluginInsertOptions& options = {}) {
        const auto prepared = preparePluginInsert(store,ref,1,before,options);
        const auto committed = commitBuiltinInsert(store,prepared);
        if (!committed.ok) throw std::runtime_error(committed.error);
        return prepared.deviceId;
    };
    const auto e1 = add(effect);
    const auto m1 = add(midi);
    const auto i1 = add(instrument,{}, {false,RouteChoice::Plain});
    const auto i2 = add(instrument);
    const auto e2 = add(effect,m1);
    const auto m2 = add(midi,e1);
    const auto expected = std::vector<std::int64_t>{m1,m2,i1,i2,e2,e1};
    check(order() == expected, "third-party MIDI effects stay before the first instrument and audio effects after the last");
    const auto head = OpJournal(store).headSeq();
    const PluginInsertOptions replace{true,RouteChoice::MpeMidi};
    check(!preparePluginInsert(store,replacement,1,{},replace).ok &&
          !preparePluginInsert(store,effect,1,{},replace).ok && OpJournal(store).headSeq()==head,
          "replacement requires an instrument and an explicit target when several are present");
    db.exec("INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(" +
            std::to_string(i1) + ",'shape',0.375)");
    const auto prepared = preparePluginInsert(store,replacement,1,i1,replace);
    check(prepared.ok && order()==expected && OpJournal(store).headSeq()==head,
          "preparing an anchored replacement leaves the project and selection order intact");
    if (!prepared.ok) return;
    db.exec("CREATE TRIGGER reject_replacement BEFORE INSERT ON devices WHEN NEW.name='Replacement synth' "
            "BEGIN SELECT RAISE(ABORT,'injected insert failure'); END");
    check(!commitBuiltinInsert(store,prepared).ok && order()==expected &&
          db.execAndGet("SELECT normalized_value FROM plugin_params WHERE param_id='shape'").getDouble()==0.375 &&
          OpJournal(store).headSeq()==head, "a failed insert rolls back removal, reference and instance state");
    db.exec("DROP TRIGGER reject_replacement");
    check(commitBuiltinInsert(store,prepared).ok &&
          order()==std::vector<std::int64_t>{m1,m2,prepared.deviceId,i2,e2,e1} &&
          db.execAndGet("SELECT route FROM device_expression_routes WHERE device_id=" +
                       std::to_string(prepared.deviceId)).getString()=="mpe_midi",
          "anchored replacement preserves the slot and commits the chosen expression route");
    History history(store);
    const auto step = history.nextUndo();
    check(step && step->label=="Insert Replacement synth" && history.undo().ok && order()==expected &&
          db.execAndGet("SELECT normalized_value FROM plugin_params WHERE param_id='shape'").getDouble()==0.375 &&
          db.execAndGet("SELECT route FROM device_expression_routes WHERE device_id="+std::to_string(i1)).getString()=="plain" &&
          db.execAndGet("SELECT COUNT(*) FROM plugin_refs WHERE uid='test.replacement'").getInt()==0,
          "one Undo restores the previous instrument, its parameter and route, and removes the new reference");
    check(history.redo().ok && order()==std::vector<std::int64_t>{m1,m2,prepared.deviceId,i2,e2,e1},
          "Redo restores the replacement with the same identity and placement");
    const auto rack = i2 + 100;
    db.exec("INSERT INTO devices(id,chain_id,ord,is_rack,rack_kind) VALUES(" + std::to_string(rack) +
            "," + std::to_string(prepared.chainId) + ",8,1,'instrument')");
    const auto afterRack = add(effect,rack);
    const auto withRack = order();
    check(withRack.size()==8 && withRack[6]==rack && withRack[7]==afterRack &&
          !preparePluginInsert(store,replacement,1,rack,replace).ok,
          "instrument racks bound audio placement while a replacement protects their nested devices");
}
void hotSwapPlacement() {
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(20,'group','Group');"
            "UPDATE tracks SET parent_id=20 WHERE id=1;"
            "INSERT INTO device_chains(id,track_id,ord) VALUES(10,1,0),(11,1,1);"
            "INSERT INTO plugin_refs(id,format,uid,name,subtype,is_shell,shell_id) VALUES"
            "(1,'clap','test.effect','Existing effect','effect',0,NULL),"
            "(2,'vst3','test.replacement','Replacement effect','effect',1,71),"
            "(3,'internal','org.adidaw.mix.eq','EQ','effect',0,NULL);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name,enabled) VALUES"
            "(30,11,-6,1,'First',1),(40,11,11,1,'Target',0),(50,11,25,1,'Last',1),(70,10,1,3,'Mix EQ',1);"
            "INSERT INTO devices(id,chain_id,ord,is_rack,rack_kind) VALUES(60,10,0,1,'effect');"
            "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(40,'shape',0.375);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(7,'device',40,'shape');");

    using DeviceOrder = std::vector<std::pair<std::int64_t, std::int64_t>>;
    const auto order = [&] {
        DeviceOrder result;
        SQLite::Statement rows(db, "SELECT id,ord FROM devices WHERE chain_id=11 ORDER BY ord,id");
        while (rows.executeStep()) result.emplace_back(rows.getColumn(0).getInt64(), rows.getColumn(1).getInt64());
        return result;
    };
    const DeviceOrder original{{30, -6}, {40, 11}, {50, 25}};
    rows::PluginRef candidate;
    candidate.format = "vst3";
    candidate.uid = "test.replacement";
    candidate.name = "Replacement effect";
    // Existing references carry the stored role regardless of scan guesses.
    candidate.subtype = "instrument";
    candidate.isShell = true;
    candidate.shellId = 71;
    const auto replacement = preparePluginReplacement(store, candidate, 40, 1000);
    check(replacement.ok && replacement.referenceId == 2 && replacement.chainId == 11 && replacement.deviceId > 1000 &&
              order() == original,
          "SC-285 preparation anchors to the exact chain, installed shell reference, and a fresh runtime ID");
    if (!replacement.ok) return;
    auto otherShell = candidate;
    otherShell.shellId = 72;
    check(!preparePluginReplacement(store, otherShell, 40).ok && !preparePluginReplacement(store, candidate, 60).ok &&
              !preparePluginReplacement(store, candidate, 70).ok && !preparePluginReplacement(store, candidate, 400).ok,
          "SC-285 a different device role, a rack, a native Mix function, and a missing target refuse");
    db.exec("CREATE TRIGGER reject_hot_swap BEFORE INSERT ON devices WHEN NEW.name='Replacement effect' "
            "BEGIN SELECT RAISE(ABORT,'injected insert failure'); END");
    check(!commitBuiltinInsert(store, replacement).ok && order() == original &&
              db.execAndGet("SELECT COUNT(*) FROM automation_lanes WHERE owner_id=40").getInt() == 1,
          "SC-285 a failed candidate insert rolls the removed device and its automation back");
    db.exec("DROP TRIGGER reject_hot_swap");
    History history(store);
    const DeviceOrder swapped{{30, -6}, {replacement.deviceId, 11}, {50, 25}};
    check(commitBuiltinInsert(store, replacement).ok && order() == swapped &&
              db.execAndGet("SELECT enabled FROM devices WHERE ord=11").getInt() == 0 &&
              db.execAndGet("SELECT COUNT(*) FROM automation_lanes WHERE owner_id=40").getInt() == 0,
          "SC-285 a single replacement preserves exact order and bypass with no extra instance");
    const auto undo = history.nextUndo();
    check(undo && undo->label == "Hot-Swap Device" && history.undo().ok && order() == original &&
              db.execAndGet("SELECT normalized_value FROM plugin_params WHERE device_id=40").getDouble() == 0.375 &&
              db.execAndGet("SELECT owner_id FROM automation_lanes WHERE id=7").getInt64() == 40,
          "SC-285 one Undo restores the original device, parameter, and automation");
    check(history.redo().ok && order() == swapped && history.undo().ok, "SC-285 Redo reuses the same replacement slot");

    db.exec("UPDATE devices SET ord=11 WHERE id=50");
    const DeviceOrder tied{{30, -6}, {40, 11}, {50, 11}};
    const auto tiedReplacement = preparePluginReplacement(store, candidate, 40);
    check(tiedReplacement.ok && commitBuiltinInsert(store, tiedReplacement).ok &&
              order() == DeviceOrder{{30, 0}, {tiedReplacement.deviceId, 1}, {50, 2}} &&
              history.undo().ok && order() == tied,
          "SC-285 a tied order retains its audible order through the replacement and Undo");

    const auto stale = preparePluginReplacement(store, candidate, 40);
    OpRequest lock;
    lock.opType = "track.setLocked";
    lock.payload = {{"id", 20}, {"locked", true}};
    const auto locked = OpJournal(store).commit(std::span(&lock, 1));
    check(stale.ok && locked.ok && commitBuiltinInsert(store, stale).stale &&
              !preparePluginReplacement(store, candidate, 40).ok && order() == tied,
          "SC-285 a locked ancestor refuses the swap and a moved head invalidates a prepared swap");
    check(history.undo().ok, "SC-285 test unlocks the group");
    db.exec("UPDATE tracks SET frozen=1 WHERE id=1");
    check(!preparePluginReplacement(store, candidate, 40).ok && order() == tied,
          "SC-285 a frozen track refuses device replacement before mutation");
    db.exec("UPDATE tracks SET frozen=0 WHERE id=1");
#if ADI_WITH_PD
    const auto builtin = prepareBuiltinReplacement(store, "org.adidaw.builtin.utility", 40);
    check(builtin.ok && commitBuiltinInsert(store, builtin).ok &&
              order() == DeviceOrder{{30, 0}, {builtin.deviceId, 1}, {50, 2}} && history.undo().ok && order() == tied,
          "SC-285 the built-in wrapper replaces an effect at the same position");
#endif
}
void moveDeviceRange() {
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    db.exec("UPDATE tracks SET kind='midi' WHERE id=1;"
            "INSERT INTO tracks(id,kind,name) VALUES(2,'midi','Keys'),(3,'audio','Audio 2'),(4,'midi','Synth');"
            "INSERT INTO device_chains(id,track_id) VALUES(10,1),(20,2),(40,4);"
            "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
            "(1,'clap','test.midi','MIDI effect','midi_effect'),(2,'clap','test.synth','Synth','instrument'),"
            "(3,'clap','test.effect','Audio effect','effect');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id) VALUES"
            "(10,10,0,1),(11,10,1,2),(12,10,2,3),(13,10,3,3),(14,10,4,3),"
            "(20,20,0,1),(21,20,1,3),(40,40,0,2);"
            "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(12,'shape',0.375);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(7,'device',11,'level');");
    const auto order = [&](std::int64_t track) {
        std::vector<std::int64_t> result;
        SQLite::Statement rows(db, "SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                                   "WHERE c.track_id=? ORDER BY c.ord,c.id,d.ord,d.id");
        rows.bind(1, track);
        while (rows.executeStep()) result.push_back(rows.getColumn(0).getInt64());
        return result;
    };
    const std::vector<std::int64_t> original{10, 11, 12, 13, 14};
    const std::array effects{DeviceMoveSource{13, 1, 10}, DeviceMoveSource{12, 1, 10}};
    const auto self = prepareDeviceMove(store, effects, 1, 13);
    const auto adjacent = prepareDeviceMove(store, effects, 1, 14);
    check(self.ok && self.requests.empty() && adjacent.ok && adjacent.requests.empty() &&
              commitDeviceMove(store, self).ok && !OpJournal(store).headSeq(),
          "SC-288 dropping a range on itself or in its existing position leaves history alone");
    const std::array separated{DeviceMoveSource{12, 1, 10}, DeviceMoveSource{14, 1, 10}};
    const std::array wrongOwner{DeviceMoveSource{12, 1, 10}, DeviceMoveSource{13, 2, 10}};
    check(!prepareDeviceMove(store, separated, 1, {}).ok && !prepareDeviceMove(store, wrongOwner, 1, {}).ok &&
              !prepareDeviceMove(store, effects, 1, 21).ok && order(1) == original,
          "SC-288 separated or stale source devices and a destination anchor on the wrong track refuse");

    History history(store);
    const auto tail = prepareDeviceMove(store, effects, 1, {});
    check(tail.ok && commitDeviceMove(store, tail).ok && order(1) == std::vector<std::int64_t>{10, 11, 14, 12, 13} &&
              history.nextUndo() && history.nextUndo()->label == "Move Devices" && history.undo().ok && order(1) == original,
          "SC-288 a same-chain range drag keeps visual order and is one Undo step");
    const std::array mixed{DeviceMoveSource{12, 1, 10}, DeviceMoveSource{10, 1, 10}, DeviceMoveSource{11, 1, 10}};
    check(!prepareDeviceMove(store, mixed, 3, {}).ok && !prepareDeviceMove(store, mixed, 4, {}).ok,
          "SC-288 a range with an instrument cannot move to audio or into a second instrument");
    const auto cross = prepareDeviceMove(store, mixed, 2, 20);
    StoreError error{};
    const auto otherConnection = Store::open(store.path(), error, true);
    check(otherConnection && commitDeviceMove(*otherConnection, cross).stale && order(1) == original,
          "SC-288 a prepared move belongs to the exact connection, even for the same file");
    check(cross.ok && commitDeviceMove(store, cross).ok && order(1) == std::vector<std::int64_t>{13, 14} &&
              order(2) == std::vector<std::int64_t>{20, 10, 11, 12, 21} &&
              db.execAndGet("SELECT normalized_value FROM plugin_params WHERE device_id=12").getDouble() == 0.375 &&
              db.execAndGet("SELECT owner_id FROM automation_lanes WHERE id=7").getInt64() == 11 &&
              history.undo().ok && order(1) == original && order(2) == std::vector<std::int64_t>{20, 21},
          "SC-288 a mixed-role range moves to its one legal slot with the same state and returns in one Undo");

    const auto emptyTrack = prepareDeviceMove(store, effects, 3, {});
    check(emptyTrack.ok && commitDeviceMove(store, emptyTrack).ok && order(3) == std::vector<std::int64_t>{12, 13} &&
              history.undo().ok && order(1) == original &&
              db.execAndGet("SELECT COUNT(*) FROM device_chains WHERE track_id=3").getInt() == 0,
          "SC-288 moving a range to an empty track makes the chain in the same Undo step");
    OpRequest lock;
    lock.opType = "track.setLocked";
    lock.payload = {{"id", 3}, {"locked", true}};
    check(OpJournal(store).commit(lock).ok && commitDeviceMove(store, emptyTrack).stale &&
              !prepareDeviceMove(store, effects, 3, {}).ok && order(1) == original && order(3).empty(),
          "SC-288 a changed head or a locked destination refuses the entire move");

    // Moving a Rack that holds a native Mix View function to another track must enforce
    // the one-function-per-channel invariant recursively.
    db.exec("UPDATE tracks SET locked=0 WHERE id=3;"
            "INSERT INTO tracks(id,kind,name) VALUES(5,'audio','Clean');"
            "INSERT INTO plugin_refs(id,format,uid,vendor,name,version,subtype) VALUES"
            "(9,'internal','org.adidaw.mix.eq','ADI','EQ','1','effect');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(50,10,5,'FX Rack',1,'audio_effect');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(51,50,0,'Chain 1');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(53,51,0,'Nested Rack',1,'audio_effect');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(54,53,0,'Nested Chain');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(52,54,0,9,'EQ');"
            "INSERT INTO device_chains(id,track_id,ord,name) VALUES(30,3,0,'Devices');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(60,30,0,9,'EQ');");
    const auto duplicate = prepareDeviceMove(store, DeviceMoveSource{50, 1, 10}, 3, {});
    check(!duplicate.ok && order(3) == std::vector<std::int64_t>{60} &&
              db.execAndGet("SELECT chain_id FROM devices WHERE id=50").getInt64() == 10,
          "moving a Rack containing a native Mix View function onto a track that already has that function is refused");
    const auto cleanMove = prepareDeviceMove(store, DeviceMoveSource{50, 1, 10}, 5, {});
    check(cleanMove.ok && commitDeviceMove(store, cleanMove).ok && order(5) == std::vector<std::int64_t>{50} &&
              history.undo().ok && order(5).empty() &&
              db.execAndGet("SELECT chain_id FROM devices WHERE id=50").getInt64() == 10,
          "moving a Rack containing a native Mix View function onto a channel without it succeeds and undoes cleanly");
    db.exec("INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(70,10,6,9,'Second EQ')");
    const std::array pair{DeviceMoveSource{50, 1, 10}, DeviceMoveSource{70, 1, 10}};
    const auto head = OpJournal(store).headSeq();
    check(!prepareDeviceMove(store, pair, 5, {}).ok && order(5).empty() && OpJournal(store).headSeq() == head,
          "SC-1325: a range containing two copies of the same function cannot move onto a clean channel");

    // Enclosing rack kinds and drum return chains must restrict moves and insertions at any nesting depth.
    db.exec("CREATE TABLE IF NOT EXISTS rack_drum_chains ("
            "chain_id INTEGER PRIMARY KEY REFERENCES device_chains(id) ON DELETE CASCADE,"
            "receive_note INTEGER CHECK (receive_note BETWEEN 0 AND 127),"
            "play_note INTEGER CHECK (play_note BETWEEN 0 AND 127),"
            "choke_group INTEGER CHECK (choke_group BETWEEN 1 AND 16),"
            "is_return INTEGER NOT NULL DEFAULT 0 CHECK (is_return IN (0,1))) STRICT;"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(80,10,-1,'MIDI Rack',1,'midi_effect');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(81,80,0,'Midi 1');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(82,81,0,1,'Pitch');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(83,81,1,'Nested MIDI Rack',1,'midi_effect');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(84,83,0,'Inner Midi');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(85,84,0,1,'Inner Pitch');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(86,10,7,'Drum Rack',1,'drum');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(87,86,0,'Return A');"
            "INSERT INTO rack_drum_chains(chain_id,is_return) VALUES(87,1);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(88,87,0,3,'Return FX');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(89,87,1,'Nested Return Rack',1,NULL);"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(90,89,0,'Inner Return');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(91,90,0,3,'Inner Return FX');");
    check(!prepareDeviceMove(store, DeviceMoveSource{70, 1, 10}, 1, 82).ok &&
              !prepareDeviceMove(store, DeviceMoveSource{50, 1, 10}, 1, 82).ok &&
              !prepareDeviceMove(store, DeviceMoveSource{50, 1, 10}, 1, 85).ok &&
              !prepareDeviceMove(store, DeviceMoveSource{12, 1, 10}, 1, 82).ok &&
              !prepareBuiltinInsert(store, "org.adidaw.rack.audio-effect", 1, 82).ok,
          "audio effects, Audio Effect Racks and native Mix View functions cannot move or insert into a MIDI Effect Rack");
    check(!prepareDeviceMove(store, DeviceMoveSource{10, 1, 10}, 1, 53).ok &&
              !prepareDeviceMove(store, DeviceMoveSource{11, 1, 10}, 1, 53).ok &&
              !prepareDeviceMove(store, DeviceMoveSource{11, 1, 10}, 1, 52).ok &&
              !prepareBuiltinInsert(store, "org.adidaw.rack.midi-effect", 1, 53).ok,
          "MIDI effects and instruments cannot move or insert into an Audio Effect Rack");
    check(!prepareDeviceMove(store, DeviceMoveSource{10, 1, 10}, 1, 88).ok &&
              !prepareDeviceMove(store, DeviceMoveSource{11, 1, 10}, 1, 88).ok &&
              !prepareDeviceMove(store, DeviceMoveSource{10, 1, 10}, 1, 91).ok &&
              !prepareBuiltinInsert(store, "org.adidaw.rack.midi-effect", 1, 88).ok,
          "MIDI effects and instruments cannot move or insert into a Drum Rack return chain or a rack nested inside it");
    check(prepareDeviceMove(store, DeviceMoveSource{10, 1, 10}, 1, 82).ok &&
              prepareDeviceMove(store, DeviceMoveSource{12, 1, 10}, 1, 53).ok &&
              prepareDeviceMove(store, DeviceMoveSource{12, 1, 10}, 1, 88).ok,
          "matching device roles still move into MIDI Effect, Audio Effect and Drum Rack return chains");
}
// DF-E50: automation on a built-in device is applied, at its frame. Utility's
// Gain is "11", -120..35 dB on a linear curve, so 0 dB is 120/155 and +6 dB
// 126/155; its core ramps a gain change over 5 ms.
void automationEvents() {
#if ADI_WITH_PD
    auto instance=load("org.adidaw.builtin.utility");
    check(instance->setParam("11",ParamValue::fromNormalized(120.0/155)),"stored gain 0 dB");
    instance->prepare(48000,64);
    std::array<std::array<float,64>,2> input{},output{};
    for(auto& channel:input)channel.fill(0.25f);
    float* in[]={input[0].data(),input[1].data()};float* out[]={output[0].data(),output[1].data()};
    NodeIo io;io.in=in;io.out=out;io.channels=2;io.frames=64;
    const auto run=[&](int blocks){for(int block=0;block<blocks;++block)instance->process(io);};
    run(1);
    const float before=output[0][63];
    check(std::abs(before-0.25f)<1e-6f,"the stored 0 dB plays");
    Event events[2]{};
    events[0].frame=32;events[0].type=EventType::ParamValue;events[0].paramId=11;events[0].value=126.0/155;
    events[1].frame=40;events[1].type=EventType::ParamValue;events[1].paramId=999;events[1].value=0;
    io.events=EventSpan{events,2};
    allocations.store(0,std::memory_order_relaxed);counting=true;
    {audio::CallbackScope callback;instance->process(io);}
    counting=false;
    check(output[0][31]==before && output[0][32]>before+1e-6f,"a ParamValue applies at its frame: untouched before 32, rising from 32");
    check(allocations.load(std::memory_order_relaxed)==0,"applying automation allocates nothing");
    check(std::abs(instance->getParam("11").real)<1e-4,"automation leaves the stored value as it was");
    io.events={};run(60);
    const float up=0.25f*std::pow(10.0f,6.0f/20);
    check(std::abs(output[0][63]-up)<2e-5f,"the automated +6 dB holds into later blocks (an unknown id did nothing)");
    // ParamMod: an offset on the value in force, held until the next one.
    events[0].frame=0;events[0].type=EventType::ParamMod;events[0].value=-6.0/155;
    io.events=EventSpan{events,1};run(1);io.events={};run(60);
    check(std::abs(output[0][63]-0.25f)<2e-5f,"a ParamMod of -6 dB on the automated +6 dB plays 0 dB, and holds");
    events[0].value=0;io.events=EventSpan{events,1};run(1);io.events={};run(60);
    check(std::abs(output[0][63]-up)<2e-5f,"a ParamMod of 0 takes the offset away");
    // A setParam (the user's knob) is heard again: it overrides the lane until its next value.
    check(instance->setParam("11",ParamValue::fromNormalized(123.0/155)),"the knob moves to +3 dB");
    run(60);
    check(std::abs(output[0][63]-0.25f*std::pow(10.0f,3.0f/20))<2e-5f,"a knob change after automation is heard");
    // DF-E61: the stored value goes A to B and back to A with no audio
    // between (two edits in one period: two clicks, an Undo and a Redo). The
    // value in force is the lane's +6 dB; the knob's A must be heard again.
    const float knob=0.25f*std::pow(10.0f,3.0f/20);
    const auto stateAtKnob=instance->saveState("state");
    const auto automateUp=[&] {
        events[0].frame=0;events[0].type=EventType::ParamValue;events[0].value=126.0/155;
        io.events=EventSpan{events,1};run(1);io.events={};run(60);
        return std::abs(output[0][63]-up)<2e-5f;
    };
    check(automateUp(),"the lane moves the gain to +6 dB again");
    check(instance->setParam("11",ParamValue::fromNormalized(120.0/155)) &&
              instance->setParam("11",ParamValue::fromNormalized(123.0/155)),"the knob goes to 0 dB and back to +3 dB in one period");
    run(60);
    check(std::abs(output[0][63]-knob)<2e-5f,"the knob's +3 dB is heard, not the lane's +6 dB (DF-E61)");
    check(automateUp(),"the lane moves the gain to +6 dB once more");
    check(instance->setParam("11",ParamValue::fromNormalized(120.0/155)) && instance->loadState("state",stateAtKnob),
          "the knob goes to 0 dB, then a state holding +3 dB loads, in one period");
    run(60);
    check(std::abs(output[0][63]-knob)<2e-5f,"the state's +3 dB is heard (DF-E61, through loadState)");
    // Both edits by states alone: 0 dB, then +3 dB, in one period.
    check(instance->setParam("11",ParamValue::fromNormalized(120.0/155)),"the knob goes to 0 dB, to save a state there");
    const auto stateAtZero=instance->saveState("state");
    check(instance->setParam("11",ParamValue::fromNormalized(123.0/155)),"and back to +3 dB");
    check(automateUp(),"the lane moves the gain to +6 dB again, over the stored +3 dB");
    check(instance->loadState("state",stateAtZero) && instance->loadState("state",stateAtKnob),
          "a state at 0 dB, then one at +3 dB, load in one period");
    run(60);
    check(std::abs(output[0][63]-knob)<2e-5f,"the second state's +3 dB is heard (DF-E61, states alone)");
    // A write that leaves the stored value as it was is no edit: the lane's
    // value stays in force (a preset reload, a drag that ends where it began).
    check(automateUp(),"the lane moves the gain to +6 dB a third time");
    check(instance->setParam("11",ParamValue::fromNormalized(123.0/155)),"the knob is set to the +3 dB it already holds");
    run(60);
    check(std::abs(output[0][63]-up)<2e-5f,"an unchanged stored value leaves the lane's +6 dB in force");
    // A new format restarts the core from the stored values: the knob's +3 dB
    // is in force again until the lane's next value, as before DF-E61.
    instance->prepare(44100,64);run(60);
    check(std::abs(output[0][63]-knob)<2e-5f,"after a new sample rate the stored +3 dB is in force again");
#endif
}
#if ADI_WITH_PD
std::vector<std::byte> constantLane(double normalized) {
    AutomationPoint point{};point.time=0;point.value=normalized;point.curve=1;point.point_id=1;
    return writeStream<AutomationPoint>(FourCC::Automation,std::vector<AutomationPoint>{point},1,
                                        StreamFlags::SortedByTime|StreamFlags::TimeIsNanos);
}
#endif
#if ADI_WITH_PD
void filterClipCopy() {
    for (bool forward : {false,true}) {
        Project source, target;
        for (auto* project : {&source,&target}) {
            auto& store = *project->store;
            const auto filter = prepareBuiltinInsert(store, "org.adidaw.builtin.auto-filter", 1);
            check(commitBuiltinInsert(store,filter).ok, "SC-480: filter for clip paste");
            store.db().exec("UPDATE tracks SET kind='midi' WHERE id=1");
            automation::LaneSpec spec;
            spec.id=33; spec.timeBase=1; spec.ownerKind="device"; spec.ownerId=filter.deviceId; spec.paramRef="1";
            check(OpJournal(store).commit(automation::createLane(spec)).ok, "SC-480: Type for clip paste");
            if ((project == &source) == forward)
                store.db().exec("INSERT INTO extensions(ns,key,scope_kind,scope_id,criticality) VALUES"
                                "('org.adidaw.builtin.auto-filter','type_11','automation_lane',33,'essential')");
        }
        source.store->db().exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'midi',0,5765760)");
        check(source.store->putAutomationData(33,7,constantLane(1.)) &&
              target.store->putAutomationData(33,{},constantLane(forward ? 1. : .9)),
              "SC-480: source clip and target Vowel");
        const auto original = target.store->getAutomationData(33,{});
        edit_plan::Options options;
        options.policy.automationFollowsClips = false;
        const auto copy = clip_edit::copyClip(*source.store,7,options);
        const auto paste = clip_edit::preparePaste(*target.store,copy,8,1,{0,0},options);
        const auto result = clip_edit::commitPrepared(*target.store,paste);
        const auto read = [&](std::optional<std::int64_t> clipId, double value) {
            const auto data = target.store->getAutomationData(33,clipId);
            if (!data) return false;
            const StreamReader<AutomationPoint> points(*data,FourCC::Automation);
            return points.count() && points.at(0) && points.at(0)->value==value;
        };
        check(result.ok && filter_scale::expanded(target.store->db(),33) &&
              read(8,forward ? 1. : .9) && read({},.9),
              ("SC-480: paste a Type clip across songs and preserve Vowel and Low + High. " + paste.error).c_str());
        if (result.ok) check(History(*target.store).undo().ok && original == target.store->getAutomationData(33,{}) &&
            filter_scale::expanded(target.store->db(),33) != forward, "SC-480: undo a cross-song Type clip paste");
    }
}
void filterTypeLane() {
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    const auto device = prepareBuiltinInsert(store, "org.adidaw.builtin.auto-filter", 1);
    check(commitBuiltinInsert(store, device).ok, "SC-480: insert a filter for Type edits");
    db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(17,1,'audio',1,0,1000000000)");
    automation::LaneSpec spec;
    spec.id = 33;
    spec.ownerKind = "device";
    spec.ownerId = device.deviceId;
    spec.paramRef = "1";
    spec.paramName = "Type";
    spec.timeBase = 1;
    spec.defaultValue = 5./9;
    check(OpJournal(store).commit(automation::createLane(spec)).ok &&
              store.putAutomationData(33, {}, constantLane(1.)) &&
              store.putAutomationData(33, 17, constantLane(8./9)), "SC-480: old Type lane and clip envelope");
    const auto before = store.getAutomationData(33, {});
    const auto clip = store.getAutomationData(33, 17);
    const auto id = db.execAndGet("SELECT id FROM automation_data WHERE lane_id=33 AND clip_id IS NULL").getInt64();
    const auto marked = [&] {
        return db.execAndGet("SELECT count(*) FROM extensions WHERE scope_kind='automation_lane' AND scope_id=33 "
            "AND ns='org.adidaw.builtin.auto-filter' AND key='type_11' AND criticality='essential'").getInt() == 1;
    };
    const auto author = [&](double position) {
        std::vector<OpRequest> edits{automation::writePoints(id, 33, nullptr,
            Payload::array({Payload{{"id",91},{"time",500},{"value",position},{"curve",0},{"tension",0.}}}))};
        filter_scale::prepare(store, edits);
        return OpJournal(store).commit(edits).ok;
    };
    const auto reads = [&](std::optional<std::int64_t> clipId, std::uint32_t index, double expected) {
        const auto bytes = store.getAutomationData(33, clipId);
        if (!bytes) return false;
        StreamReader<AutomationPoint> points(*bytes, FourCC::Automation);
        const auto point = points.at(index);
        return point && std::abs(point->value - expected) < 1.e-9;
    };
    const edit::TimeMap timeline(db);
    const auto copiedTime = edit::copyAutomationTime(store,timeline,0,960,0,500000000,48000);
    check(author(.6) && !marked() && reads({},1,6./9), "SC-480: Comb stays on the ten-step wire");
    std::vector<OpRequest> drag{
        automation::deletePoints(id,33,nullptr,Payload::array({1})),
        automation::movePoints(id,33,nullptr,Payload::array({Payload{{"id",91},{"time",0},{"value",1.}}}))};
    filter_scale::prepare(store,drag);
    const auto moved = OpJournal(store).commit(drag);
    check(moved.ok && marked() && reads({},0,1.) && reads(17,0,.8),
          ("SC-480: promote before a drag overwrites another Type point. " + moved.error).c_str());
    if (moved.ok) check(History(store).undo().ok && !marked() && reads({},1,6./9) &&
                         clip == store.getAutomationData(33,17), "SC-480: undo a promoting drag");
    check(History(store).undo().ok && before == store.getAutomationData(33, {}), "SC-480: undo ordinary point");
    check(author(1.) && marked() && store.essentialExtensionProblem().empty() && reads({},0,.9) &&
              reads({},1,1.) && reads(17,0,.8) && db.execAndGet("SELECT default_value FROM automation_lanes WHERE id=33").getDouble() == .5,
          "SC-480: first Low + High point rescales existing points, default and clip envelope together");
    try {
        edit::RowEdits rows(db);
        clip_edit::CopyIds ids(db);
        edit::pasteAutomationTime(store,rows,ids,copiedTime,1920,960,1000000000,500000000,48000);
        OpRequest timePaste;
        timePaste.opType="arranger.splice";
        timePaste.payload={{"id",0},{"changes",rows.changes()}};
        const auto result = OpJournal(store).commit(timePaste);
        check(result.ok && reads({},2,.9), "SC-480: Paste Time converts an old Vowel copied before promotion");
        if (result.ok) check(History(store).undo().ok && marked(), "SC-480: Undo Paste Time keeps the new scale");
    } catch (const std::exception& exception) {
        check(false, (std::string("SC-480: Paste Time after promotion. ") + exception.what()).c_str());
    }
    check(History(store).undo().ok && !marked() && before == store.getAutomationData(33, {}) &&
              clip == store.getAutomationData(33, 17) &&
              db.execAndGet("SELECT default_value FROM automation_lanes WHERE id=33").getDouble() == 5./9,
          "SC-480: Undo of first Low + High point restores the original bytes");
    check(History(store).redo().ok && marked() && author(.9) && reads({},1,.9) && marked(),
          "SC-480: replacing the final Low + High point keeps the eleven-step scale");
    check(OpJournal(store).commit(automation::deleteLane(33)).ok && !marked() &&
              History(store).undo().ok && marked() && reads(17,0,.8),
          "SC-480: Type scale goes away with a deleted lane and returns on Undo");
    const auto source = adi::detail::captureTrackForCopy(db, 1);
    const auto copied = adi::detail::copyTrackContents(db, source, 0, 2);
    OpRequest duplicate;
    duplicate.opType = "track.create";
    duplicate.payload = {{"id",copied.at("root")},{"kind","audio"},{"contents",copied}};
    const auto doubled = OpJournal(store).commit(duplicate);
    check(doubled.ok && db.execAndGet("SELECT count(*) FROM extensions e JOIN automation_lanes l "
          "ON l.id=e.scope_id WHERE e.key='type_11' AND e.scope_kind='automation_lane'").getInt() == 2,
          "SC-480: a track duplicate carries the scale to its own Type lane");
    if (doubled.ok) check(History(store).undo().ok && marked(), "SC-480: undo duplicate leaves source scale");
    const auto second = prepareBuiltinInsert(store, "org.adidaw.builtin.auto-filter", 1);
    check(commitBuiltinInsert(store, second).ok && author(1.), "SC-480: a second Auto Filter for range paste");
    const std::array from{spec};
    auto destination = spec;
    destination.id = 0;
    destination.ownerId = second.deviceId;
    destination.defaultValue = 0;
    const std::array to{destination};
    auto fresh = destination;
    fresh.id = 91;
    std::vector<OpRequest> initial{automation::createLane(fresh),
        automation::writePoints(94,91,nullptr,Payload::array({Payload{{"id",1},{"time",0},{"value",1.},
                                                                      {"curve",0},{"tension",0.}}}))};
    filter_scale::prepare(store,initial);
    const auto created = OpJournal(store).commit(initial);
    check(created.ok && filter_scale::expanded(db,91) && History(store).undo().ok &&
              !filter_scale::expanded(db,91), "SC-480: create and undo a lane starting with Low + High");
    const auto range = edit::copyAutomationRange(store, from, 0, 960, 48000);
    const auto paste = edit::preparePasteAutomationRange(store, range, to, 1920, 48000);
    const bool pasted = range.ok && paste.ok && !paste.requests.empty() && OpJournal(store).commit(paste.requests).ok;
    check(pasted && db.execAndGet("SELECT count(*) FROM extensions WHERE key='type_11'").getInt() == 2,
          "SC-480: pasting the Low + High part into a new Type lane marks its scale");
    if (pasted) check(History(store).undo().ok && marked() &&
              db.execAndGet("SELECT count(*) FROM extensions WHERE key='type_11'").getInt() == 1,
          "SC-480: undo a range paste leaves just the source marker");
    for (bool staged : {false,true}) {
        Project target;
        auto& into = *target.store;
        auto& dest = into.db();
        if (staged) {
            const auto folder = std::filesystem::path(__FILE__).parent_path().parent_path() / "docs/format/pending";
            std::ifstream schema(folder / "device-chain-color-1.42.sql");
            if (!schema) throw std::runtime_error("missing staged chain schema");
            dest.exec(std::string(std::istreambuf_iterator<char>(schema), {}));
        }
        const auto transfer = library::prepare(into, library::capture(store, 1, std::nullopt));
        const auto imported = library::commit(into, transfer, Actor::User);
        SQLite::Statement data(dest, "SELECT l.id,d.clip_id FROM automation_lanes l JOIN extensions e ON e.scope_id=l.id "
                                     "JOIN automation_data d ON d.lane_id=l.id WHERE e.key='type_11' "
                                     "AND e.scope_kind='automation_lane' AND d.clip_id IS NOT NULL");
        bool exact = false;
        if (imported.ok && data.executeStep()) {
            const auto laneId = data.getColumn(0).getInt64();
            exact = into.getAutomationData(laneId,{}) == store.getAutomationData(33,{}) &&
                    into.getAutomationData(laneId,data.getColumn(1).getInt64()) == store.getAutomationData(33,17);
        }
        check(exact, ("SC-480: import both Type streams and scale into a " +
              std::string(staged ? "staged" : "plain") + " song. " + imported.error).c_str());
    }
}
// Reopen a pre-change session with its original normalized lanes still on disk.
std::vector<float> reopenLanes(const char *uid, const std::map<int,double>& lanes, const std::vector<float>& mono,
                               bool legacy = true, std::vector<float>* rightChannel = nullptr, bool preMarker = false,
                               bool extended = false) {
    Project project;
    {
        auto& store = *project.store;
        auto& db = store.db();
        auto prepared = prepareBuiltinInsert(store,uid,1);
        auto &version = prepared.requests.at(0).payload.at("row").at("version");
        check(version.get<std::string>() == "2", "new insert records the new declaration version");
        if (legacy) version = "1";
        check(commitBuiltinInsert(store,prepared).ok, "insert the requested version for the lane test");
        if (legacy)
            check(db.execAndGet("SELECT count(*) FROM extensions WHERE key='parameter_version'").getInt() == 0,
                  "DF-E130: no marker for a v1 ref");
        if (preMarker) // Auto Filter and Reverb v2 shipped before their essential markers.
            db.exec("DELETE FROM extensions WHERE key='parameter_version'");
        std::vector<float> samples;
        for (const auto x : mono) { samples.push_back(x); samples.push_back(rightChannel ? x * .5f : x); }
        audio::WavWriter writer(project.temporary.path()/"audio.wav",48000,2,audio::WavFormat::Float32);
        writer.write(samples.data(),4096);
        writer.close();
        db.exec("INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'test','audio.wav','wav')");
        db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,1000000000)");
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,4096)");
        for (const auto& [id,position] : lanes) {
            SQLite::Statement lane(db,"INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain)"
                                      " VALUES(?,'device',?,?,1,'normalized')");
            lane.bind(1,id); lane.bind(2,prepared.deviceId); lane.bind(3,std::to_string(id)); lane.exec();
            check(store.putAutomationData(id,std::nullopt,constantLane(position)),"write old normalized lane");
        }
        if (extended) {
            db.exec("INSERT INTO extensions(ns,key,criticality,scope_kind,scope_id) VALUES"
                    "('org.adidaw.builtin.auto-filter','type_11','essential','automation_lane',1)");
            // Exercise the same refusal path as a reader without this key.
            if (legacy) {
                db.exec("UPDATE extensions SET min_reader=99999 WHERE key='type_11'");
                Session older;
                check(!older.load(store,withBuiltinDevices(),SessionSpec{2,48000,512}) &&
                          older.error().find("org.adidaw.builtin.auto-filter/type_11") != std::string::npos,
                      "SC-480: an unsupported Type scale refuses playback by name");
                db.exec("UPDATE extensions SET min_reader=0 WHERE key='type_11'");
            }
        }
    }
    project.store.reset();
    StoreError error{};
    project.store = Store::open(project.temporary.path()/"song.adi",error);
    SessionSpec spec{2,48000,512};
    spec.offline=true;
    Session session;
    session.graph().setFadeFrames(0);
    if (!project.store || !session.load(*project.store,withBuiltinDevices(),spec)) throw std::runtime_error("reopen built-in song");
    if (preMarker)
        check(!project.store->readOnly() &&
              project.store->db().execAndGet("SELECT count(*) FROM plugin_refs WHERE version='2'").getInt() == 1 &&
              project.store->db().execAndGet("SELECT count(*) FROM extensions WHERE key='parameter_version'").getInt() == 0,
              "DF-E130: a pre-marker v2 song opens writable without rewriting the ref or adding a marker");
    session.transport().play();
    std::vector<float> left(4096), right(4096);
    for (std::size_t at=0; at<left.size(); at+=512) {
        if (!session.clips()->prime()) throw std::runtime_error("prime v1 song");
        float* out[]{left.data()+at,right.data()+at};
        AudioIo io; io.out=out; io.numOut=2; io.frames=512; session.process(io);
    }
    if (rightChannel) *rightChannel = std::move(right);
    return left;
}
void preMarkerPlayback() {
    filterTypeLane();
    filterClipCopy();
    std::vector<float> impulse(4096);
    impulse[256] = 1;
    constexpr auto filter = "org.adidaw.builtin.auto-filter";
    for (bool legacy : {false, true}) {
        const auto centre = reopenLanes(filter, {{1, 5./9}}, impulse, legacy);
        check(centre == impulse, "SC-480: a stored ten-choice DJ lane keeps its exact centre bypass");
        const auto marked = [&](double choice, double low, double high) {
            return reopenLanes(filter, {{1,choice},{43,low},{3,high}}, impulse, legacy, nullptr, false, true);
        };
        const auto dual = marked(1.,.3,.7);
        const auto vowel = reopenLanes(filter, {{1,1.},{3,.7}}, impulse, legacy);
        check(dual != vowel && marked(.9,.3,.7) == vowel && dual != marked(1.,.4,.7) && dual != marked(1.,.3,.8),
              "SC-480: reopened Low + High follows both lanes and the previous step still plays Vowel");
    }
    const auto slope = reopenLanes(filter, {{1, 4./9}, {2, 0}, {3, .5}}, impulse, false, nullptr, true);
    check(slope == reopenLanes(filter, {{1, 4./9}, {2, 1./3}, {3, .5}}, impulse) &&
          slope != reopenLanes(filter, {{1, 4./9}, {2, 0}, {3, .5}}, impulse),
          "DF-E130: unmarked v2 Auto Filter Slope 0 still plays 12 dB, distinct from v1 at 0");
    constexpr auto reverb = "org.adidaw.builtin.reverb";
    const auto wet = reopenLanes(reverb, {{1,0},{5,0},{20,0},{27,1},{29,120./126},{31,1}}, impulse, false, nullptr, true);
    check(std::abs(wet[256] - .25f) < 1.e-5f, "DF-E130: unmarked v2 Reverb Reflect retains its zero dB impulse");
}
void utilityReopen() {
    const std::vector<float> input(4096, .5f);
    for (const bool legacy : {true, false}) {
        for (const auto position : {1./3, 1.}) {
            std::vector<float> right;
            const auto left = reopenLanes("org.adidaw.builtin.utility", {{3, position}}, input, legacy, &right);
            const bool stereo = legacy == (position == 1.);
            const bool swap = !legacy && position == 1.;
            check(std::abs(left.back() - (stereo ? .5f : .25f)) < 1.e-5f &&
                  std::abs(right.back() - (swap ? .5f : .25f)) < 1.e-5f,
                  "reopened Channel lane plays the original pair for its ref version");
        }
    }
}
#endif
// DF-E50 through the product: a lane on Utility's Gain at 0 dB, over a stored
// +6 dB, in an ordinary Session (live) and in an offline export (a render).
void automatedSession() {
#if ADI_WITH_PD
    preMarkerPlayback();
    utilityReopen();
    {
        std::vector<float> impulse(4096);
        impulse[256]=1;
        const auto wet = reopenLanes("org.adidaw.builtin.reverb",{{1,0},{5,0},{20,0},{27,1},{29,60./66},{31,1}},impulse);
        check(std::abs(wet[256]-.25f)<1e-5f, "reopened Reflect automation still plays v1 zero dB");
    }
    for(const bool render:{false,true}) {
        Project project;auto& store=*project.store;auto& db=store.db();
        const auto prepared=prepareBuiltinInsert(store,"org.adidaw.builtin.utility",1);check(commitBuiltinInsert(store,prepared).ok,"automation fixture inserts Utility");
        std::vector<float> samples(8192,0.25f);audio::WavWriter writer(project.temporary.path()/"audio.wav",48000,2,audio::WavFormat::Float32);writer.write(samples.data(),4096);writer.close();
        db.exec("INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'test','audio.wav','wav')");
        db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,1000000000)");
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,4096)");
        OpRequest gain;gain.opType="device.setParam";gain.payload={{"dev",prepared.deviceId},{"param","11"},{"norm",126.0/155}};
        check(OpJournal(store).commit(gain).ok,"stored gain +6 dB");
        {
            SQLite::Statement lane(db,"INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain) VALUES(1,'device',?,'11',1,'normalized')");
            lane.bind(1,prepared.deviceId);lane.exec();
        }
        check(store.putAutomationData(1,std::nullopt,constantLane(120.0/155)),"a lane on Gain at 0 dB");
        SessionSpec spec{2,48000,render?512:64};spec.offline=render;spec.exporting=render;
        Session session;session.graph().setFadeFrames(0);
        check(session.load(store,withBuiltinDevices(),spec),render?"the render loads":"the live session loads");
        if(!session.error().empty())std::printf("session: %s\n",session.error().c_str());
        session.transport().play();
        std::vector<float> left(static_cast<std::size_t>(spec.maxFrames)),right(left.size());float* out[]={left.data(),right.data()};
        bool primed=true;
        for(int block=0;block<(render?6:40);++block){primed=primed && session.clips()->prime();AudioIo io;io.out=out;io.numOut=2;io.frames=spec.maxFrames;session.process(io);}
        std::printf("METRIC Utility automated to 0 dB over a stored +6 dB (%s): %.6f\n",render?"render":"live",left.back());
        check(primed && std::abs(left.back()-0.25f)<2e-5f,render?"the render plays the lane's 0 dB, not the stored +6 dB":"live, the lane's 0 dB plays, not the stored +6 dB");
    }
#endif
}
void playingSession() {
#if ADI_WITH_PD
    Project project;auto& store=*project.store;auto& db=store.db();
    const auto prepared=prepareBuiltinInsert(store,"org.adidaw.builtin.utility",1);check(commitBuiltinInsert(store,prepared).ok,"session fixture inserts builtin");
    std::vector<float> samples(8192,0.25f);audio::WavWriter writer(project.temporary.path()/"audio.wav",48000,2,audio::WavFormat::Float32);writer.write(samples.data(),4096);writer.close();
    db.exec("INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'test','audio.wav','wav')");
    db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,1000000000)");
    db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,4096)");
    OpRequest gain;gain.opType="device.setParam";gain.payload={{"dev",prepared.deviceId},{"param","11"},{"norm",126.0/155}};
    check(OpJournal(store).commit(gain).ok,"persist builtin control as ordinary parameter op");
    Session session;session.graph().setFadeFrames(0);
    check(session.load(store,withBuiltinDevices(),{2,48000,64}) && session.stats().loaded==1,"project internal reference becomes loaded device in ordinary Session");
    if(!session.error().empty())std::printf("session: %s\n",session.error().c_str());
    session.transport().play();std::array<std::array<float,64>,2> output{};float* out[]={output[0].data(),output[1].data()};
    bool primed=true;
    for(int block=0;block<20;++block) {primed=primed && session.clips()->prime();AudioIo io;io.out=out;io.numOut=2;io.frames=64;session.process(io);}
    check(primed && std::abs(output[0][63]-0.25f*std::pow(10.0f,6.0f/20))<2e-5f,"stored built-in gain processes real clip audio through the complete graph");
#endif
    automationEvents();automatedSession();  // DF-E50
#if ADI_WITH_PD
    {
        std::vector<float> tone(4096);
        for (std::size_t i=0; i<tone.size(); ++i)
            tone[i]=static_cast<float>(.25*std::sin(6.283185307179586*static_cast<double>(i)/240));
        const auto key = reopenLanes("org.adidaw.builtin.auto-filter",{{36,1},{37,1},{38,.8}},tone);
        check(*std::max_element(key.begin()+2048,key.end())>.24f,
              "reopened Auto Filter sidechain automation still selects the v1 band-pass");
    }
#endif
}
// DF-M36: session rebuilds prepare every node. A prepare that changes nothing
// never takes the gate (a block in flight would pass unprocessed) and keeps
// the device's state: here a delay's line, against an uninterrupted twin.
void duplicatePrepareKeepsBuiltinState() {
#if ADI_WITH_PD
    constexpr double rate=48000;constexpr std::int32_t frames=64;
    auto live=load("org.adidaw.builtin.delay"),reference=load("org.adidaw.builtin.delay"),
         restarted=load("org.adidaw.builtin.delay");
    auto* gate=adi::device::detail::builtinGateForTesting(*live);
    if(!gate){check(false,"the built-in exposes its gate to the prepare probe");return;}
    for(auto* device:{live.get(),reference.get(),restarted.get()})device->prepare(rate,frames);
    std::uint64_t block=0;
    const auto run=[&](DeviceInstance& device,std::array<std::array<float,64>,2>& audio) {
        float* planes[]={audio[0].data(),audio[1].data()};
        const float* inputs[]={planes[0],planes[1]};
        NodeIo io;io.in=inputs;io.out=planes;io.channels=2;io.frames=frames;io.renderBlock=block;
        device.process(io);
    };
    const auto programme=[&] {
        std::array<std::array<float,64>,2> audio{};
        for(std::size_t c=0;c<audio.size();++c)for(std::size_t i=0;i<audio[c].size();++i) {
            const double t=static_cast<double>(block)*64.+static_cast<double>(i);
            audio[c][i]=static_cast<float>(.5*std::sin(t*(c?.013:.031)));
        }
        return audio;
    };
    // One block through all three: whether live, then restarted, match the reference.
    const auto step=[&] {
        ++block;auto a=programme(),b=a,r=a;
        run(*live,a);run(*restarted,b);run(*reference,r);
        return std::pair{a==r,b==r};
    };
    bool same=true;
    for(int i=0;i<400;++i)same=step().first&&same;
    check(same,"three delays start with the same audio");

    std::atomic<bool> finished{false};
    const auto done=[&]{return finished.load(std::memory_order_acquire);};
    const auto waitFor=[](auto predicate) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(!predicate()) {
            if(std::chrono::steady_clock::now()>=deadline)return false;
            std::this_thread::yield();
        }
        return true;
    };
    ++block;auto during=programme(),expected=during,restartedBlock=during;
    run(*reference,expected);run(*restarted,restartedBlock);
    std::exception_ptr prepareFailure;std::jthread owner;bool admitted=false;
    {
        // With this Pass held, a Hold taken by the prepare stays closed until
        // the Pass leaves: the block below then passes unprocessed.
        const ReactivationGate::Pass inFlight(*gate);
        owner=std::jthread([&] {
            try{live->prepare(rate,frames);}
            catch(...){prepareFailure=std::current_exception();}
            finished.store(true,std::memory_order_release);
        });
        if(waitFor([&]{return done()||gate->closed();})) {
            admitted=static_cast<bool>(inFlight)&&!gate->closed();
            run(*live,during);
        }
    }
    if(!waitFor(done)) {
        std::fputs("FAIL same-format built-in prepare did not unwind after the test released its gate pass\n",stderr);
        std::abort();
    }
    owner.join();
    check(!prepareFailure && admitted && during==expected,
          "a same-format built-in prepare with a block in flight never takes the gate; the block is processed");
    // The control: a real re-preparation loses the line. The native core keeps
    // its line over a same-rate prepare by itself, so the control changes rate.
    restarted->prepare(44100,frames);restarted->prepare(rate,frames);
    bool kept=true,lost=false;
    for(int i=0;i<400;++i){const auto [liveSame,restartedSame]=step();kept=kept&&liveSame;lost=lost||!restartedSame;}
    check(kept,"a repeated identical prepare keeps the delay line: output equals an uninterrupted delay");
    check(lost,"control: a delay re-prepared at another rate and back sounds different, so the comparison can see a reset");
#endif
}
}
// DEV-21: OneShot is a loadable instrument, so a MIDI clip sounds. Through
// the product's own calls: the browser insert (registered as an instrument),
// the sample slot assignment (#414), an ordinary Session with a MIDI clip.
// DEV-22: Hybrid Reverb is loadable. Through the product's calls: the browser
// insert, an impulse response assigned to its slot (#414), an ordinary Session
// at 48 kHz, the Convolution route alone, fully wet, so a constant 0.25 comes
// out at 0.25 times the IR's DC gain once the 256-sample partition has passed.
// Two IRs, each one impulse of 0.5: at the session's rate on its first sample
// (nothing resampled: exact), and at 44.1 kHz 64 samples in (resampled with its
// DC gain kept). An impulse on the very first sample of an IR at another rate
// loses the half of its resampled pulse that falls before time zero.
void hybridSession() {
#if ADI_WITH_PD
    const auto* info=findBuiltin("org.adidaw.builtin.hybrid-reverb");
    check(info && info->available,"Hybrid Reverb is available in the catalogue");
    if(!info || !info->available)return;
    struct Case{std::uint32_t rate;std::size_t at;float tolerance;const char* what;};
    for(const Case& c:{Case{48000,0,1e-6f,"an IR at the session's rate convolves exactly"},
                       Case{44100,64,1e-3f,"an IR at 44.1 kHz is resampled to 48 kHz with its DC gain kept"}}) {
        Project project;auto& store=*project.store;auto& db=store.db();
        const auto inserted=prepareBuiltinInsert(store,"org.adidaw.builtin.hybrid-reverb",1);
        check(inserted.ok && commitBuiltinInsert(store,inserted).ok,"the browser inserts Hybrid Reverb on an audio track");
        const auto ir=project.temporary.path()/"impulse.wav";
        {
            std::vector<float> impulse(512,0.f);impulse[c.at]=.5f;
            audio::WavWriter writer(ir,c.rate,1,audio::WavFormat::Float32);writer.write(impulse.data(),512);writer.close();
        }
        const auto assigned=prepareSampleAssignment(store,inserted.deviceId,1,ir,48000,7);
        if(!assigned.ok)std::printf("assign: %s\n",assigned.error.c_str());
        check(assigned.ok && commitSampleAssignment(store,assigned).ok,"an impulse response is assigned to Hybrid Reverb's slot as one undo step");
        for(const auto& [param,norm]:{std::pair<const char*,double>{"1",1.0},{"14",1.0}}) {  // Route: Convolution; Dry/Wet 100 %
            OpRequest set;set.opType="device.setParam";set.payload={{"dev",inserted.deviceId},{"param",param},{"norm",norm}};
            check(OpJournal(store).commit(set).ok,"Hybrid Reverb parameter set");
        }
        std::vector<float> samples(96000,0.25f);
        audio::WavWriter writer(project.temporary.path()/"audio.wav",48000,2,audio::WavFormat::Float32);writer.write(samples.data(),48000);writer.close();
        db.exec("INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(2,'test','audio.wav','wav')");
        db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,1000000000)");
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,2,0,48000)");
        Session session;session.graph().setFadeFrames(0);
        const bool loaded=session.load(store,withBuiltinDevices(),{2,48000,256});
        if(!session.error().empty())std::printf("session: %s\n",session.error().c_str());
        check(loaded && session.stats().loaded==1,"the project with Hybrid Reverb loads in an ordinary Session");
        session.transport().play();
        std::vector<float> left(256),right(256);float* out[]={left.data(),right.data()};
        for(int block=0;block<40;++block){(void)session.clips()->prime();AudioIo io;io.out=out;io.numOut=2;io.frames=256;session.process(io);}
        std::printf("METRIC Hybrid Reverb, a 0.5 impulse at %u Hz (sample %zu) convolving 0.25 at 48 kHz: %.6f\n",c.rate,c.at,left.back());
        check(std::abs(left.back()-0.125f)<c.tolerance && std::abs(right.back()-0.125f)<c.tolerance,c.what);
    }
#endif
}
// DEV-21 (win, 20 November: option 1): the Sampler is a loadable instrument.
// Its catalogue entry declares 32 sample slots in a declaration text that is
// not a canvas; the slot ops fill them; a filled slot is a zone over every key
// and velocity, so a sample dropped into any slot plays at once, and two
// dropped samples layer, as in Live's Sampler.
#if ADI_WITH_PD
double samplerPeak(const std::vector<std::int32_t>& slots,bool reload,double volumeDb=-12) {
    Project project;auto& store=*project.store;auto& db=store.db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(2,'midi','Keys')");
    const auto inserted=prepareBuiltinInsert(store,std::string(device::samplerUid),2);
    check(inserted.ok && commitBuiltinInsert(store,inserted).ok,"the browser inserts the Sampler on a MIDI track");
    check(db.execAndGet("SELECT subtype FROM plugin_refs WHERE uid='org.adidaw.builtin.sampler'").getString()=="instrument",
          "the Sampler is registered with subtype instrument");
    const auto file=project.temporary.path()/"tone.wav";
    {
        std::vector<float> tone(96000);
        for(std::size_t i=0;i<48000;++i) {
            tone[2*i]=tone[2*i+1]=static_cast<float>(.5*std::sin(2*3.141592653589793*1000*static_cast<double>(i)/48000));
        }
        audio::WavWriter writer(file,48000,2,audio::WavFormat::Float32);writer.write(tone.data(),48000);writer.close();
    }
    for(const auto slot:slots) {
        const auto assigned=prepareSampleAssignment(store,inserted.deviceId,slot,file,48000,7);
        if(!assigned.ok) {
            std::printf("assign: %s\n",assigned.error.c_str());
        }
        check(assigned.ok && commitSampleAssignment(store,assigned).ok,"a sample is assigned to a Sampler slot as one undo step");
    }
    if(volumeDb!=-12) {
        // The hosted parameter path: an ordinary parameter op on Volume ("1",
        // -36..36 dB) reaches the core through SamplerNative's sendParameter.
        OpRequest volume;volume.opType="device.setParam";
        volume.payload={{"dev",inserted.deviceId},{"param","1"},{"norm",(volumeDb+36)/72}};
        check(OpJournal(store).commit(volume).ok,"the Sampler's Volume is set by an ordinary parameter op");
    }
    db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(5,2,'midi',0,23063040)");
    {
        StreamHeader header{static_cast<std::uint32_t>(FourCC::Notes),1,40,1,0};
        NoteRecord note{};note.start_ticks=0;note.dur_ticks=5765760;note.note_id=1;note.key=60;note.vel_on=127;
        note.vel_off=64;note.probability=10000;
        std::vector<std::uint8_t> bytes(sizeof header+sizeof note);
        std::memcpy(bytes.data(),&header,sizeof header);std::memcpy(bytes.data()+sizeof header,&note,sizeof note);
        SQLite::Statement statement(db,"INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(50,5,'notes',?)");
        statement.bind(1,bytes.data(),static_cast<int>(bytes.size()));statement.exec();
    }
    // The project snapshot names each filled slot from the declarations.
    {
        const auto snapshot=SnapshotBuilder::fromStore(store);
        auto order=slots;std::sort(order.begin(),order.end());
        bool named=snapshot->sampleSlots.size()==order.size();
        for(std::size_t i=0;named && i<slots.size();++i) {
            const auto& node=*snapshot->sampleSlots[i];
            named=node.problem.empty() && node.slot==order[i] && node.name=="Sample "+std::to_string(order[i]) && !node.empty;
        }
        check(named,"the snapshot shows each filled Sampler slot by its number and name, in slot order");
    }
    double peak=0;
    for(int pass=0;pass<(reload?2:1);++pass) {
        // The second pass is a fresh Session on the same store: every slot is
        // restored from the project, as on reopening it.
        Session session;session.graph().setFadeFrames(0);
        const bool loaded=session.load(store,withBuiltinDevices(),{2,48000,64});
        if(!session.error().empty()) {
            std::printf("session: %s\n",session.error().c_str());
        }
        check(loaded,"the project with the Sampler loads in an ordinary Session");
        session.transport().play();
        std::array<std::array<float,64>,2> output{};float* out[]={output[0].data(),output[1].data()};
        peak=0;int firstSound=-1;
        for(int block=0;block<200;++block) {
            (void)session.clips()->prime();AudioIo io;io.out=out;io.numOut=2;io.frames=64;session.process(io);
            for(int i=0;i<64;++i) {
                const double v=std::abs(static_cast<double>(output[0][static_cast<std::size_t>(i)]));
                if(v>1e-4 && firstSound<0) {
                    firstSound=block*64+i;
                }
                peak=std::max(peak,v);
            }
        }
        check(slots.empty() || (firstSound>=0 && firstSound<256),"the MIDI clip's note sounds at once");
    }
    return peak;
}
#endif
#if ADI_WITH_PD
void instrumentMpeMasterControls(DeviceInstance& source,const std::filesystem::path& sampleFile) {
    const auto param=[](int index){return std::to_string(index+1);};
    const auto configureShot=[&](DeviceInstance& inst) {
        inst.prepare(48000,64);
        return inst.loadState("sample:1",source.saveState("sample:1")) &&
               inst.setParam(param(OneShot::Attack),ParamValue::withReal(0,0)) &&
               inst.setParam(param(OneShot::Release),ParamValue::withReal(0,1)) &&
               inst.setParam(param(OneShot::Volume),ParamValue::withReal(0,0));
    };
    std::array<std::array<float,64>,2> output{};
    float* out[]{output[0].data(),output[1].data()};
    NodeIo io;io.out=out;io.channels=2;io.frames=64;
    const auto peak=[&](std::size_t from,std::size_t to) {
        double result=0;
        for(std::size_t i=from;i<to;++i)result=std::max(result,std::abs(static_cast<double>(output[0][i])));
        return result;
    };
    // 1. Plain multi-channel MIDI under default Auto route: ch 0 CC64 must NOT bleed onto ch 1.
    {
        auto plain=load("org.adidaw.builtin.oneshot");
        check(configureShot(*plain),"configure OneShot for plain multi-channel isolation");
        const std::array<Event,3> ev{{{
            0,EventType::NoteOn,1,60,31,0,1},
            {4,EventType::Controller,0,0,0,64,1},
            {8,EventType::NoteOff,1,60,31,0,0}}};
        io.events={ev.data(),static_cast<std::int32_t>(ev.size())};
        plain->process(io);
        check(peak(57,64)==0,"default Auto route keeps plain ch 0 CC64 isolated from ch 1");
    }
    // 2. Live MPE Lower Zone and Upper Zone via MpeParser under default Auto route.
    for(const bool upper:{false,true}) {
        auto inst=load("org.adidaw.builtin.oneshot");
        check(configureShot(*inst),upper?"configure OneShot for MPE Upper Zone":"configure OneShot for MPE Lower Zone");
        MpeParser parser;
        parser.setZone(upper?MpeZone::upper(7):MpeZone::lower());
        std::vector<Event> parsed;
        const auto sink=[](void* ctx,const Event& e) noexcept {
            auto ev=e;
            if(ev.type!=EventType::Controller && ev.channel>0)--ev.channel;
            static_cast<std::vector<Event>*>(ctx)->push_back(ev);
            return true;
        };
        const std::uint8_t memberCh=upper?14:1; // 0-based ch 14 (MIDI 15) vs ch 1 (MIDI 2)
        const std::uint8_t masterCh=upper?15:0; // 0-based ch 15 (MIDI 16) vs ch 0 (MIDI 1)
        const std::uint8_t onMsg[3]{static_cast<std::uint8_t>(0x90|memberCh),60,127};
        const std::uint8_t pedDown[3]{static_cast<std::uint8_t>(0xb0|masterCh),64,127};
        const std::uint8_t offMsg[3]{static_cast<std::uint8_t>(0x80|memberCh),60,0};
        parser.setFrame(0);parser.feed(onMsg,3,sink,&parsed);
        parser.setFrame(4);parser.feed(pedDown,3,sink,&parsed);
        parser.setFrame(8);parser.feed(offMsg,3,sink,&parsed);
        io.events={parsed.data(),static_cast<std::int32_t>(parsed.size())};
        inst->process(io);
        io.events={};
        inst->process(io);
        check(peak(0,64)>.05,upper?"MPE Upper Zone master ch 15 CC64 sustains member ch 14"
                                  :"MPE Lower Zone master ch 0 CC64 sustains member ch 1");
        // Untagged flush (as LiveMidiInput::release emits on disarm) still releases sustained voices.
        const Event flushUp{0,EventType::Controller,masterCh,0,0,64,0};
        io.events={&flushUp,1};
        inst->process(io);
        check(peak(57,64)==0,upper?"releasing Upper Zone master CC64 releases member ch 14"
                                  :"releasing Lower Zone master CC64 releases member ch 1");
    }
    // 3. Explicit MpeMidi + Upper Zone on untagged events.
    {
        auto explicitUpper=load("org.adidaw.builtin.oneshot");
        check(configureShot(*explicitUpper) &&
                  explicitUpper->setExpressionRoute(RouteChoice::MpeMidi) &&
                  explicitUpper->setMpeOutputZone(MpeOutputZone{true,7}),
              "configure explicit Upper Zone on OneShot");
        const std::array<Event,3> ev{{{
            0,EventType::NoteOn,14,60,41,0,1},
            {4,EventType::Controller,15,0,0,64,1},
            {8,EventType::NoteOff,14,60,41,0,0}}};
        io.events={ev.data(),static_cast<std::int32_t>(ev.size())};
        explicitUpper->process(io);
        io.events={};
        explicitUpper->process(io);
        check(peak(0,64)>.05,"explicit Upper Zone sustains untagged member ch 14 from ch 15 CC64");
    }
    const auto parseMidi=[](MpeParser& parser,std::int32_t frame,const std::uint8_t* bytes,std::int32_t n,
                            std::vector<Event>& parsedEvents) {
        const auto sink=[](void* ctx,const Event& e) noexcept {
            auto ev=e;
            if(ev.type!=EventType::Controller && ev.channel>0)--ev.channel;
            static_cast<std::vector<Event>*>(ctx)->push_back(ev);
            return true;
        };
        parser.setFrame(frame);
        parser.feed(bytes,n,sink,&parsedEvents);
    };
    // 4. Mixed tagged CC64 + untagged ch 0 CC1 must NOT break subsequent untagged disarm CC64=0 release.
    {
        auto inst=load("org.adidaw.builtin.oneshot");
        check(configureShot(*inst),"configure OneShot for mixed tagged/untagged ch 0 sustain release");
        MpeParser parser;
        parser.setZone(MpeZone::lower());
        std::vector<Event> parsed;
        const std::uint8_t onMsg[3]{0x91,60,127},pedDown[3]{0xb0,64,127},offMsg[3]{0x81,60,0};
        parseMidi(parser,0,onMsg,3,parsed);
        parseMidi(parser,4,pedDown,3,parsed);
        parseMidi(parser,8,offMsg,3,parsed);
        io.events={parsed.data(),static_cast<std::int32_t>(parsed.size())};
        inst->process(io);
        const Event untaggedMod{0,EventType::Controller,0,0,0,1,0.25};
        io.events={&untaggedMod,1};
        inst->process(io);
        check(peak(0,64)>.05,"untagged ch 0 CC1 keeps MPE-sustained member ch 1 sounding");
        const Event disarmUp{0,EventType::Controller,0,0,0,64,0};
        io.events={&disarmUp,1};
        inst->process(io);
        check(peak(57,64)==0,"untagged disarm CC64=0 still releases member ch 1 after untagged ch 0 CC1");
    }
    // SC-1007: a second, untagged pedal down must not orphan the held members.
    // Releasing the key precedes both the duplicate down and the disarm flush.
    for (const bool upper : {false,true}) {
        auto inst = load("org.adidaw.builtin.oneshot");
        check(configureShot(*inst),"configure sustained MPE duplicate pedal");
        const std::uint8_t master = upper ? 15 : 0;
        const std::uint8_t member = upper ? 14 : 1;
        const auto mask = static_cast<std::uint16_t>(1u << member);
        const std::array<Event,3> start{{
            {0,EventType::NoteOn,member,60,71,0,1},
            {4,EventType::Controller,master,mask,0,64,1},
            {8,EventType::NoteOff,member,60,71,0,0}}};
        io.events={start.data(),3}; inst->process(io);
        check(peak(57,64)>.01,"SC-1007 tagged master pedal holds the released key");
        const Event repeat{0,EventType::Controller,master,0,0,64,1};
        io.events={&repeat,1}; inst->process(io);
        check(peak(57,64)>.01,"SC-1007 ordinary duplicate pedal down does not lift the tagged pedal");
        const Event flush{0,EventType::Controller,master,0,0,64,0};
        io.events={&flush,1}; inst->process(io);
        check(peak(57,64)==0,"SC-1007 disarm releases sustained notes after a duplicate untagged pedal down");
    }
    // A narrower MCM keeps the pedal on the retained members only.
    for (const int count : {0,1,2}) {
        for (const bool tagged : {false,true}) {
            auto inst = load("org.adidaw.builtin.oneshot");
            check(configureShot(*inst),"configure MCM pedal resize");
            const auto members = static_cast<std::uint16_t>(tagged ? 14 : 0);
            const std::array<Event,6> start{{
                {0,EventType::Controller,0,0,0,101,0.0},
                {0,EventType::Controller,0,0,0,100,6.0/127.0},
                {0,EventType::Controller,0,0,0,6,3.0/127.0},
                {0,EventType::NoteOn,2,60,72,0,1},
                {4,EventType::Controller,0,members,0,64,1},
                {8,EventType::NoteOff,2,60,72,0,0}}};
            io.events={start.data(),6}; inst->process(io);
            check(peak(57,64)>.01,"SC-1007 MCM sustained the second member before resize");
            const Event resize{0,EventType::Controller,0,0,0,6,static_cast<double>(count)/127.0};
            io.events={&resize,1}; inst->process(io);
            check(count==2 ? peak(57,64)>.01 : peak(57,64)==0,
                  "SC-1007 removed members release when a zone shrinks or switches off, retained members keep playing");
            const Event flush{0,EventType::Controller,0,0,0,64,0};
            io.events={&flush,1}; inst->process(io);
            check(peak(57,64)==0,"SC-1007 disarm after resizing leaves no sustained member");
        }
    }
    // A received Upper Zone takes its members out of the explicit Lower Zone.
    {
        auto inst = load("org.adidaw.builtin.oneshot");
        check(configureShot(*inst) && inst->setExpressionRoute(RouteChoice::MpeMidi),
              "configure the explicit default Lower Zone");
        const std::array<Event,6> upper{{
            {0,EventType::Controller,15,0,0,101,0.},
            {0,EventType::Controller,15,0,0,100,6./127.},
            {0,EventType::Controller,15,0,0,6,7./127.},
            {0,EventType::NoteOn,14,60,73,0,1},
            {4,EventType::Controller,15,0,0,64,1},
            {8,EventType::NoteOff,14,60,73,0,0}}};
        io.events={upper.data(),6}; inst->process(io);
        check(peak(57,64)>.01,"Upper Zone master takes precedence on reassigned member 14");
        const Event disable{0,EventType::Controller,15,0,0,6,0};
        io.events={&disable,1}; inst->process(io);
        check(peak(57,64)==0,"disabling Upper Zone releases its held member");
    }
    // A member still holding its own pedal stays sounding after the master is disabled.
    {
        auto inst = load("org.adidaw.builtin.oneshot");
        check(configureShot(*inst),"configure independent member sustain");
        const std::array<Event,8> events{{
            {0,EventType::Controller,0,0,0,101,0.},
            {0,EventType::Controller,0,0,0,100,6./127.},
            {0,EventType::Controller,0,0,0,6,2./127.},
            {0,EventType::NoteOn,2,60,74,0,1},
            {4,EventType::Controller,0,0,0,64,1},
            {6,EventType::Controller,2,0,0,64,1},
            {8,EventType::NoteOff,2,60,74,0,0},
            {10,EventType::Controller,0,0,0,6,0}}};
        io.events={events.data(),8}; inst->process(io);
        check(peak(57,64)>.01,"zone removal respects a separate member pedal");
        const Event up{0,EventType::Controller,2,0,0,64,0};
        io.events={&up,1}; inst->process(io);
        check(peak(57,64)==0,"the last pedal releases its note");
    }
    // 5. Master Pitch Bend, Master CC1 (Mod Wheel), and Master CC123/CC120 (plus plain ch 0 isolation).
    {
        const auto countCrossings=[&](DeviceInstance& inst,const std::vector<Event>& first) {
            io.events={first.data(),static_cast<std::int32_t>(first.size())};
            inst.process(io);
            io.events={};
            int crossings=0;
            float prev=0.f;
            for(int b=0;b<20;++b) {
                inst.process(io);
                for(std::size_t i=0;i<64;++i) {
                    const float cur=output[0][i];
                    if((prev<=0.f && cur>0.f) || (prev>=0.f && cur<0.f))++crossings;
                    prev=cur;
                }
            }
            return crossings;
        };
        auto plainBend=load("org.adidaw.builtin.oneshot");
        auto mpeBend=load("org.adidaw.builtin.oneshot");
        check(configureShot(*plainBend) && configureShot(*mpeBend),"configure OneShot for master Pitch Bend");
        const std::vector<Event> plainEv{
            {0,EventType::NoteOn,1,60,51,0,1},
            {0,EventType::NoteExpression,0,static_cast<std::uint16_t>(ExpressionDim::Pitch),0,0,12.0}};
        MpeParser parser;
        parser.setZone(MpeZone::lower());
        std::vector<Event> mpeEv;
        const std::uint8_t onMsg[3]{0x91,60,127},bendUp[3]{0xe0,0x7f,0x7f};
        parseMidi(parser,0,onMsg,3,mpeEv);
        parseMidi(parser,0,bendUp,3,mpeEv);
        const int plainCount=countCrossings(*plainBend,plainEv);
        const int mpeCount=countCrossings(*mpeBend,mpeEv);
        check(plainCount>=50 && plainCount<=56 && mpeCount>=plainCount+4,
              "MPE master Pitch Bend shifts member ch 1 while plain ch 0 bend stays isolated");

        // Master CC1 (Mod Wheel) with LfoShape=4 (Saw_up starts at -1 -> amplitude scales by 1 - modulation).
        const auto configureMod=[&](DeviceInstance& inst) {
            return configureShot(inst) &&
                   inst.setParam(param(OneShot::LfoOn),ParamValue::withReal(0,1)) &&
                   inst.setParam(param(OneShot::LfoShape),ParamValue::withReal(0,4)) &&
                   inst.setParam(param(OneShot::LfoRate),ParamValue::withReal(0,0.01)) &&
                   inst.setParam(param(OneShot::LfoVolume),ParamValue::withReal(0,100));
        };
        auto plainMod=load("org.adidaw.builtin.oneshot");
        auto mpeMod=load("org.adidaw.builtin.oneshot");
        check(configureMod(*plainMod) && configureMod(*mpeMod),"configure OneShot for master CC1 modulation");
        const std::array<Event,2> plainModEv{{{0,EventType::Controller,0,0,0,1,0.0},
                                              {0,EventType::NoteOn,1,60,52,0,1}}};
        io.events={plainModEv.data(),static_cast<std::int32_t>(plainModEv.size())};
        plainMod->process(io);
        const double plainModPeak=peak(0,64);
        MpeParser modParser;
        modParser.setZone(MpeZone::lower());
        std::vector<Event> mpeModEv;
        const std::uint8_t modZero[3]{0xb0,1,0};
        parseMidi(modParser,0,modZero,3,mpeModEv);
        parseMidi(modParser,0,onMsg,3,mpeModEv);
        io.events={mpeModEv.data(),static_cast<std::int32_t>(mpeModEv.size())};
        mpeMod->process(io);
        const double mpeModPeak=peak(0,64);
        check(plainModPeak<.01 && mpeModPeak>.4,
              "MPE master CC1 scales member ch 1 LFO depth while plain ch 0 CC1 stays isolated");

        // Master CC123 (All Notes Off) and CC120 (All Sound Off).
        for(const std::uint32_t cc:{123u,120u}) {
            auto plainPanic=load("org.adidaw.builtin.oneshot");
            auto mpePanic=load("org.adidaw.builtin.oneshot");
            check(configureShot(*plainPanic) && configureShot(*mpePanic),"configure OneShot for master panic CC");
            const Event plainOn{0,EventType::NoteOn,1,60,53,0,1};
            io.events={&plainOn,1};plainPanic->process(io);
            const Event plainCc{0,EventType::Controller,0,0,0,cc,0};
            io.events={&plainCc,1};plainPanic->process(io);
            const double plainAfter=peak(57,64);

            MpeParser panicParser;
            panicParser.setZone(MpeZone::lower());
            std::vector<Event> startEv,ccEv;
            parseMidi(panicParser,0,onMsg,3,startEv);
            io.events={startEv.data(),static_cast<std::int32_t>(startEv.size())};
            mpePanic->process(io);
            const std::uint8_t ccMsg[3]{0xb0,static_cast<std::uint8_t>(cc),0};
            parseMidi(panicParser,0,ccMsg,3,ccEv);
            io.events={ccEv.data(),static_cast<std::int32_t>(ccEv.size())};
            mpePanic->process(io);
            const double mpeAfter=cc==120u?peak(0,64):peak(57,64);
            check(plainAfter>.05 && mpeAfter==0,
                  cc==120u?"MPE master CC120 silences member ch 1 immediately while plain ch 0 stays isolated"
                          :"MPE master CC123 fades member ch 1 while plain ch 0 stays isolated");
        }
    }
    // 6. Dual Zone via MPE MCM (RPN 0,6): Lower (ch 0 -> ch 1..7) and Upper (ch 15 -> ch 8..14).
    {
        auto dual=load("org.adidaw.builtin.oneshot");
        check(configureShot(*dual),"configure OneShot for Dual Zone MCM");
        const std::array<Event,6> mcm{{{
            0,EventType::Controller,0,0,0,101,0.0},
            {0,EventType::Controller,0,0,0,100,6.0/127.0},
            {0,EventType::Controller,0,0,0,6,7.0/127.0},
            {0,EventType::Controller,15,0,0,101,0.0},
            {0,EventType::Controller,15,0,0,100,6.0/127.0},
            {0,EventType::Controller,15,0,0,6,7.0/127.0}}};
        io.events={mcm.data(),static_cast<std::int32_t>(mcm.size())};
        dual->process(io);
        // Lower master ch 0 sustains ch 1, NOT Upper member ch 14.
        const std::array<Event,3> lowerCross{{{0,EventType::NoteOn,14,60,61,0,1},
                                              {4,EventType::Controller,0,0,0,64,1},
                                              {8,EventType::NoteOff,14,60,61,0,0}}};
        io.events={lowerCross.data(),static_cast<std::int32_t>(lowerCross.size())};
        dual->process(io);
        check(peak(57,64)==0,"Dual Zone MCM: Lower master ch 0 does not sustain Upper member ch 14");
        const std::array<Event,2> lowerHit{{{0,EventType::NoteOn,1,60,62,0,1},
                                            {8,EventType::NoteOff,1,60,62,0,0}}};
        io.events={lowerHit.data(),static_cast<std::int32_t>(lowerHit.size())};
        dual->process(io);
        io.events={};dual->process(io);
        check(peak(0,64)>.05,"Dual Zone MCM: Lower master ch 0 sustains Lower member ch 1");
        const Event lowerUp{0,EventType::Controller,0,0,0,64,0};
        io.events={&lowerUp,1};dual->process(io);
        check(peak(57,64)==0,"Dual Zone MCM: releasing Lower master ch 0 releases member ch 1");
        // Upper master ch 15 sustains ch 14, NOT Lower member ch 1.
        const std::array<Event,3> upperCross{{{0,EventType::NoteOn,1,60,63,0,1},
                                              {4,EventType::Controller,15,0,0,64,1},
                                              {8,EventType::NoteOff,1,60,63,0,0}}};
        io.events={upperCross.data(),static_cast<std::int32_t>(upperCross.size())};
        dual->process(io);
        check(peak(57,64)==0,"Dual Zone MCM: Upper master ch 15 does not sustain Lower member ch 1");
        const std::array<Event,2> upperHit{{{0,EventType::NoteOn,14,60,64,0,1},
                                            {8,EventType::NoteOff,14,60,64,0,0}}};
        io.events={upperHit.data(),static_cast<std::int32_t>(upperHit.size())};
        dual->process(io);
        io.events={};dual->process(io);
        check(peak(0,64)>.05,"Dual Zone MCM: Upper master ch 15 sustains Upper member ch 14");
        // A stale Lower Zone tag on CC120/CC123 must honour MCM boundaries and never cut Upper Zone members.
        for(const std::uint32_t cc:{123u,120u}) {
            auto dualPanic=load("org.adidaw.builtin.oneshot");
            check(configureShot(*dualPanic),"configure Dual Zone MCM panic isolation");
            io.events={mcm.data(),static_cast<std::int32_t>(mcm.size())};
            dualPanic->process(io);
            const Event upperOn{0,EventType::NoteOn,14,60,65u + cc,0,1};
            io.events={&upperOn,1};dualPanic->process(io);
            const Event staleLowerPanic{0,EventType::Controller,0,0xFFFEu,0,cc,0};
            io.events={&staleLowerPanic,1};dualPanic->process(io);
            io.events={};dualPanic->process(io);
            check(peak(0,64)>.05,
                  cc==120u ? "Dual Zone MCM: stale-tagged Lower master CC120 spares Upper member ch 14"
                           : "Dual Zone MCM: stale-tagged Lower master CC123 spares Upper member ch 14");
        }
        const Event memberPanic{0,EventType::Controller,1,0xFFFEu,0,120,0};
        io.events={&memberPanic,1};dual->process(io);
        io.events={};dual->process(io);
        check(peak(0,64)>.05,"A tagged CC120 from a member channel has no master privileges");
        // Explicitly disabling Lower Zone (MCM count 0) must also block a stale-tagged ch 0 panic.
        auto disabledLower=load("org.adidaw.builtin.oneshot");
        check(configureShot(*disabledLower),"configure disabled Lower Zone MCM panic isolation");
        const std::array<Event,4> disableLower{{{0,EventType::Controller,0,0,0,101,0.0},
                                                {0,EventType::Controller,0,0,0,100,6.0/127.0},
                                                {0,EventType::Controller,0,0,0,6,0.0},
                                                {0,EventType::NoteOn,1,60,66,0,1}}};
        io.events={disableLower.data(),static_cast<std::int32_t>(disableLower.size())};
        disabledLower->process(io);
        const Event staleOff{0,EventType::Controller,0,0xFFFEu,0,120,0};
        io.events={&staleOff,1};disabledLower->process(io);
        io.events={};disabledLower->process(io);
        check(peak(0,64)>.05,"Disabled Lower Zone MCM blocks stale-tagged ch 0 CC120 from cutting ch 1");
    }
    // 7. Plain route blocks tagged MPE master controls; mpeOutputZone() round-trips on typed-MIDI built-ins only.
    {
        auto blocked=load("org.adidaw.builtin.oneshot");
        check(configureShot(*blocked) && blocked->setExpressionRoute(RouteChoice::Plain),
              "configure OneShot on Plain route");
        MpeParser parser;
        parser.setZone(MpeZone::lower());
        std::vector<Event> parsed;
        const std::uint8_t onMsg[3]{0x91,60,127},pedDown[3]{0xb0,64,127},offMsg[3]{0x81,60,0};
        parseMidi(parser,0,onMsg,3,parsed);
        parseMidi(parser,4,pedDown,3,parsed);
        parseMidi(parser,8,offMsg,3,parsed);
        io.events={parsed.data(),static_cast<std::int32_t>(parsed.size())};
        blocked->process(io);
        check(peak(57,64)==0,"Plain route blocks tagged MPE master CC64 from sustaining member ch 1");
        check(blocked->mpeOutputZone()==MpeOutputZone{} &&
                  blocked->setMpeOutputZone(MpeOutputZone{true,7}) &&
                  blocked->mpeOutputZone()==MpeOutputZone{true,7} &&
                  blocked->setMpeOutputZone(MpeOutputZone{}) &&
                  blocked->mpeOutputZone()==MpeOutputZone{},
              "OneShot mpeOutputZone() round-trips default and custom zones");
        // Switching to Plain or shrinking mpeOutputZone while a member voice is master-sustained releases it.
        for(const bool toPlain:{true,false}) {
            auto live=load("org.adidaw.builtin.oneshot");
            check(configureShot(*live) && live->setExpressionRoute(RouteChoice::MpeMidi) &&
                      live->setMpeOutputZone(MpeOutputZone{false,7}),
                  "configure OneShot with explicit MPE zone before live route/zone change");
            const std::array<Event,3> hold{{{0,EventType::NoteOn,2,60,67,0,1},
                                            {4,EventType::Controller,0,0,0,64,1},
                                            {8,EventType::NoteOff,2,60,67,0,0}}};
            io.events={hold.data(),static_cast<std::int32_t>(hold.size())};
            live->process(io);
            check(peak(57,64)>.05,"member ch 2 stays sustained by master ch 0 before zone change");
            if(toPlain) check(live->setExpressionRoute(RouteChoice::Plain),"switch OneShot to Plain route");
            else check(live->setMpeOutputZone(MpeOutputZone{false,1}),"shrink OneShot MPE zone to 1 member");
            io.events={};
            live->process(io);
            check(peak(57,64)==0,
                  toPlain ? "switching OneShot to Plain releases master-sustained member voice"
                          : "shrinking OneShot MPE zone releases removed master-sustained member voice");
        }
        auto delay=load("org.adidaw.builtin.delay");
        check(!delay->mpeOutputZone().has_value() && !delay->setMpeOutputZone(MpeOutputZone{true,7}),
              "non-typed-MIDI built-ins return nullopt from mpeOutputZone()");
    }
    // 8. Sampler: plain ch 0/1 isolation, live MPE master CC64 + untagged CC1 + disarm flush, and mpeOutputZone().
    {
        const auto sampleBytes=Payload::to_cbor(device::captureBuiltinSample(
            device::samplerUid,1,sampleFile,sampleFile,48000));
        const auto configureSampler=[&](DeviceInstance& inst) {
            inst.prepare(48000,64);
            return inst.loadState("sample:1",sampleBytes) &&
                   inst.setParam("1",ParamValue::withReal(0,0)) &&
                   inst.setParam("3",ParamValue::withReal(0,0.1)) &&
                   inst.setParam("6",ParamValue::withReal(0,1));
        };
        auto plainSmp=load("org.adidaw.builtin.sampler");
        check(configureSampler(*plainSmp),"configure Sampler for plain multi-channel isolation");
        const std::array<Event,3> plainEv{{{0,EventType::NoteOn,1,60,71,0,1},
                                           {4,EventType::Controller,0,0,0,64,1},
                                           {8,EventType::NoteOff,1,60,71,0,0}}};
        io.events={plainEv.data(),static_cast<std::int32_t>(plainEv.size())};
        plainSmp->process(io);
        check(peak(57,64)==0,"Sampler under Auto keeps plain ch 0 CC64 isolated from ch 1");

        auto mpeSmp=load("org.adidaw.builtin.sampler");
        check(configureSampler(*mpeSmp) && mpeSmp->mpeOutputZone()==MpeOutputZone{} &&
                  mpeSmp->setMpeOutputZone(MpeOutputZone{true,7}) &&
                  mpeSmp->mpeOutputZone()==MpeOutputZone{true,7} &&
                  mpeSmp->setMpeOutputZone(MpeOutputZone{}),
              "Sampler loads sample slot 1 and round-trips mpeOutputZone()");
        MpeParser parser;
        parser.setZone(MpeZone::lower());
        std::vector<Event> parsed;
        const std::uint8_t onMsg[3]{0x91,60,127},pedDown[3]{0xb0,64,127},offMsg[3]{0x81,60,0};
        parseMidi(parser,0,onMsg,3,parsed);
        parseMidi(parser,4,pedDown,3,parsed);
        parseMidi(parser,8,offMsg,3,parsed);
        io.events={parsed.data(),static_cast<std::int32_t>(parsed.size())};
        mpeSmp->process(io);
        const Event untaggedMod{0,EventType::Controller,0,0,0,1,0.25};
        io.events={&untaggedMod,1};
        mpeSmp->process(io);
        check(peak(0,64)>.05,"Sampler MPE Lower Zone master ch 0 CC64 sustains member ch 1 across untagged CC1");
        const Event disarmUp{0,EventType::Controller,0,0,0,64,0};
        io.events={&disarmUp,1};
        mpeSmp->process(io);
        check(peak(57,64)==0,"Sampler releases MPE-sustained member ch 1 on untagged disarm CC64=0");
    }
}
#endif
void samplerSession() {
#if ADI_WITH_PD
    const auto* info=findBuiltin(device::samplerUid);
    check(info && info->instrument && info->midi && info->inputs==0 && info->available && builtinCanvas(device::samplerUid).empty(),
          "the Sampler is in the catalogue as an instrument, with declarations that are not a canvas");
    check(!device::makeNativePdDevice(builtinDeclarations(device::samplerUid),0,2) &&
          !device::makeNativePdDevice(builtinDeclarations(device::samplerUid),2,2),"no Pd canvas path can become the Sampler");
    auto instance=load("org.adidaw.builtin.sampler");
    check(instance->eventFlow()==EventFlow::Consume && instance->paramCount()==24,"it consumes notes and has its 24 parameters");
    const auto roles=instance->stateRoles();
    check(roles.size()==33 && roles.front()=="state" && roles[1]=="sample:1" && roles.back()=="sample:32","32 sample roles beside its state");
    check(instance->saveState("state").size()<4096,"its parameter state holds no audio");
    const double one=.5*std::pow(10.,-12./20);   // the 0.5 sine at the default -12 dB
    const double slot5=samplerPeak({5},true);
    std::printf("METRIC Sampler, slot 5: peak %.4f (expected %.4f)\n",slot5,one);
    check(std::abs(slot5-one)<2e-3,"a sample dropped into slot 5 plays at once over every key, and again after reopening");
    const double loud=samplerPeak({5},false,0);
    std::printf("METRIC Sampler, slot 5 at Volume 0 dB: peak %.4f (expected 0.5000)\n",loud);
    check(std::abs(loud-.5)<5e-3,"Volume set to 0 dB reaches the core: the 0.5 sine plays at 0.5");
    check(device::Sampler::kEventCapacity>=OneShotPdMidi::capacity,"the Sampler's event list holds every event its MIDI wiring can bring");
    const double layered=samplerPeak({10,2},false);
    std::printf("METRIC Sampler, slots 2 and 10: peak %.4f (expected %.4f)\n",layered,2*one);
    check(std::abs(layered-2*one)<4e-3,"two dropped samples layer (slots 10 and 2: the snapshot lists them 2, 10)");
    check(samplerPeak({},false)==0,"an empty Sampler is silent");
    Project project;auto& store=*project.store;
    // On a MIDI track: an instrument is refused on the helper's audio track 1 (walk-A A7).
    store.db().exec("INSERT INTO tracks(id,kind,name) VALUES(2,'midi','Keys')");
    const auto inserted=prepareBuiltinInsert(store,std::string(device::samplerUid),2);
    check(inserted.ok && commitBuiltinInsert(store,inserted).ok,"a Sampler for the slot checks");
    check(prepareSampleClear(store,inserted.deviceId,1).ok && prepareSampleClear(store,inserted.deviceId,32).ok &&
          !prepareSampleClear(store,inserted.deviceId,0).ok && !prepareSampleClear(store,inserted.deviceId,33).ok,
          "slots 1 to 32 are declared, 0 and 33 refused");
    // A source fits a built-in's state when its float backup does: 8M values.
    check(device::builtinSampleStateFits(8u*1024u*1024u,1) && device::builtinSampleStateFits(4u*1024u*1024u,2) &&
          !device::builtinSampleStateFits(4u*1024u*1024u+1u,2) && !device::builtinSampleStateFits(0,2),
          "a stereo sample holds at most 4M frames, a mono one 8M");
#endif
}
#if ADI_WITH_PD
void instrumentSustainWithAutomation(DeviceInstance& source) {
    auto instrument=load("org.adidaw.builtin.oneshot");
    const auto param=[](int index){return std::to_string(index+1);};
    const auto volume=param(OneShot::Volume);
    instrument->prepare(48000,64);
    check(instrument->loadState("sample:1",source.saveState("sample:1")) &&
          instrument->setParam(param(OneShot::Attack),ParamValue::withReal(0,0)) &&
          instrument->setParam(param(OneShot::Release),ParamValue::withReal(0,1)) &&
          instrument->setParam(volume,ParamValue::withReal(0,0)),"OneShot loads the sample for live MIDI");
    std::array<std::array<float,64>,2> output{};
    float* out[]{output[0].data(),output[1].data()};
    NodeIo io;io.out=out;io.channels=2;io.frames=64;
    const auto peak=[&](std::size_t from,std::size_t to) {
        double result=0;
        for(std::size_t i=from;i<to;++i)result=std::max(result,std::abs(static_cast<double>(output[0][i])));
        return result;
    };
    const std::array<Event,4> play{{{0,EventType::NoteOn,7,60,1,0,1},
        {12,EventType::Controller,7,0,0,64,1},
        {32,EventType::ParamValue,0,0,0,OneShot::Volume+1,0},
        {48,EventType::NoteOff,7,60,1,0,0}}};
    io.events={play.data(),static_cast<std::int32_t>(play.size())};
    allocations.store(0,std::memory_order_relaxed);counting=true;
    {audio::CallbackScope callback;instrument->process(io);}
    counting=false;
    check(peak(12,32)>.05 && peak(34,48)<.025 && allocations.load(std::memory_order_relaxed)==0,
          "typed MIDI and one-based automation share a split callback without allocating");
    const Event restore{0,EventType::ParamValue,0,0,0,OneShot::Volume+1,
                        instrument->getParam(volume).normalized};
    io.events={&restore,1};
    instrument->process(io);
    check(peak(0,64)>.05,"the pedal holds the released live note across automation");
    const Event pedalUp{8,EventType::Controller,7,0,0,64,0};
    io.events={&pedalUp,1};
    instrument->process(io);
    check(peak(0,8)>.05 && peak(57,64)==0,"the pedal starts the one-millisecond release at its frame");

    // Let the key and pedal up during bypass, then listen for stale voices.
    for(bool sampler:{false,true}) {
        auto bypassed=load(sampler?"org.adidaw.builtin.sampler":"org.adidaw.builtin.oneshot");
        auto sample=Payload::from_cbor(source.saveState("sample:1"));
        sample["uid"]=bypassed->identity().uid;
        check(bypassed->loadState("sample:1",Payload::to_cbor(sample)) &&
              (sampler || bypassed->setParam(param(OneShot::LoopOn),ParamValue::withReal(1,1))) &&
              bypassed->setParam(sampler?"3":param(OneShot::Attack),ParamValue::fromNormalized(0)) &&
              bypassed->setParam(sampler?"6":param(OneShot::Release),ParamValue::fromNormalized(0)) &&
              bypassed->setParam(sampler?"1":volume,ParamValue::withReal(0,0)),"configure instrument for bypass");
        DeviceNode node(*bypassed);
        Graph graph;
        const auto id=graph.addNode(node);
        graph.setOutput(id);
        graph.prepare(48000,64);
        AudioIo aio;aio.out=out;aio.numOut=2;aio.frames=64;
        graph.pushInputEvent(id,{0,EventType::NoteOn,0,60,11,0,1});
        graph.pushInputEvent(id,{8,EventType::Controller,0,0,0,64,1});
        graph.process(aio);
        check(peak(16,64)>.05,"instrument sounds before bypass");
        check(node.needsBypassTransition(0),"a sounding instrument requires a bypass transition");
        node.setBypassed(true);
        graph.pushInputEvent(id,{0,EventType::NoteOff,0,60,11,0,0});
        graph.pushInputEvent(id,{4,EventType::Controller,0,0,0,64,0});
        allocations.store(0,std::memory_order_relaxed);counting=true;
        {audio::CallbackScope callback;graph.process(aio);}
        counting=false;
        check(!allocations.load(std::memory_order_relaxed),"instrument bypass does not allocate");
        check(!node.needsBypassTransition(0),"bypass transition resets typed MIDI once and allows suspension");
        node.setBypassed(false);
        graph.process(aio);
        check(peak(0,64)==0,"un-bypassing instrument does not resurrect notes released while bypassed");
        graph.pushInputEvent(id,{0,EventType::NoteOn,0,62,12,0,1});
        graph.pushInputEvent(id,{8,EventType::NoteOff,0,62,12,0,0});
        graph.process(aio);
        check(peak(57,64)==0,"un-bypassed instrument does not keep stale sustain latched");
        graph.pushInputEvent(id,{0,EventType::NoteOn,0,64,13,0,1});
        graph.pushInputEvent(id,{8,EventType::Controller,0,0,0,64,1});
        graph.process(aio);
        check(peak(16,64)>.05,"second note sounds before release");
        bypassed->release();
        bypassed->prepare(48000,64);
        io.events={};
        bypassed->process(io);
        check(peak(0,64)==0,"release followed by same-rate prepare resets instrument voices");
        const std::array<Event,2> pair{{{0,EventType::NoteOn,0,60,14,0,1},
                                        {8,EventType::NoteOff,0,60,14,0,0}}};
        io.events={pair.data(),2};
        bypassed->process(io);
        check(peak(0,8)>.05 && peak(57,64)==0,"same-rate prepare clears the old pedal");
        io.events={};
    }
}
#endif
void instrumentSession() {
#if ADI_WITH_PD
    const auto* info=findBuiltin("org.adidaw.builtin.oneshot");
    check(info && info->instrument && info->midi && info->inputs==0 && info->available,"OneShot is in the catalogue as an instrument");
    auto instance=load("org.adidaw.builtin.oneshot");
    check(instance->eventFlow()==EventFlow::Consume,"and consumes the notes it is given");
    Project project;auto& store=*project.store;auto& db=store.db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(2,'midi','Keys')");
    const auto inserted=prepareBuiltinInsert(store,"org.adidaw.builtin.oneshot",2);
    check(inserted.ok && commitBuiltinInsert(store,inserted).ok,"the browser inserts OneShot on a MIDI track");
    check(db.execAndGet("SELECT subtype FROM plugin_refs WHERE uid='org.adidaw.builtin.oneshot'").getString()=="instrument",
          "registered with subtype instrument");
    // A 1 kHz sine at 0.5, 1 s, stereo.
    const auto file=project.temporary.path()/"tone.wav";
    {
        std::vector<float> tone(96000);
        for(std::size_t i=0;i<48000;++i)tone[2*i]=tone[2*i+1]=static_cast<float>(.5*std::sin(2*3.141592653589793*1000*static_cast<double>(i)/48000));
        audio::WavWriter writer(file,48000,2,audio::WavFormat::Float32);writer.write(tone.data(),48000);writer.close();
    }
    const auto assigned=prepareSampleAssignment(store,inserted.deviceId,1,file,48000,7);
    if(!assigned.ok)std::printf("assign: %s\n",assigned.error.c_str());
    check(assigned.ok && commitSampleAssignment(store,assigned).ok,"the sample is assigned to OneShot's slot as one undo step");
    // One note: C3 (60, OneShot's root) from the start, one quarter, full velocity.
    db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(5,2,'midi',0,23063040)");
    {
        StreamHeader header{static_cast<std::uint32_t>(FourCC::Notes),1,40,1,0};
        NoteRecord note{};note.start_ticks=0;note.dur_ticks=5765760;note.note_id=1;note.key=60;note.vel_on=127;
        note.vel_off=64;note.probability=10000;
        std::vector<std::uint8_t> bytes(sizeof header+sizeof note);
        std::memcpy(bytes.data(),&header,sizeof header);std::memcpy(bytes.data()+sizeof header,&note,sizeof note);
        SQLite::Statement statement(db,"INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(50,5,'notes',?)");
        statement.bind(1,bytes.data(),static_cast<int>(bytes.size()));statement.exec();
    }
    Session session;session.graph().setFadeFrames(0);
    const bool loaded=session.load(store,withBuiltinDevices(),{2,48000,64});
    if(!session.error().empty())std::printf("session: %s\n",session.error().c_str());
    check(loaded,"the project with OneShot loads in an ordinary Session");
    if(auto* live=session.instanceFor(inserted.deviceId)) {
        instrumentSustainWithAutomation(*live);
        instrumentMpeMasterControls(*live,file);
    }
    session.transport().play();
    std::array<std::array<float,64>,2> output{};float* out[]={output[0].data(),output[1].data()};
    double peak=0;int firstSound=-1;
    for(int block=0;block<200;++block) {
        (void)session.clips()->prime();AudioIo io;io.out=out;io.numOut=2;io.frames=64;session.process(io);
        for(int i=0;i<64;++i) {
            const double v=std::abs(static_cast<double>(output[0][static_cast<std::size_t>(i)]));
            if(v>1e-4 && firstSound<0)firstSound=block*64+i;
            peak=std::max(peak,v);
        }
    }
    std::printf("METRIC OneShot in a Session: first sound at frame %d, peak %.4f\n",firstSound,peak);
    // At full velocity, OneShot's default Volume (Live's -12 dB) on the 0.5 sine.
    check(firstSound>=0 && firstSound<256 && std::abs(peak-.5*std::pow(10.,-12./20))<2e-3,"the MIDI clip's note plays the sample through OneShot, at its default -12 dB");
#endif
    hybridSession();  // DEV-22
    samplerSession();  // DEV-21
}
void structuralExclusiveArm() {
    Project project;
    auto &store = *project.store;
    store.db().exec("INSERT INTO tracks(id,kind,name,record_armed) VALUES "
                    "(2,'midi','Keys',1),(3,'audio','Microphone',0),(4,'audio','Line Input',1),"
                    "(5,'audio','Guitar',1)");
    OpJournal journal(store);
    const auto arm = [&](std::int64_t id, bool armed) {
        OpRequest request;
        request.opType = "session.setTrackArm";
        request.payload = {{"id", id}, {"armed", armed}};
        return journal.commit(request).ok;
    };
    const auto arms = [&] {
        const auto view = SnapshotBuilder::fromStore(store);
        return std::array{view->findTrack(2)->recordArmed, view->findTrack(3)->recordArmed,
                          view->findTrack(4)->recordArmed, view->findTrack(5)->recordArmed};
    };
    const auto initialHead = journal.headSeq();
    check(arm(2, false) && arm(4, false), "manual disarming overrides saved authored arms");

    rows::PluginRef plugin;
    plugin.format = "clap";
    plugin.uid = "test.exclusive-instrument";
    plugin.name = "Instrument";
    plugin.subtype = "instrument";
    PluginInsertOptions options;
    options.exclusiveArm = true;
    const auto prepared = preparePluginInsert(store, plugin, 2, {}, options);
    check(prepared.ok && arm(3, true) && journal.headSeq() == initialHead && arms() == std::array{false, true, false, true},
          "manual Arm changes after first instrument preparation leave its structural edit valid");

    auto failed = prepared;
    OpRequest invalid;
    invalid.opType = "transport.setLoopRange";
    invalid.payload = {{"start", 1}, {"end", 1}};
    failed.requests.push_back(std::move(invalid));
    check(!commitBuiltinInsert(store, failed).ok && journal.headSeq() == initialHead &&
              arms() == std::array{false, true, false, true},
          "refusing the insertion also rolls back its Arm changes");
    check(commitBuiltinInsert(store, prepared).ok && arms() == std::array{true, false, false, false},
          "first instrument Exclusive Arm applies to effective Arm switches");

    History history(store);
    check(history.undo().ok && journal.headSeq() == initialHead && arms() == std::array{true, false, false, true},
          "undo restores authored arms and does not recreate cleared live overrides");
    check(arm(3, true) && history.redo().ok && arms() == std::array{true, true, false, false},
          "redo restores the insertion and leaves a newer manual Arm choice alone");
}
// Walk-A A7 (DF-W48): a built-in instrument loaded from the Browser (or the Mix View's menu, or a
// drop) goes where Live puts an instrument: onto a MIDI track only, in front of the audio effects,
// and in place of the track's instrument, each one undo step.
void builtinInstrumentPlacement() {
#if ADI_WITH_PD
    Project project;auto& store=*project.store;auto& db=store.db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(2,'midi','Keys'),(4,'audio','Voice')");
    const auto onAudio=prepareBuiltinInsert(store,"org.adidaw.builtin.oneshot",4);
    check(!onAudio.ok && onAudio.error.find("load it onto a MIDI track")!=std::string::npos &&
              db.execAndGet("SELECT count(*) FROM devices").getInt()==0,
          "OneShot is refused on an audio track, which it would silence, and says to use a MIDI track");
    const auto reverb=prepareBuiltinInsert(store,"org.adidaw.builtin.reverb",2);
    check(reverb.ok && commitBuiltinInsert(store,reverb).ok,"Reverb on the MIDI track first");
    const auto oneShot=prepareBuiltinInsert(store,"org.adidaw.builtin.oneshot",2);
    check(oneShot.ok && commitBuiltinInsert(store,oneShot).ok,"then OneShot, with nothing chosen in the strip");
    const auto at=[&db](std::int64_t id){
        SQLite::Statement q(db,"SELECT ord FROM devices WHERE id=?");q.bind(1,id);
        return q.executeStep()?q.getColumn(0).getInt64():std::int64_t{-1};
    };
    check(at(oneShot.deviceId)==0 && at(reverb.deviceId)==1,
          "the instrument goes in front of the audio effect, as a plug-in instrument does, not after it");
    const auto sampler=prepareBuiltinInsert(store,"org.adidaw.builtin.sampler",2);
    check(sampler.ok && commitBuiltinInsert(store,sampler).ok && at(oneShot.deviceId)==-1 &&
              at(sampler.deviceId)==0 && at(reverb.deviceId)==1 &&
              db.execAndGet("SELECT count(*) FROM devices").getInt()==2,
          "a second instrument replaces the first in its place instead of stacking after it");
    check(History(store).undo().ok && at(oneShot.deviceId)==0 && at(sampler.deviceId)==-1 && at(reverb.deviceId)==1,
          "one Undo brings the replaced instrument back where it was");
    const auto utility = prepareBuiltinInsert(store, "org.adidaw.builtin.utility", 2, oneShot.deviceId);
    check(utility.ok && commitBuiltinInsert(store, utility).ok && at(oneShot.deviceId) == 0 &&
              at(utility.deviceId) == 1 && at(reverb.deviceId) == 2,
          "SC-282: a built-in effect loaded at the selected instrument is placed after it");
    check(History(store).undo().ok && at(oneShot.deviceId) == 0 && at(reverb.deviceId) == 1 && at(utility.deviceId) == -1,
          "SC-282: one Undo restores the original effect order");
    rows::PluginRef pluginFx;
    pluginFx.format = "clap";
    pluginFx.uid = "test.locked.fx";
    pluginFx.name = "Locked FX";
    pluginFx.subtype = "effect";
    db.exec("UPDATE tracks SET locked=1 WHERE id=2");
    check(!prepareBuiltinInsert(store, "org.adidaw.builtin.sampler", 2).ok &&
              !prepareBuiltinInsert(store, "org.adidaw.builtin.utility", 2).ok &&
              !preparePluginInsert(store, pluginFx, 2).ok && at(oneShot.deviceId) == 0,
          "a locked track rejects built-in and plug-in device insertions");
    db.exec("UPDATE tracks SET locked=0 WHERE id=2;"
            "INSERT INTO tracks(id,kind,name,locked) VALUES(10,'group','Group',1);"
            "UPDATE tracks SET parent_id=10 WHERE id=2;");
    check(!prepareBuiltinInsert(store, "org.adidaw.builtin.utility", 2).ok &&
              !preparePluginInsert(store, pluginFx, 2).ok,
          "a locked enclosing group rejects built-in and plug-in device insertions");
    db.exec("UPDATE tracks SET parent_id=NULL,frozen=1 WHERE id=2; DELETE FROM tracks WHERE id=10;");
    check(!prepareBuiltinInsert(store, "org.adidaw.builtin.utility", 2).ok &&
              !preparePluginInsert(store, pluginFx, 2).ok,
          "a frozen track rejects device insertions during preparation");
    db.exec("UPDATE tracks SET frozen=0 WHERE id=2;");
#endif
}
#if ADI_WITH_PD
// Bypassing or releasing Shifter while pitch bend is held must center bend and reset router state.
void shifterMidiBypassReset() {
    auto shifter=load("org.adidaw.builtin.shifter");
    check(shifter && shifter->setParam("1",ParamValue::fromNormalized(1.0)) &&   // Ring mode (0 latency)
              shifter->setParam("30",ParamValue::fromNormalized(1.0)) &&          // Mix 100%
              shifter->setParam("31",ParamValue::fromNormalized(1.0)) &&          // MidiMode On
              shifter->setParam("33",ParamValue::fromNormalized(0.5)),            // BendRange 12 st
          "configure Shifter in Ring + MIDI mode for bypass reset check");
    if(!shifter)return;
    struct DcSource final : Node {
        void process(const NodeIo& io) noexcept override {
            for(std::int32_t c=0;c<io.channels;++c)
                if(io.out && io.out[c])std::fill_n(io.out[c]+io.blockOffset,io.frames,1.0f);
        }
    };
    DcSource source;
    DeviceNode node(*shifter);
    Graph graph;
    const auto srcId=graph.addNode(source);
    const auto id=graph.addNode(node);
    graph.connect(srcId,id);
    graph.setOutput(id);
    graph.prepare(48000,1024);
    std::vector<float> outL(1024,0.f),outR(1024,0.f);
    float* outs[]{outL.data(),outR.data()};
    const auto dft=[&](const std::vector<float>& buf,double hz) {
        double re=0,im=0;
        for(std::size_t i=0;i<buf.size();++i) {
            const double ang=2.0*3.14159265358979323846*hz*static_cast<double>(i)/48000.0;
            re+=buf[i]*std::cos(ang);im-=buf[i]*std::sin(ang);
        }
        return std::hypot(re,im)/static_cast<double>(buf.size());
    };
    const auto runTwo=[&]() {
        std::vector<float> captured;
        captured.reserve(2048);
        for(int b=0;b<2;++b) {
            AudioIo io;io.out=outs;io.numOut=2;io.frames=1024;
            graph.process(io);
            captured.insert(captured.end(),outL.begin(),outL.end());
        }
        return captured;
    };
    // Note A4 (69 = 440 Hz) + full bend (+2 st master -> +12 st BendRange => 880 Hz).
    graph.pushInputEvent(id,{0,EventType::NoteOn,0,69,1,0,1.0});
    graph.pushInputEvent(id,{0,EventType::NoteExpression,0,static_cast<std::uint16_t>(ExpressionDim::Pitch),0,0,2.0});
    const auto bent=runTwo();
    check(dft(bent,880.0)>dft(bent,440.0)*4.0,"Shifter Ring+MIDI bends A4 up an octave to 880 Hz");
    check(node.needsBypassTransition(0),"Shifter schedules a reset while the wheel is bent");
    // Bypass while wheel returns to center and key releases.
    node.setBypassed(true);
    graph.pushInputEvent(id,{0,EventType::NoteExpression,0,static_cast<std::uint16_t>(ExpressionDim::Pitch),0,0,0.0});
    graph.pushInputEvent(id,{0,EventType::NoteOff,0,69,1,0,0.0});
    AudioIo io;io.out=outs;io.numOut=2;io.frames=1024;
    allocations.store(0,std::memory_order_relaxed);counting=true;
    {audio::CallbackScope callback;graph.process(io);}
    counting=false;
    check(allocations.load(std::memory_order_relaxed)==0,"Shifter bypass does not allocate");
    check(!node.needsBypassTransition(0),"Shifter bypass transition resets non-typed MIDI once and allows suspension");
    node.setBypassed(false);
    const auto afterBypass=runTwo();
    check(dft(afterBypass,440.0)>dft(afterBypass,880.0)*4.0,
          "un-bypassing Shifter centers pitch bend back to 440 Hz instead of sticking at 880 Hz");
    // Also verify release() -> same-rate prepare() centers pitch bend.
    graph.pushInputEvent(id,{0,EventType::NoteExpression,0,static_cast<std::uint16_t>(ExpressionDim::Pitch),0,0,2.0});
    const auto beforeRelease=runTwo();
    check(dft(beforeRelease,880.0)>dft(beforeRelease,440.0)*4.0,"Shifter is bent again before release");
    shifter->release();
    shifter->prepare(48000,1024);
    const auto afterRelease=runTwo();
    check(dft(afterRelease,440.0)>dft(afterRelease,880.0)*4.0,
          "Shifter release followed by same-rate prepare centers pitch bend");
    // A format change without an intervening release() must also center pitch bend.
    graph.pushInputEvent(id,{0,EventType::NoteExpression,0,static_cast<std::uint16_t>(ExpressionDim::Pitch),0,0,2.0});
    const auto beforeFormat=runTwo();
    check(dft(beforeFormat,880.0)>dft(beforeFormat,440.0)*4.0,"Shifter is bent again before format change");
    shifter->prepare(48000,1024);
    const auto unchanged=runTwo();
    check(dft(unchanged,880.0)>dft(unchanged,440.0)*4.0,"Repeated prepare in the same format preserves bend");
    shifter->prepare(96000,1024);
    shifter->prepare(48000,1024);
    const auto afterFormat=runTwo();
    check(dft(afterFormat,440.0)>dft(afterFormat,880.0)*4.0,
          "Shifter format-change prepare without release centers pitch bend");
    graph.pushInputEvent(id,{0,EventType::NoteExpression,0,static_cast<std::uint16_t>(ExpressionDim::Pitch),0,0,2.0});
    const auto beforeResize=runTwo();
    check(dft(beforeResize,880.0)>dft(beforeResize,440.0)*4.0,"Shifter is bent before buffer resize");
    shifter->prepare(48000,2048);
    const auto afterResize=runTwo();
    check(dft(afterResize,440.0)>dft(afterResize,880.0)*4.0,"Buffer-only prepare centers pitch bend");
}
// Loading a linked Delay or Echo state onto an already-prepared device must
// keep Left as leader even when Link and Left are unchanged and only Right differs.
void linkedDelayAndEchoLoadState() {
    TransportInfo transport;
    transport.bpm = 120.0;
    transport.playing = true;
    const auto renderImpulse = [&](DeviceInstance& device, std::size_t frames, bool checkAllocs,
                                   const Event* firstEvent = nullptr) {
        std::vector<float> inL(frames, 0.0f), inR(frames, 0.0f), outL(frames, 0.0f), outR(frames, 0.0f);
        inL[0] = 1.0f;
        inR[0] = 1.0f;
        for (std::size_t pos = 0; pos < frames; pos += 64) {
            const float* inPtrs[2]{inL.data() + pos, inR.data() + pos};
            float* outPtrs[2]{outL.data() + pos, outR.data() + pos};
            NodeIo io;
            io.in = inPtrs;
            io.out = outPtrs;
            io.channels = 2;
            io.frames = 64;
            io.transport = &transport;
            if (pos == 0 && firstEvent) io.events = EventSpan{firstEvent, 1};
            if (pos == 0 && checkAllocs) {
                allocations.store(0, std::memory_order_relaxed);
                counting = true;
                {
                    audio::CallbackScope callback;
                    device.process(io);
                }
                counting = false;
                check(allocations.load(std::memory_order_relaxed) == 0,
                      "applying a recalled Delay/Echo state allocates nothing");
            } else {
                device.process(io);
            }
        }
        return std::pair{std::move(outL), std::move(outR)};
    };
    const auto renderSilence = [&](DeviceInstance& device, std::size_t frames, bool checkAllocs = false) {
        std::array<float, 64> zero{}, outL{}, outR{};
        const float* inPtrs[2]{zero.data(), zero.data()};
        float* outPtrs[2]{outL.data(), outR.data()};
        for (std::size_t pos = 0; pos < frames; pos += 64) {
            NodeIo io;
            io.in = inPtrs;
            io.out = outPtrs;
            io.channels = 2;
            io.frames = 64;
            io.transport = &transport;
            if (pos == 0 && checkAllocs) {
                allocations.store(0, std::memory_order_relaxed);
                counting = true;
                {
                    audio::CallbackScope callback;
                    device.process(io);
                }
                counting = false;
                check(allocations.load(std::memory_order_relaxed) == 0,
                      "applying a recalled Echo state allocates nothing");
            } else {
                device.process(io);
            }
        }
    };

    {
        auto configureDelay = [](DeviceInstance& d) {
            return d.setParam("3", ParamValue::fromNormalized(1.0)) &&
                   d.setParam("4", ParamValue::fromNormalized(1.0)) &&
                   d.setParam("5", ParamValue::withReal(2.0 / 15.0, 3.0)) &&
                   d.setParam("6", ParamValue::withReal(3.0 / 15.0, 4.0)) &&
                   d.setParam("9", ParamValue::fromNormalized(1.0)) &&
                   d.setParam("10", ParamValue::fromNormalized(0.0)) &&
                   d.setParam("12", ParamValue::fromNormalized(0.0)) &&
                   d.setParam("23", ParamValue::fromNormalized(1.0)) &&
                   d.setParam("25", ParamValue::fromNormalized(1.0)) &&
                   d.setParam("27", ParamValue::fromNormalized(0.0));
        };
        auto delay = load("org.adidaw.builtin.delay");
        auto source = load("org.adidaw.builtin.delay");
        check(configureDelay(*delay) && configureDelay(*source), "configure Delay for live linked loadState");
        check(source->setParam("9", ParamValue::fromNormalized(0.0)) &&
                  source->setParam("6", ParamValue::withReal(7.0 / 15.0, 8.0)) &&
                  source->setParam("9", ParamValue::fromNormalized(1.0)),
              "build linked Delay preset with hidden RightNotes = 8/16");
        const auto linkedPreset = source->saveState("state");

        delay->prepare(48000, 64);
        renderSilence(*delay, 64);
        check(delay->loadState("state", linkedPreset), "load linked Delay preset onto live prepared instance");
        auto result = renderImpulse(*delay, 50048, true);
        check(result.first[18000] == 1.0f && result.second[18000] == 1.0f &&
                  result.first[48000] == 0.0f && result.second[48000] == 0.0f,
              "live Delay loadState with Link on plays LeftNotes (3/16), not hidden RightNotes (8/16)");

        check(delay->setParam("9", ParamValue::fromNormalized(0.0)), "unlink Delay after linked loadState");
        result = renderImpulse(*delay, 50048, false);
        check(result.first[18000] == 1.0f && result.second[48000] == 1.0f,
              "unlinking Delay after live loadState reveals the stored RightNotes (8/16)");

        check(delay->setParam("9", ParamValue::fromNormalized(1.0)), "re-link Delay");
        renderSilence(*delay, 64);
        check(delay->setParam("6", ParamValue::withReal(5.0 / 15.0, 6.0)),
              "live RightNotes edit while linked leads both channels");
        const auto sameTargetsState = delay->saveState("state");
        result = renderImpulse(*delay, 50048, false);
        check(result.first[36000] == 1.0f && result.second[36000] == 1.0f,
              "live linked RightNotes edit plays 6/16 before state recall");
        check(delay->loadState("state", sameTargetsState),
              "recall linked Delay state whose stored targets already match");
        result = renderImpulse(*delay, 50048, false);
        check(result.first[18000] == 1.0f && result.second[18000] == 1.0f && result.first[36000] == 0.0f,
              "recalling linked Delay state restores LeftNotes (3/16) as leader even when no target changes");

        Event lane{};
        lane.frame = 0;
        lane.type = EventType::ParamValue;
        lane.paramId = 5;
        lane.value = 1.0 / 15.0;
        result = renderImpulse(*delay, 50048, false, &lane);
        check(result.first[12000] == 1.0f && result.second[12000] == 1.0f,
              "Delay LeftNotes automation lane moves linked delay to 2/16");
        check(delay->loadState("state", linkedPreset),
              "load linked Delay preset leaving LeftNotes and Link unchanged");
        result = renderImpulse(*delay, 50048, false);
        check(result.first[12000] == 1.0f && result.second[12000] == 1.0f &&
                  result.first[18000] == 0.0f && result.first[48000] == 0.0f,
              "linked Delay loadState preserves an active LeftNotes lane without flipping to RightNotes");
    }

    {
        auto echo = load("org.adidaw.builtin.echo");
        auto source = load("org.adidaw.builtin.echo");
        const auto ms20 = echo->paramValueFromText("2", "20 ms").normalized;
        const auto ms60 = echo->paramValueFromText("3", "60 ms").normalized;
        check(ms20.has_value() && ms60.has_value(), "Echo parses 20 ms and 60 ms");
        if (ms20 && ms60) {
            auto configureEcho = [&](DeviceInstance& e) {
                return e.setParam("2", ParamValue::fromNormalized(*ms20)) &&
                       e.setParam("3", ParamValue::fromNormalized(*ms20)) &&
                       e.setParam("4", ParamValue::fromNormalized(0.0)) &&
                       e.setParam("5", ParamValue::fromNormalized(0.0)) &&
                       e.setParam("10", ParamValue::fromNormalized(1.0)) &&
                       e.setParam("15", ParamValue::fromNormalized(0.0)) &&
                       e.setParam("43", ParamValue::fromNormalized(0.0)) &&
                       e.setParam("49", ParamValue::fromNormalized(1.0));
            };
            check(configureEcho(*echo) && configureEcho(*source), "configure Echo for live linked loadState");
            check(source->setParam("10", ParamValue::fromNormalized(0.0)) &&
                      source->setParam("3", ParamValue::fromNormalized(*ms60)) &&
                      source->setParam("10", ParamValue::fromNormalized(1.0)),
                  "build linked Echo preset with hidden TimeR = 60 ms");
            const auto linkedPreset = source->saveState("state");

            echo->prepare(48000, 64);
            renderSilence(*echo, 64);
            check(echo->loadState("state", linkedPreset), "load linked Echo preset onto live prepared instance");
            renderSilence(*echo, 1024, true);
            auto result = renderImpulse(*echo, 4096, false);
            check(std::abs(result.first[960] - 1.0f) < 1e-3f && std::abs(result.second[960] - 1.0f) < 1e-3f &&
                      std::abs(result.first[2880]) < 1e-3f && std::abs(result.second[2880]) < 1e-3f,
                  "live Echo loadState with Link on keeps TimeL (20 ms), not hidden TimeR (60 ms)");

            check(echo->setParam("10", ParamValue::fromNormalized(0.0)), "unlink Echo after linked loadState");
            renderSilence(*echo, 1024);
            result = renderImpulse(*echo, 4096, false);
            check(std::abs(result.first[960] - 1.0f) < 1e-3f && std::abs(result.second[2880] - 1.0f) < 1e-3f,
                  "unlinking Echo after live loadState reveals the stored TimeR (60 ms)");

            check(echo->setParam("10", ParamValue::fromNormalized(1.0)), "re-link Echo");
            renderSilence(*echo, 1024);
            check(echo->setParam("3", ParamValue::fromNormalized(*ms20)) &&
                      echo->setParam("3", ParamValue::fromNormalized(*ms60)),
                  "live TimeR edit while linked leads both Echo channels");
            renderSilence(*echo, 1024);
            result = renderImpulse(*echo, 4096, false);
            check(std::abs(result.first[2880] - 1.0f) < 1e-3f && std::abs(result.second[2880] - 1.0f) < 1e-3f,
                  "live linked Echo TimeR edit plays 60 ms before state recall");
            check(echo->loadState("state", linkedPreset),
                  "recall linked Echo state whose stored targets already match");
            renderSilence(*echo, 1024);
            result = renderImpulse(*echo, 4096, false);
            check(std::abs(result.first[960] - 1.0f) < 1e-3f && std::abs(result.second[960] - 1.0f) < 1e-3f &&
                      std::abs(result.first[2880]) < 1e-3f,
                  "recalling linked Echo state restores TimeL (20 ms) as leader even when no target changes");
        }
    }
}
// A song or preset from a stranger can nest a device's state without end; the reader refuses it as damaged.
void deeplyNestedState() {
    for(const std::uint8_t opener:{std::uint8_t{0x81},std::uint8_t{0x9F},std::uint8_t{0x5F},std::uint8_t{0x7F}}) {
        std::vector<std::uint8_t> state(400000,opener);
        for(const auto* uid:{"org.adidaw.builtin.utility","org.adidaw.builtin.oneshot","org.adidaw.builtin.sampler"}) {
            auto instance=load(uid);
            check(instance!=nullptr && !instance->loadState("state",state) && !instance->loadState("sample:1",state) &&
                      !instance->loadState("component",state),"state nested without end is refused like damaged state");
        }
    }
}
#endif
int main(){try{
#if ADI_WITH_PD
    deeplyNestedState();
    shifterMidiBypassReset();
    linkedDelayAndEchoLoadState();
#endif
    catalogueAndHost();paramsAndState();utilityVersions();lowHighMarker();parameterMarkers();unusedUtilityReference();insertionAndHistory();thirdPartyPlacement();hotSwapPlacement();moveDeviceRange();playingSession();instrumentSession();duplicatePrepareKeepsBuiltinState();structuralExclusiveArm();builtinInstrumentPlacement();}catch(const std::exception& exception){counting=false;check(false,exception.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
