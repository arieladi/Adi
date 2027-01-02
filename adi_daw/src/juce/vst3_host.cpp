// SPDX-License-Identifier: GPL-3.0-or-later
//
// See vst3_host.hpp, in particular for what JUCE's host path cannot carry.

#include "juce/vst3_host.hpp"
#include "juce/hosted_pair.hpp"
#include <charconv>
#include <string_view>
#include "juce/vst3_scan_host.hpp"
#include "adi/engine/graph.hpp"
#include "adi/scan_batch.hpp"

#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstphysicalui.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>

namespace adi::device {

struct Vst3Device::HostMutationScope {
    inline static thread_local std::array<const Vst3Device*,8> stack{};
    inline static thread_local std::size_t depth=0;
    Vst3Device& owner;
    bool admitted=false;
    explicit HostMutationScope(Vst3Device& value) noexcept : owner(value) {
        if(depth==stack.size()){owner.reportCaptureFault();return;}
        stack[depth++]=&owner;owner.hostMutations_.fetch_add(1,std::memory_order_release);admitted=true;
    }
    ~HostMutationScope() {
        if(!admitted)return;
        stack[--depth]=nullptr;owner.hostMutations_.fetch_sub(1,std::memory_order_release);
    }
};
bool Vst3Device::hostMutationOnCurrentThread() const noexcept {
    for(const auto* owner:HostMutationScope::stack)if(owner==this)return true;
    return false;
}

namespace {

/// VST3 identifies a parameter by a 32-bit `ParamID`, and `plugin_params`
/// stores TEXT. The conversion is fixed-width hex so it sorts stably and can
/// never collide with a CLAP or Pd symbol, which are the other things that end
/// up in that column.
std::string paramIdToText(juce::AudioProcessorParameter* p) {
    if (auto* withId = dynamic_cast<juce::HostedAudioProcessorParameter*>(p))
        return withId->getParameterID().toStdString();
    // No hosted id: fall back to the index, tagged so it is obviously an
    // index rather than a plugin-supplied symbol. A project saved against
    // such a plugin is index-bound, which SPEC 6.3.3 warns about.
    char buf[24];
    std::snprintf(buf, sizeof buf, "idx:%d", p != nullptr ? p->getParameterIndex() : -1);
    return buf;
}

}  // namespace

// ---------------------------------------------------------------------------
// Vst3Host
// ---------------------------------------------------------------------------

Vst3Host::Vst3Host() {
    // NOT addDefaultFormats(). That adds every format JUCE was compiled with,
    // which is how an AU host appears on a Mac without anyone deciding to add
    // one. ADR-0041 says VST3 and nothing else, and the one-line difference
    // between these two calls is the whole enforcement.
    formats_.addFormat(std::make_unique<juce::VST3PluginFormat>());
}

std::vector<std::string> Vst3Host::formatNames() const {
    std::vector<std::string> out;
    for (int i = 0; i < formats_.getNumFormats(); ++i)
        out.push_back(formats_.getFormat(i)->getName().toStdString());
    return out;
}

juce::FileSearchPath Vst3Host::defaultSearchPaths() const {
    juce::VST3PluginFormat fmt;
    return fmt.getDefaultLocationsToSearch();
}

namespace {
scan::Report scanVst3Files(const std::vector<juce::String>& files,juce::KnownPluginList& into,
                           const scan::Config& config) {
    scan::Report report;
    if(audio::onAudioThread){report.complete=false;return report;}
    std::vector<juce::PluginDescription> found;
    const auto probe = [&](scan::Scanner& scanner, std::size_t index) {
        std::vector<juce::PluginDescription> descriptions;
        auto result = scanVst3File(scanner, files[index], descriptions);
        // The validated descriptions already carry the VST3 metadata.
        result.plugins.clear();
        return std::pair(std::move(result), std::move(descriptions));
    };
    const auto accept = [&](std::size_t index, auto row) {
        auto& [result, descriptions] = row;
        const auto bytes = files[index].toStdString();
        if(result.state!=scan::State::Ready) {
            report.failures.push_back({result.path.empty()?bytes:result.path,result.error,result.state});
            if(scan::stopsDiscovery(result.state)) {
                report.cancelled=result.state==scan::State::Cancelled;
                return false;
            }
            return true;
        }
        if(descriptions.size()>scan::kMaximumPlugins-found.size()) {
            report.failures.push_back({bytes,"VST3 catalogue descriptor bound",scan::State::Invalid});
            return false;
        }
        for(auto& description:descriptions)found.push_back(std::move(description));
        return true;
    };
    std::string error;
    auto openFailure=scan::State::Unavailable;
    const auto stem = [&](std::size_t index) { return juce::File(files[index]).getFileNameWithoutExtension().toStdString(); };
    report.complete = scan::detail::visitProbes(files.size(), config, probe, accept, error, &openFailure, stem);
    if (!report.complete) {
        if (!error.empty()) report.failures.push_back({"", std::move(error), openFailure});
        return report;
    }
    into.clear();for(const auto& description:found)into.addType(description);return report;
}
} // namespace

scan::Report Vst3Host::scan(const juce::FileSearchPath& paths,juce::KnownPluginList& into,
                            const scan::Config& config) {
    if(audio::onAudioThread){scan::Report report;report.complete=false;return report;}
    std::vector<std::string> roots;
    for (int i = 0; i < paths.getNumPaths(); ++i)
        roots.push_back(paths[i].getFullPathName().toStdString());
    std::vector<scan::Failure> unreadable;
    const auto candidates = scan::findCandidates(roots, ".vst3", &unreadable);
    std::vector<juce::String> files;
    files.reserve(candidates.size());
    for (const auto& candidate : candidates)
        files.push_back(juce::String::fromUTF8(candidate.c_str()));
    auto report = scanVst3Files(files,into,config);
    report.failures.insert(report.failures.end(), std::make_move_iterator(unreadable.begin()),
                          std::make_move_iterator(unreadable.end()));
    return report;
}
scan::Report Vst3Host::scanFile(const juce::String& file,juce::KnownPluginList& into,
                                const scan::Config& config) {
    if(audio::onAudioThread){scan::Report report;report.complete=false;return report;}
    return scanVst3Files({file},into,config);
}

std::unique_ptr<juce::AudioPluginInstance> Vst3Host::instantiate(
    const juce::PluginDescription& desc, double sampleRate, int blockSize,
    std::string& error) {
    juce::String err;
    auto inst = formats_.createPluginInstance(desc, sampleRate, blockSize, err);
    if (inst == nullptr) error = err.toStdString();
    return inst;
}

bool mapDeclaredMidiControllers(const std::vector<ParamDescriptor>& params, engine::ExpressionCaps& caps) {
    constexpr std::string_view prefix = "MIDI CC ";
    bool found = false;
    for (const auto& p : params) {
        if (p.name.size() <= prefix.size() || p.name.compare(0, prefix.size(), prefix) != 0) continue;
        // "<channel>|<controller>", both decimal, and the id a VST3 ParamID in decimal.
        const char* first = p.name.data() + prefix.size();
        const char* last = p.name.data() + p.name.size();
        unsigned channel = 0, controller = 0;
        auto [bar, e1] = std::from_chars(first, last, channel);
        if (e1 != std::errc{} || bar == last || *bar != '|') continue;
        auto [end, e2] = std::from_chars(bar + 1, last, controller);
        if (e2 != std::errc{} || end != last || channel > 15) continue;
        std::uint32_t id = 0;
        auto [idEnd, e3] = std::from_chars(p.id.data(), p.id.data() + p.id.size(), id);
        if (e3 != std::errc{} || idEnd != p.id.data() + p.id.size() || p.id.empty()) continue;
        std::uint32_t* slot = nullptr;
        if (controller < 128) slot = &caps.controllerParam[channel][controller];
        else if (controller == engine::kCtrlAfterTouch) slot = &caps.pressureParam[channel];
        else if (controller == engine::kCtrlPitchBend) slot = &caps.bendParam[channel];
        else if (controller == engine::kCtrlProgramChange) slot = &caps.programParam[channel];
        if (slot == nullptr || *slot != engine::kNoParam) continue;
        *slot = id;
        if (controller == engine::kCtrlTimbre && caps.timbreParam[channel] == engine::kNoParam)
            caps.timbreParam[channel] = id;
        if (channel == 0 && controller == 101 && caps.rpnParam[0] == engine::kNoParam) caps.rpnParam[0] = id;
        if (channel == 0 && controller == 100 && caps.rpnParam[1] == engine::kNoParam) caps.rpnParam[1] = id;
        if (channel == 0 && controller == 6 && caps.rpnParam[2] == engine::kNoParam) caps.rpnParam[2] = id;
        found = true;
    }
    return found;
}

DeviceIdentity identityOf(const juce::PluginDescription& desc) {
    DeviceIdentity id;
    // Lower-case, matching plugin_refs.format's admitted spellings.
    id.format  = desc.pluginFormatName.toLowerCase().toStdString();
    if (id.format.empty()) id.format = "vst3";
    id.uid     = desc.createIdentifierString().toStdString();
    id.name    = desc.name.toStdString();
    id.vendor  = desc.manufacturerName.toStdString();
    id.version = desc.version.toStdString();
    return id;
}

std::unique_ptr<DeviceInstance> Vst3Host::makeDevice(const juce::PluginDescription& desc,
                                                     double sampleRate, int blockSize,
                                                     std::string& error) {
    return makeDevice(desc, desc, sampleRate, blockSize, error);
}

std::unique_ptr<DeviceInstance> Vst3Host::makeDevice(const juce::PluginDescription& desc,
                                                     const juce::PluginDescription& module,
                                                     double sampleRate, int blockSize,
                                                     std::string& error, std::string_view stableClassId) {
    DeviceIdentity id = identityOf(desc);
    if (!stableClassId.empty()) id.uid = stableClassId;
    auto inst = instantiate(module, sampleRate, blockSize, error);
    if (inst == nullptr) {
        // ADR-0011 / SPEC 7.1. Not nullptr, not an exception, not a skip: the
        // device stays in the chain as a bypassed placeholder carrying the
        // identity, so the signal path is unchanged and the user is told what
        // is missing rather than that "a plugin" is.
        return std::make_unique<MissingDevice>(id);
    }
    return std::make_unique<Vst3Device>(std::move(inst), id);
}

// ---------------------------------------------------------------------------
// Vst3Device
// ---------------------------------------------------------------------------

namespace {

/// Everything `engine::resolveRoute` needs, asked of the plugin's EDIT
/// CONTROLLER on the message thread (ADR-0097).
///
/// JUCE keeps its controller private and publishes only `IComponent`, so the
/// controller is reachable here only when the component IS the controller --
/// a single-component plugin. For a plugin with a separate controller class,
/// which includes every JUCE-built plugin, this returns `controllerReachable
/// = false` and the route is the user's to choose.
///
/// Every interface obtained through queryInterface is released before
/// returning: each one carries a reference, and a probe that leaked them would
/// keep a plugin's controller alive after the plugin was deleted.
engine::ExpressionCaps probeExpressionCaps(juce::AudioPluginInstance& inst, std::int32_t& programSteps) {
    namespace SV = Steinberg::Vst;
    engine::ExpressionCaps caps;

    const auto* client = inst.getVST3Client();
    if (client == nullptr) return caps;
    auto* comp = client->getIComponentPtr();
    if (comp == nullptr) return caps;

    void* raw = nullptr;
    if (comp->queryInterface(SV::IEditController::iid, &raw) != Steinberg::kResultOk ||
        raw == nullptr)
        return caps;
    auto* ec = static_cast<SV::IEditController*>(raw);
    caps.controllerReachable = true;

    // SC-56. Controller 130 is a legacy output code outside IMidiMapping's
    // range. Like the host's program chooser, use the first published
    // program parameter. Its last index need not be 127.
    const auto count = ec->getParameterCount();
    for (Steinberg::int32 index = 0; index < count; ++index) {
        SV::ParameterInfo info{};
        if (ec->getParameterInfo(index, info) == Steinberg::kResultOk &&
            (info.flags & SV::ParameterInfo::kIsProgramChange) != 0 && info.stepCount > 0) {
            caps.programParam[0] = info.id;
            programSteps = info.stepCount;
            break;
        }
    }

    raw = nullptr;
    if (ec->queryInterface(SV::INoteExpressionController::iid, &raw) == Steinberg::kResultOk &&
        raw != nullptr) {
        auto* nec = static_cast<SV::INoteExpressionController*>(raw);
        const Steinberg::int32 n = nec->getNoteExpressionCount(0, 0);
        for (Steinberg::int32 i = 0; i < n; ++i) {
            SV::NoteExpressionTypeInfo info{};
            if (nec->getNoteExpressionInfo(0, 0, i, info) == Steinberg::kResultOk &&
                info.typeId == SV::kTuningTypeID)
                caps.noteExpression = true;
        }
        nec->release();
    }

    // VST3's own bridge for MPE controllers: the plugin names the type it
    // wants for X, Y and pressure.
    raw = nullptr;
    if (ec->queryInterface(SV::INoteExpressionPhysicalUIMapping::iid, &raw) ==
            Steinberg::kResultOk && raw != nullptr) {
        auto* pui = static_cast<SV::INoteExpressionPhysicalUIMapping*>(raw);
        SV::PhysicalUIMap map[3] = {{SV::kPUIXMovement, SV::kInvalidTypeID},
                                    {SV::kPUIYMovement, SV::kInvalidTypeID},
                                    {SV::kPUIPressure, SV::kInvalidTypeID}};
        SV::PhysicalUIMapList list{3, map};
        if (pui->getPhysicalUIMapping(0, 0, list) == Steinberg::kResultOk) {
            if (map[0].noteExpressionTypeID != SV::kInvalidTypeID) {
                caps.pitchType = map[0].noteExpressionTypeID;
                caps.noteExpression = true;
            }
            if (map[1].noteExpressionTypeID != SV::kInvalidTypeID)
                caps.timbreType = map[1].noteExpressionTypeID;
            if (map[2].noteExpressionTypeID != SV::kInvalidTypeID)
                caps.pressureType = map[2].noteExpressionTypeID;
        }
        pui->release();
    }

    raw = nullptr;
    if (ec->queryInterface(SV::IMidiMapping::iid, &raw) == Steinberg::kResultOk &&
        raw != nullptr) {
        auto* mm = static_cast<SV::IMidiMapping*>(raw);
        auto mapped = [mm](Steinberg::int16 ch, SV::CtrlNumber ctrl) {
            SV::ParamID id = SV::kNoParamId;
            return mm->getMidiControllerAssignment(0, ch, ctrl, id) == Steinberg::kResultTrue
                       ? static_cast<std::uint32_t>(id) : engine::kNoParam;
        };
        for (Steinberg::int16 ch = 0; ch < 16; ++ch) {
            const auto c = static_cast<std::size_t>(ch);
            for (int cc = 0; cc < 128; ++cc)
                caps.controllerParam[c][static_cast<std::size_t>(cc)] =
                    mapped(ch, static_cast<SV::CtrlNumber>(cc));
            caps.bendParam[c]     = mapped(ch, SV::kPitchBend);
            caps.pressureParam[c] = mapped(ch, SV::kAfterTouch);
            caps.timbreParam[c]   = mapped(ch, static_cast<SV::CtrlNumber>(engine::kCtrlTimbre));
        }
        caps.rpnParam[0] = mapped(0, 101);
        caps.rpnParam[1] = mapped(0, 100);
        caps.rpnParam[2] = mapped(0, 6);
        mm->release();
    }

    ec->release();
    return caps;
}

}  // namespace

Vst3Device::Vst3Device(std::unique_ptr<juce::AudioPluginInstance> inst, DeviceIdentity id)
    : inst_(std::move(inst)), id_(std::move(id)) {
    if (inst_ != nullptr) {
        inst_->addListener(this);
        // Here and only here: the description allocates, and eventFlow() is
        // on the audio thread (ADR-0091).
        instrument_ = inst_->getPluginDescription().isInstrument;
        if (const auto* client = inst_->getVST3Client())
            if (auto* component = client->getIComponentPtr())
                acceptsMpeOutput_ = component->getBusCount(SV::kEvent, SV::kInput) > 0;
        readParameters();
        // ADR-0097: once, here, on the message thread -- IMidiMapping and the
        // note-expression interfaces belong to the controller, which is not
        // called from the audio thread.
        caps_ = probeExpressionCaps(*inst_, programSteps_);
        // SC-312: a controller the host cannot reach still declares its MIDI map as parameters (every
        // JUCE-built plug-in): read it there, so the sustain pedal, the mod wheel and the pitch wheel
        // reach the plug-in rather than being dropped.
        if (!caps_.controllerReachable) (void)mapDeclaredMidiControllers(params_, caps_);
        // ADR-0207 d2: what the graph asks, before it prepares. Here, because
        // it asks the processor, and that is a message-thread question.
        canDouble_ = inst_->supportsDoublePrecisionProcessing();
        readInputBusRoles();
        if(keyInputBus_>=0)if(auto* bus=inst_->getBus(true,keyInputBus_))
            defaultKeyEnabled_=bus->isEnabled();
    }
    // The graph asks before it prepares this device, so the tail is read now,
    // at the rate the instance was created at (0 with no instance, as before).
    tail_.store(readTail(), std::memory_order_release);
    router_.configure(engine::resolveRoute(engine::RouteChoice::Auto, caps_), caps_);
    routeInUse_.store(static_cast<std::uint8_t>(router_.current()), std::memory_order_release);
}

std::optional<engine::MpeOutputZone> Vst3Device::mpeOutputZone() const noexcept {
    if (!acceptsMpeOutput_) return std::nullopt;
    return engine::MpeOutputZone::fromPacked(requestedMpeZone_.load(std::memory_order_acquire));
}

bool Vst3Device::setMpeOutputZone(engine::MpeOutputZone zone) noexcept {
    if (!acceptsMpeOutput_ || !zone.valid()) return false;
    requestedMpeZone_.store(zone.packed(), std::memory_order_release);
    return true;
}

void Vst3Device::readInputBusRoles() {
    mainInputBus_=inst_ && inst_->getBusCount(true)>0?0:-1;
    keyInputBus_=inst_ && inst_->getBusCount(true)>1?1:-1;
    keyChannels_=0;
    if(!inst_)return;
    if(const auto* client=inst_->getVST3Client())if(auto* component=client->getIComponentPtr()) {
        mainInputBus_=-1;keyInputBus_=-1;
        for(int i=0;i<inst_->getBusCount(true);++i) {
            Steinberg::Vst::BusInfo info{};
            if(component->getBusInfo(Steinberg::Vst::kAudio,Steinberg::Vst::kInput,i,info)!=Steinberg::kResultOk)continue;
            if(info.busType==Steinberg::Vst::kMain && mainInputBus_<0)mainInputBus_=i;
            if(info.busType==Steinberg::Vst::kAux && keyInputBus_<0)keyInputBus_=i;
        }
    }
    if(keyInputBus_>=0)if(auto* bus=inst_->getBus(true,keyInputBus_)) {
        const auto width=bus->getLastEnabledLayout().size();
        if(width>0 && width<=64)keyChannels_=width;
    }
}
std::vector<DeviceInstance::OutputPort> Vst3Device::additionalOutputs() const {
    std::vector<OutputPort> result;
    if (instrument_ && inst_)
        for (int i = 1; i < inst_->getBusCount(false); ++i)
            if (const auto* bus = inst_->getBus(false, i))
                result.push_back({static_cast<std::uint32_t>(i), bus->getName().toStdString()});
    return result;
}

void Vst3Device::configureOutputs(std::span<const std::uint32_t> ports) {
    const auto previous = requestedOutputs_;
    requestedOutputs_ = 0;
    if (instrument_)
        for (auto port : ports)
            if (port > 0 && port < 64) requestedOutputs_ |= std::uint64_t{1} << port;
    if (requestedOutputs_ != previous) ++outputRevision_;
}

void Vst3Device::prepareAudioBuses() {
    inputLayout_.clear();outputLayout_.clear();
    const auto layout=[&](bool input,std::vector<PreparedBus>& buses) {
        int channels=0;const auto count=inst_->getBusCount(input);
        if(count>64)throw std::runtime_error("VST3 declares too many audio buses");
        for(int b=0;b<count;++b) {
            const auto* bus=inst_->getBus(input,b);
            const auto width=bus && bus->isEnabled()?bus->getNumberOfChannels():0;
            if(width<0 || width>64 || channels>4096-width)throw std::runtime_error("VST3 declares an unsupported audio bus width");
            buses.push_back({width,channels});channels+=width;
        }
        return channels;
    };
    const int inputs=layout(true,inputLayout_),outputs=layout(false,outputLayout_);
    mainOutputChannels_=outputLayout_.empty()?0:outputLayout_.front().channels;
    const int flat=std::max({inputs,outputs,channels_,1});
    inputScratch_.setSize(std::max(inputs,1),maxFrames_,false,true,true);
    scratch_.setSize(flat,maxFrames_,false,true,true);
    if(double_) {
        inputScratch64_.setSize(std::max(inputs,1),maxFrames_,false,true,true);
        scratch64_.setSize(flat,maxFrames_,false,true,true);
    } else {inputScratch64_.setSize(0,0);scratch64_.setSize(0,0);}
    rawIn_.resize(static_cast<std::size_t>(inputs));rawOut_.resize(static_cast<std::size_t>(outputs));
    rawIn64_.resize(double_?static_cast<std::size_t>(inputs):0);
    rawOut64_.resize(double_?static_cast<std::size_t>(outputs):0);
    for(int c=0;c<inputs;++c) {
        rawIn_[static_cast<std::size_t>(c)]=inputScratch_.getWritePointer(c);
        if(double_)rawIn64_[static_cast<std::size_t>(c)]=inputScratch64_.getWritePointer(c);
    }
    for(int c=0;c<outputs;++c) {
        rawOut_[static_cast<std::size_t>(c)]=scratch_.getWritePointer(c);
        if(double_)rawOut64_[static_cast<std::size_t>(c)]=scratch64_.getWritePointer(c);
    }
    // Preserve the existing main in-place SDK fast path. Auxiliary inputs
    // need independent storage, but matching primary buses can still share
    // pointers so plug-ins need not introduce an extra internal audio copy.
    if(mainInputBus_>=0 && !outputLayout_.empty()) {
        const auto& main=inputLayout_[static_cast<std::size_t>(mainInputBus_)];
        const auto& output=outputLayout_.front();
        if(main.channels==output.channels)for(int c=0;c<main.channels;++c) {
            rawIn_[static_cast<std::size_t>(main.offset+c)]=rawOut_[static_cast<std::size_t>(output.offset+c)];
            if(double_)rawIn64_[static_cast<std::size_t>(main.offset+c)]=rawOut64_[static_cast<std::size_t>(output.offset+c)];
        }
    }
    const auto bind=[&](const auto& layouts,auto& buses,auto& narrow,auto& wide) {
        buses.assign(layouts.size(),Steinberg::Vst::AudioBusBuffers{});
        for(std::size_t i=0;i<layouts.size();++i) {
            auto& bus=buses[i];const auto& shape=layouts[i];bus.numChannels=shape.channels;
            if(double_)bus.channelBuffers64=shape.channels?wide.data()+shape.offset:nullptr;
            else bus.channelBuffers32=shape.channels?narrow.data()+shape.offset:nullptr;
        }
    };
    bind(inputLayout_,inputBuses_,rawIn_,rawIn64_);bind(outputLayout_,outputBuses_,rawOut_,rawOut64_);
}

Vst3Device::~Vst3Device() {
    if(auto editor=editor_.lock())editor->close();
    if (inst_ != nullptr) inst_->removeListener(this);
    // Ours, from `queryInterface`, and released before JUCE tears the
    // component down. It never was, so the plug-in outlived its host.
    if (processor_ != nullptr) processor_->release();
}

namespace {
class Vst3Editor final:public DeviceEditor {
public:
    Vst3Editor(juce::AudioPluginInstance& processor,juce::AudioProcessorEditor* editor)
        :processor_(&processor),editor_(editor) {}
    ~Vst3Editor()override{close();}
    EditorMode mode()const noexcept override{return EditorMode::Hosted;}
    bool valid()const noexcept override{return editor_!=nullptr;}
    bool visible()const noexcept override{return editor_ && editor_->isVisible();}
    EditorSize size()const noexcept override{return editor_?EditorSize{editor_->getWidth(),editor_->getHeight()}:EditorSize{};}
    bool resizable()const noexcept override{return editor_ && editor_->isResizable();}
    juce::Component* component()noexcept override{return editor_.get();}
    bool attach(const EditorParent&)override{return false;} // FloatingHost reparents the component
    bool show()override{if(!editor_)return false;editor_->setVisible(true);return true;}
    bool hide()override{if(!editor_)return false;editor_->setVisible(false);return true;}
    bool resize(EditorSize& requested)override {
        if(!resizable() || requested.width<=0 || requested.height<=0)return false;
        if(auto* constrainer=editor_->getConstrainer())
            constrainer->setBoundsForComponent(editor_.get(),editor_->getBounds().withSize(requested.width,requested.height),false,false,true,true);
        else editor_->setSize(requested.width,requested.height);
        requested=size();return true;
    }
    bool setScale(double)override{return false;} // JUCE's peer owns native DPI, never scale DSP/editor twice
    void close()override {
        if(!editor_)return;
        editor_->setVisible(false);
        processor_->editorBeingDeleted(editor_.get());
        editor_.reset();processor_=nullptr;
    }
private:
    juce::AudioPluginInstance* processor_;
    std::unique_ptr<juce::AudioProcessorEditor> editor_;
};
} // namespace

std::shared_ptr<DeviceEditor> Vst3Device::createEditor(EditorMode mode,std::string& error) {
    error.clear();
    if(mode!=EditorMode::Hosted){error="VST3 editors use the floating host's component mode";return {};}
    if(auto existing=editor_.lock();existing && existing->valid())return existing;
    if(!inst_ || !inst_->hasEditor()){error="This VST3 has no editor";return {};}
    auto* component=inst_->createEditorAndMakeActive();
    if(!component){error="VST3 refused to create its editor";return {};}
    if(component->getWidth()<=0 || component->getHeight()<=0) {
        inst_->editorBeingDeleted(component);
        delete component;
        error="VST3 editor did not supply a valid size";
        return {};
    }
    auto editor=std::make_shared<Vst3Editor>(*inst_,component);editor_=editor;return editor;
}

void Vst3Device::readParameters() {
    params_.clear();
    handles_.clear();
    juceToOurs_.clear();
    for (auto* p : inst_->getParameters()) {
        if (p == nullptr) { juceToOurs_.push_back(-1); continue; }
        juceToOurs_.push_back(static_cast<std::int32_t>(params_.size()));
        ParamDescriptor d;
        d.id   = paramIdToText(p);
        d.name = p->getName(128).toStdString();
        d.unit = p->getLabel().toStdString();

        // THE VST3 EDGE, and the reason ParamValue has `hasReal` at all.
        // VST3 exposes a real value only through getParamStringByValue, which
        // hands back a localised display string -- "4.80 kHz", "-inf dB",
        // "1/4 D". Parsing that back into a number is a guess that fails
        // differently per plugin and per locale, so the domain is normalized
        // and `real` is absent. That is a fact about VST3, not a gap in this
        // adapter: CLAP, Pd and native devices fill it in.
        d.domain = ParamDomain::Normalized;
        d.defaultValue = ParamValue::fromNormalized(
            static_cast<double>(p->getDefaultValue()));
        d.automatable = p->isAutomatable();

        // ADR-0181 d3's shape. JUCE reports a VST3 parameter's step count;
        // 0 or 1 means continuous. Read rather than inferred: a three-step
        // parameter and a continuous 0..2 one are indistinguishable from the
        // range alone, and drawing the second as a menu would take away every
        // value between.
        const int steps = p->getNumSteps();
        if (p->isDiscrete() && steps > 1 && steps < 4096) {
            d.stepCount = steps;
            d.shape = (steps == 2) ? ParamShape::Switch : ParamShape::Menu;
        }

        params_.push_back(std::move(d));
        handles_.push_back(p);
    }
    // SC-310: one slot per parameter for the values the host sets, and each one's VST3 ParamID (JUCE
    // names a VST3 parameter by its id in decimal, as the automation lanes do).
    pending_ = std::make_unique<PendingParam[]>(params_.size());
    pendingSent_.assign(params_.size(), 0);
    posted_.resize(params_.size());
    wireIds_.assign(params_.size(), 0);
    wireValid_.assign(params_.size(), 0);
    for (std::size_t i = 0; i < params_.size(); ++i) {
        const auto& text = params_[i].id;
        std::uint32_t id = 0;
        const auto [end, fault] = std::from_chars(text.data(), text.data() + text.size(), id);
        if (fault == std::errc{} && end == text.data() + text.size() && !text.empty()) {
            wireIds_[i] = id;
            wireValid_[i] = 1;
        }
    }
    // SC-311: the values the processor is sent by a lane, for the controller to follow.
    followed_ = std::make_unique<PendingParam[]>(params_.size());
    followedSeen_.assign(params_.size(), 0);
    wireIndex_.clear();
    for (std::size_t i = 0; i < params_.size(); ++i)
        if (wireValid_[i] != 0) wireIndex_.emplace_back(wireIds_[i], static_cast<std::int32_t>(i));
    std::sort(wireIndex_.begin(), wireIndex_.end());
}

void Vst3Device::recordFollowed(std::uint32_t wireId, double value) noexcept {
    if (followed_ == nullptr) return;
    const auto at = std::lower_bound(wireIndex_.begin(), wireIndex_.end(), std::pair<std::uint32_t, std::int32_t>{wireId, 0},
                                     [](const auto& a, const auto& b) { return a.first < b.first; });
    if (at == wireIndex_.end() || at->first != wireId) return;
    auto& slot = followed_[static_cast<std::size_t>(at->second)];
    slot.value.store(value, std::memory_order_relaxed);
    slot.sequence.fetch_add(1, std::memory_order_release);
    followedEpoch_.fetch_add(1, std::memory_order_release);
}

void Vst3Device::readTitles() {
    for (std::size_t i = 0; i < params_.size() && i < handles_.size(); ++i) {
        if (handles_[i] == nullptr) continue;
        params_[i].name = handles_[i]->getName(128).toStdString();
        params_[i].unit = handles_[i]->getLabel().toStdString();
    }
}

std::uint64_t Vst3Device::busLayoutStamp() const noexcept {
    if (!inst_) return 0;
    std::uint64_t hash = 14695981039346656037ULL;
    const auto mix = [&](std::uint64_t value) noexcept {
        hash ^= value;
        hash *= 1099511628211ULL;
    };
    for (bool isInput : {true, false}) {
        const int count = inst_->getBusCount(isInput);
        mix(static_cast<std::uint64_t>(count));
        for (int b = 0; b < count; ++b) {
            const auto* bus = inst_->getBus(isInput, b);
            const int width = (bus != nullptr && bus->isEnabled()) ? bus->getNumberOfChannels() : 0;
            mix(static_cast<std::uint64_t>(width + 1));
        }
    }
    return hash;
}

void Vst3Device::pumpMainThread() {
    // SC-332: a plug-in that renamed its parameters (macros) shows the new names. JUCE has already
    // re-read its own titles; the panel's feed compares names, so the rows follow.
    if (const auto titles = titlesEpoch_.load(std::memory_order_acquire); titles != titlesRead_) {
        titlesRead_ = titles;
        readTitles();
    }
    if (const auto layoutCheck = layoutCheckEpoch_.load(std::memory_order_acquire); layoutCheck != layoutChecked_) {
        layoutChecked_ = layoutCheck;
        tail_.store(readTail(), std::memory_order_release);
    }
    if (prepared_ && inst_ != nullptr) {
        const auto currentBusStamp = busLayoutStamp();
        if (currentBusStamp != preparedBusStamp_) {
            preparedBusStamp_ = currentBusStamp;
            shapeEpoch_.fetch_add(1, std::memory_order_release);
        }
    }
    const auto epoch = followedEpoch_.load(std::memory_order_acquire);
    if (epoch == followedHanded_ || followed_ == nullptr) return;
    // A host set, not an edit: muted from our own listener (ADR-0124), so it is never taken for the
    // user's, and the plug-in's echo of it lands inside the scope. Not posted to the processor: the
    // lane already sent it there.
    HostMutationScope mute(*this);
    if (!mute.admitted) return; // another host change in progress: the next pump hands it over
    for (std::size_t i = 0; i < followedSeen_.size() && i < handles_.size(); ++i) {
        const auto sequence = followed_[i].sequence.load(std::memory_order_acquire);
        if (sequence == followedSeen_[i]) continue;
        followedSeen_[i] = sequence;
        if (auto* h = handles_[i]) h->setValue(static_cast<float>(followed_[i].value.load(std::memory_order_relaxed)));
    }
    followedHanded_ = epoch;
}

void Vst3Device::postToProcessor(std::size_t i, double normalized) noexcept {
    if (pending_ == nullptr || i >= params_.size() || wireValid_[i] == 0) return;
    pending_[i].value.store(normalized, std::memory_order_release);
    pending_[i].sequence.fetch_add(1, std::memory_order_release);
    pendingEpoch_.fetch_add(1, std::memory_order_release);
}

void Vst3Device::drainPosted() noexcept {
    const auto epoch = pendingEpoch_.load(std::memory_order_acquire);
    if (epoch == pendingSeen_ || pending_ == nullptr) return;
    // A value posted after this scan bumps the epoch again, so the next call scans again. A slot whose
    // value finds the pool full stays unsent and is retried in the next call.
    const auto revision = pairRevision_.load(std::memory_order_acquire);
    if (revision & 1u) return;
    std::size_t count = 0;
    for (std::size_t i = 0; i < pendingSent_.size(); ++i) {
        const auto sequence = pending_[i].sequence.load(std::memory_order_acquire);
        if (sequence == pendingSent_[i]) continue;
        posted_[count++] = {i, sequence, pending_[i].value.load(std::memory_order_acquire)};
    }
    if (revision != pairRevision_.load(std::memory_order_acquire)) return;
    bool all = true;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& change = posted_[i];
        if (paramChanges_.set(static_cast<SV::ParamID>(wireIds_[change.index]), change.value, 0))
            pendingSent_[change.index] = change.sequence;
        else
            all = false;
    }
    if (all) pendingSeen_ = epoch;
}

void Vst3Device::discardPendingPosted() noexcept {
    if (pending_ == nullptr) return;
    for (std::size_t i = 0; i < pendingSent_.size(); ++i)
        pendingSent_[i] = pending_[i].sequence.load(std::memory_order_acquire);
    pendingSeen_ = pendingEpoch_.load(std::memory_order_acquire);
}

const ParamDescriptor* Vst3Device::paramAt(std::int32_t i) const noexcept {
    if (i < 0 || i >= static_cast<std::int32_t>(params_.size())) return nullptr;
    return &params_[static_cast<std::size_t>(i)];
}

namespace {
// Single-component plug-ins can load state without notifying JUCE. Read
// the controller on the host side only. Split controllers stay with JUCE.
struct ScopedVst3Controller {
    explicit ScopedVst3Controller(juce::AudioPluginInstance* instance) noexcept {
        if (instance == nullptr || audio::onAudioThread) return;
        if (const auto* client = instance->getVST3Client())
            component = client->getIComponentPtr();
        void* raw = nullptr;
        if (component && component->queryInterface(Steinberg::Vst::IEditController::iid, &raw) == Steinberg::kResultOk)
            ptr = static_cast<Steinberg::Vst::IEditController*>(raw);
    }
    ~ScopedVst3Controller() { if (ptr) ptr->release(); }
    ScopedVst3Controller(const ScopedVst3Controller&) = delete;
    ScopedVst3Controller& operator=(const ScopedVst3Controller&) = delete;

    std::optional<double> read(std::uint32_t id) const noexcept {
        if (!ptr) return std::nullopt;
        const auto value = ptr->getParamNormalized(id);
        if (!std::isfinite(value)) return std::nullopt;
        return std::clamp(value, 0.0, 1.0);
    }

    Steinberg::Vst::IComponent* component = nullptr; // borrowed from the instance
    Steinberg::Vst::IEditController* ptr = nullptr;
};
}

ParamValue Vst3Device::getParam(const std::string& paramId) const noexcept {
    for (std::size_t i = 0; i < params_.size(); ++i) {
        if (params_[i].id != paramId) continue;
        if (i < wireIds_.size() && i < wireValid_.size() && wireValid_[i] != 0) {
            const ScopedVst3Controller ec(inst_.get());
            if (const auto live = ec.read(wireIds_[i])) return ParamValue::fromNormalized(*live);
        }
        auto* h = handles_[i];
        if (h == nullptr) return {};
        return ParamValue::fromNormalized(static_cast<double>(h->getValue()));
    }
    return {};
}

bool Vst3Device::setParam(const std::string& paramId, const ParamValue& v) {
    for (std::size_t i = 0; i < params_.size(); ++i) {
        if (params_[i].id != paramId) continue;
        auto* h = handles_[i];
        if (h == nullptr) return false;

        // SPEC 7.3: the gesture boundary is what makes one user movement one
        // undo step. beginChangeGesture/endChangeGesture are JUCE's spelling
        // of VST3's beginEdit/endEdit, and a setValueNotifyingHost without
        // them is a change the plugin's own automation recording never sees.
        // Muted from our own listener (ADR-0124): the three calls below tell
        // every listener, including us, and a host-initiated set is not an
        // edit. Scoped, so an early return cannot leave it set.
        HostMutationScope mute(*this);
        if(!mute.admitted)return false;
        h->beginChangeGesture();
        h->setValueNotifyingHost(static_cast<float>(v.normalized));
        h->endChangeGesture();
        // SC-310: and to the processor, in the next process call (JUCE's hand-over never runs here).
        postToProcessor(i, v.normalized);
        return true;
    }
    return false;
}

bool Vst3Device::supportsParameterPair(const ParameterPair& values) const noexcept {
    const auto slots = hostedPairIndices(params_, values);
    return slots && handles_[(*slots)[0]] && handles_[(*slots)[1]] &&
           wireValid_[(*slots)[0]] && wireValid_[(*slots)[1]];
}

bool Vst3Device::setParameterPair(const ParameterPair& values) {
    const auto slots = hostedPairIndices(params_, values);
    if (!slots) return false;
    for (const auto index : *slots)
        if (!handles_[index] || !wireValid_[index]) return false;
    HostMutationScope mute(*this);
    if (!mute.admitted) return false;
    for (const auto index : *slots) handles_[index]->beginChangeGesture();
    for (std::size_t i = 0; i < values.size(); ++i)
        handles_[(*slots)[i]]->setValueNotifyingHost(static_cast<float>(values[i].second));
    for (const auto index : *slots) handles_[index]->endChangeGesture();

    // A block overlapping publication retries the whole edit on the next
    // block. The audio callback never spins or waits on the controller.
    pairRevision_.fetch_add(1, std::memory_order_acq_rel);
    for (std::size_t i = 0; i < values.size(); ++i)
        postToProcessor((*slots)[i], values[i].second);
    pairRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

void Vst3Device::audioProcessorParameterChanged(juce::AudioProcessor*, int index, float value) {
    if (hostMutationOnCurrentThread()) return;
    if(hostMutations_.load(std::memory_order_acquire)!=0)reportCaptureFault();
    if (index < 0 || static_cast<std::size_t>(index) >= juceToOurs_.size()) return;
    const std::int32_t ours = juceToOurs_[static_cast<std::size_t>(index)];
    if (ours >= 0) broadcastParam(ours, engine::ParamEventKind::Value, static_cast<double>(value));
    // SC-311: an edit made in the plug-in's own window reaches its processor too, as SC-310's host sets
    // do: JUCE hands it over only in its processBlock, which ADI does not call. Not for a parameter a
    // lane is driving: there the lane plays, and an echo of its value must not stand in for it.
    if (ours >= 0 && !paramIsAutomated(ours)) postToProcessor(static_cast<std::size_t>(ours), static_cast<double>(value));
}

void Vst3Device::audioProcessorParameterChangeGestureBegin(juce::AudioProcessor*, int index) {
    if (hostMutationOnCurrentThread()) return;
    if(hostMutations_.load(std::memory_order_acquire)!=0)reportCaptureFault();
    if (index < 0 || static_cast<std::size_t>(index) >= juceToOurs_.size()) return;
    const std::int32_t ours = juceToOurs_[static_cast<std::size_t>(index)];
    if (ours >= 0) broadcastParam(ours, engine::ParamEventKind::Begin, 0.0);
}

void Vst3Device::audioProcessorParameterChangeGestureEnd(juce::AudioProcessor*, int index) {
    if (hostMutationOnCurrentThread()) return;
    if(hostMutations_.load(std::memory_order_acquire)!=0)reportCaptureFault();
    if (index < 0 || static_cast<std::size_t>(index) >= juceToOurs_.size()) return;
    const std::int32_t ours = juceToOurs_[static_cast<std::size_t>(index)];
    if (ours >= 0) broadcastParam(ours, engine::ParamEventKind::End, 0.0);
}

std::string Vst3Device::paramText(const std::string& paramId,
                                 double normalized) const {
    // ADR-0181 d3: the plug-in's OWN text. On VST3 this is the only way to
    // get a real value at all -- `getParamStringByValue` hands back a
    // localised display string, which is exactly what the feed wants and
    // exactly what cannot be parsed back into a number (see the scan above).
    for (std::size_t i = 0; i < params_.size() && i < handles_.size(); ++i) {
        if (params_[i].id != paramId) continue;
        const auto* h = handles_[i];
        if (h == nullptr) return {};
        return h->getText(static_cast<float>(normalized), 128).toStdString();
    }
    return {};
}

ParameterTextValue Vst3Device::paramValueFromText(const std::string& paramId, const std::string& text) const {
    for (std::size_t i = 0; i < params_.size() && i < handles_.size(); ++i) {
        if (params_[i].id != paramId || handles_[i] == nullptr)
            continue;
        const auto input = juce::String::fromUTF8(text.c_str()).trim();
        if (input.isEmpty())
            return {true, std::nullopt};
        // JUCE asks the actual controller, including a separate edit controller. Its
        // fallback may read a nonnumeric string as zero, so verify that special value.
        const auto value = handles_[i]->getValueForText(input);
        if (!std::isfinite(value) || value < 0.f || value > 1.f ||
            (value == 0.f && !input.containsAnyOf("0123456789") &&
             !input.equalsIgnoreCase(handles_[i]->getText(value, 128).trim())))
            return {true, std::nullopt};
        return {true, static_cast<double>(value)};
    }
    return {};
}

void Vst3Device::prepare(double sampleRate, std::int32_t maxFrames) {
    if (inst_ == nullptr) return;

    const auto* mainInput=mainInputBus_>=0?inst_->getBus(true,mainInputBus_):nullptr;
    const std::int32_t chans=std::max(mainInput?mainInput->getNumberOfChannels():0,
                                    inst_->getMainBusNumOutputChannels());

    // ALREADY RUNNING AND NOTHING CHANGED: DO NOTHING. The same rule as
    // `ClapDevice::prepare`, for the same reason and with the same evidence
    // behind it -- ADR-0089 prepares a whole new graph on every rebuild, and
    // `Graph::prepare` calls `prepare` on every node, so without this one
    // plugin's port rescan resets every plugin in the project. Measured
    // through the CLAP side of the same device contract: 5120 samples of
    // silence, 106.7 ms, from a Pro-Q 3 that had nothing to do with the
    // rescan.
    //
    // `prepareToPlay` is not a cheap no-op on a JUCE VST3 wrapper: it runs
    // `setupProcessing` and reactivates the component, which is exactly the
    // state loss this is here to avoid.
    // ADR-0207 d2: the sample size is fixed at activation, so a graph that
    // now hands this device the other width is a reactivation too.
    const bool wantDouble = handed64_ && canDouble_;
    if (prepared_ && sampleRate == sampleRate_ && maxFrames == maxFrames_ &&
        (chans < 1 ? 2 : chans) == channels_ && wantDouble == double_ && preparedShape_==preparationShapeEpoch() &&
        inst_->isNonRealtime() == requestedOffline_) {
        return;
    }
    // From here JUCE stops and reactivates the component and the buffers are
    // rebuilt, while a live rebuild's last graph may still render this
    // device: `process` passes audio through until it is done
    // (`ReactivationGate`, as in `ClapDevice::prepare`).
    const ReactivationGate::Hold hold(gate_);

    const auto oldRate=sampleRate_;const auto oldFrames=maxFrames_;const bool oldDouble=double_;
    const bool oldPrepared=prepared_;const auto oldChannels=channels_;
    maxFrames_ = maxFrames;
    sampleRate_ = sampleRate;
    channels_ = chans;
    if (channels_ < 1) channels_ = 2;

    // ADR-0049: the GRANTED size. Everything allocated here is sized from what
    // the driver returned, never from what was requested, and the plugin is
    // told the same number the graph will actually hand it.
    //
    // NOT setPlayConfigDetails, and this cost a JUCE assertion to find.
    // That function calls `disableNonMainBuses()` -- its own comment says "the
    // user does not want any side-buses or aux outputs" -- so it would have
    // silently switched off the sidechain input on every plugin that has one.
    // ADR-0043 requires a LIVE SIDECHAIN to prevent suspension and ADR-0056
    // added `Bus::Sidechain` to express it, so a compressor keyed from another
    // track would have had its key input disabled by the host, at prepare,
    // with nothing reported. Only the declared key bus is enabled when an
    // owner route requests it; other bus layouts are retained.
    //
    // RELEASED FIRST. JUCE's own `prepareToPlay` returns at once when the
    // instance is active at the rate and block it is handed -- and the line
    // below hands it them before it asks. So a format change to a device
    // still active (a block size changed on an open stream, a retired device
    // reused at a new size) resized our buffers and never reached the
    // plug-in, which was then handed blocks larger than it was set up for;
    // and a change of width alone (ADR-0207 d2) would have left it set up at
    // the old sample size. Releasing an instance that is not active does
    // nothing.
    invalidateMeasuredSilence();
    prepared_=false;
    inst_->releaseResources();
    const auto refuseKey=[&]() {
        maxFrames_=oldFrames;sampleRate_=oldRate;channels_=oldChannels;
        if(oldPrepared) {
            inst_->setProcessingPrecision(oldDouble?juce::AudioProcessor::doublePrecision:juce::AudioProcessor::singlePrecision);
            inst_->setRateAndBufferSizeDetails(oldRate,oldFrames);inst_->prepareToPlay(oldRate,oldFrames);
            prepared_=true;
        }
        throw std::runtime_error("VST3 refused its first auxiliary input layout");
    };
    if(auto* key=keyInputBus_>=0?inst_->getBus(true,keyInputBus_):nullptr) {
        const bool wanted=wantsKeyBusEnabled();
        if(key->isEnabled()!=wanted && !key->enable(wanted))refuseKey();
    } else if(keyRequested_)refuseKey();
    // Only undo activations we made. Leave default-active buses alone.
    if (requestedOutputs_ || enabledByHost_) {
        for (int i = 1; i < inst_->getBusCount(false) && i < 64; ++i) {
            auto* bus = inst_->getBus(false, i);
            if (!bus) continue;
            const auto bit = std::uint64_t{1} << static_cast<unsigned>(i);
            if ((requestedOutputs_ & bit) != 0) {
                if (!bus->isEnabled() && bus->enable(true)) enabledByHost_ |= bit;
            } else if ((enabledByHost_ & bit) && bus->enable(false)) {
                enabledByHost_ &= ~bit;
            }
        }
    }
    readInputBusRoles();
    const auto* grantedMain=mainInputBus_>=0?inst_->getBus(true,mainInputBus_):nullptr;
    channels_=std::max(grantedMain?grantedMain->getNumberOfChannels():0,inst_->getMainBusNumOutputChannels());
    if(channels_<1)channels_=2;
    // After the key layout is granted, not before: a refused key re-prepares
    // the old state above, and that state includes the old realtime mode.
    inst_->setNonRealtime(requestedOffline_);
    inst_->setPlayHead(&playHead_);
    // The width, before `prepareToPlay`: it hands `setupProcessing`
    // `kSample64` when the processor is set to double.
    inst_->setProcessingPrecision(wantDouble ? juce::AudioProcessor::doublePrecision
                                             : juce::AudioProcessor::singlePrecision);
    double_ = wantDouble;
    inst_->setRateAndBufferSizeDetails(sampleRate, maxFrames);
    inst_->prepareToPlay(sampleRate, maxFrames);
    ++activations_;
    tail_.store(readTail(), std::memory_order_release);   // set up again: ask again

    // ADR-0073's takeover. JUCE has now activated the component and set
    // processing; what it cannot do is carry note expression, because its
    // only event path is a MidiBuffer with noteId hardcoded to -1. So we
    // reach past it for `process` alone and leave discovery, state and
    // parameters where they are.
    if (processor_ != nullptr) processor_->release();   // the last reactivation's
    processor_ = nullptr;
    if (const auto* client = inst_->getVST3Client()) {
        if (auto* comp = client->getIComponentPtr()) {
            void* raw = nullptr;
            if (comp->queryInterface(Steinberg::Vst::IAudioProcessor::iid, &raw)
                    == Steinberg::kResultOk && raw != nullptr) {
                processor_ = static_cast<Steinberg::Vst::IAudioProcessor*>(raw);
            }
        }
    }

    // Allocate for the graph's full note and expression block during prepare.
    const auto eventCapacity = engine::Graph::deriveEventCapacity(sampleRate, maxFrames, 16);
    events_.reserve(eventCapacity);
    if (producesNotes()) outputEvents_.reserve(eventCapacity);
    // ADR-0097: every queue holds a block's worth of one dimension's stream,
    // which is what MpeMidi's IMidiMapping path puts into one parameter.
    const double updates = (sampleRate > 0.0)
                             ? (static_cast<double>(maxFrames) / sampleRate) * 500.0 : 1.0;
    const auto points = static_cast<std::int32_t>(updates * 3.0) + 10;
    // Room for every parameter at once: a project's rows replayed at open reach the processor in one
    // call (SC-310).
    paramChanges_.reserve(std::max<std::int32_t>(256, static_cast<std::int32_t>(params_.size()) + 16), points);
    outParams_.reserve(256, points);
    // Room for channel resets on note-on and one configuration message.
    constexpr std::int32_t routerHeadroom = 16 * 4 + 8;
    const auto routedCap =
        std::min(eventCapacity, std::numeric_limits<std::int32_t>::max() - routerHeadroom) + routerHeadroom;
    routedStore_.assign(static_cast<std::size_t>(routedCap), engine::MpeOut{});
    routed_ = engine::MpeOutList(routedStore_.data(), routedCap);
    router_.reset();
    expressionConfigBlock_ = 0;
    injected_.assign(static_cast<std::size_t>(eventCapacity),
                     engine::Event{});
    injectedUsed_ = 0;
    readInputBusRoles();
    prepareAudioBuses();
    preparedBusStamp_ = busLayoutStamp();
    preparedShape_=preparationShapeEpoch();
    midi_.ensureSize(4096);

    // HERE, and it was not. Since ADR-0073 this line sat after the `return`
    // in pushEvent -- unreachable -- so the guard at the top of this function
    // never fired and every prepare re-activated the plugin, the state loss
    // that guard exists to prevent. MSVC's C4702 found it in a -Werror JUCE
    // build; CI's JUCE job builds without -Werror (ADR-0097).
    prepared_ = true;
}

bool Vst3Device::pushEvent(const engine::Event& e) noexcept {
    if (injectedUsed_ >= injected_.size()) return false;
    injected_[injectedUsed_++] = e;
    return true;
}

void Vst3Device::release() {
    const ReactivationGate::Hold hold(gate_);   // as in `prepare`
    if (prepared_) invalidateMeasuredSilence();
    prepared_ = false;
    if (inst_ != nullptr) inst_->releaseResources();
}

juce::Optional<juce::AudioPlayHead::PositionInfo> Vst3Device::PlayHead::getPosition() const {
    if (!clock) return juce::nullopt;
    PositionInfo position;
    position.setTimeInSamples(clock->sample);
    position.setPpqPosition(clock->quarterNotes);
    position.setPpqPositionOfLastBarStart(clock->barStart);
    position.setBpm(clock->bpm);
    position.setTimeSignature(TimeSignature{clock->numerator, clock->denominator});
    position.setIsPlaying(clock->playing);
    position.setIsLooping(clock->looping);
    if (clock->looping)
        position.setLoopPoints(LoopPoints{clock->loopBeginQuarterNotes, clock->loopEndQuarterNotes});
    return position;
}

void Vst3Device::process(const engine::NodeIo& io) noexcept {
    // A reactivation in progress on the message thread owns the component and
    // the buffers: this call passes the audio through (`ReactivationGate`).
    const ReactivationGate::Pass pass(gate_);
    if (!pass) { passThrough(io); return; }
    if (inst_ == nullptr || (!io.wide() && io.out == nullptr)) return;
    if(!prepared_) {passThrough(io);return;}

    const std::int32_t n = std::min(io.frames, maxFrames_);
    const std::int32_t ch = std::min(io.channels, channels_);
    if (n <= 0 || ch <= 0) return;

    // Copy in, process in place, copy out. JUCE wants one interleaved-by-
    // channel AudioBuffer for both directions; the graph hands separate in and
    // out pointers (ADR-0045's port pair), so the bridging happens here and
    // not in the graph.
    // `io.in` and `io.out` address the BLOCK; `io.frames` is this segment's
    // length and `io.blockOffset` is where it starts (ADR-0042). `scratch_` is
    // segment-sized and starts at 0, so the offset applies on the graph's side.
    const std::int32_t off = io.blockOffset;
    copyIn(io, n, ch);

    // --- ADR-0073: the raw path, where note expression actually works ----
    if (processor_ != nullptr) {
        events_.clear();
        paramChanges_.clear();
        outParams_.clear();
        // SC-310: what the host set since the last call, first, at the segment's start; the automation
        // and mapped controllers below follow it in the same queues.
        drainPosted();

        // ADR-0097: a route change asked for since the last call. Every
        // sounding note ends on its own channel before the new route starts.
        routed_.clear();
        if (io.renderBlock == 0 || io.renderBlock != expressionConfigBlock_) {
            expressionConfigBlock_ = io.renderBlock;
            const auto want = requestedRoute_.load(std::memory_order_acquire);
            const auto zone = requestedMpeZone_.load(std::memory_order_acquire);
            if (want != appliedRoute_ || zone != router_.zone().packed()) {
                router_.switchTo(engine::resolveRoute(static_cast<engine::RouteChoice>(want), caps_),
                                 engine::MpeOutputZone::fromPacked(zone), off, routed_);
                appliedRoute_ = want;
                routeInUse_.store(static_cast<std::uint8_t>(router_.current()), std::memory_order_release);
            }
        }

        // The route decides what the plugin receives: channel 0 and note
        // expression, member channels and channel messages, or plain MIDI.
        router_.route(io.events.first, io.events.count, off, routed_);
        router_.route(injected_.data(), static_cast<std::int32_t>(injectedUsed_), off, routed_);
        const std::size_t injectedThisSegment = injectedUsed_;
        injectedUsed_ = 0;

        // ADR-0081: Event::frame is BLOCK-relative and the plugin is handed
        // one segment, so the offset comes off here and a mismatch is
        // counted rather than silently refused. A channel message the plugin
        // mapped to a parameter rides IParameterChanges in this same call
        // (ADR-0073); everything else is an event.
        // ADR-0097: a synth with a hidden controller can still take MPE over
        // the legacy wire. A configured zone also sends its manager controls
        // there if IMidiMapping cannot name them.
        const auto zone = router_.zone();
        const bool legacyMpe = router_.current() == engine::ExpressionRoute::MpeMidi;
        const bool legacyManager = legacyMpe && zone != engine::MpeOutputZone{};
        for (const engine::MpeOut& o : routed_) {
            const bool unsupportedController = o.fromControllerEvent && (!legacyManager || o.channel != zone.masterChannel());
            if (o.kind == engine::MpeOut::Kind::Control && o.paramId != engine::kNoParam) {
                const std::int32_t t = o.frame - off;
                if (t < 0 || t >= n) { ++routedOutOfRange_; continue; }
                if (o.ctrl == engine::kCtrlProgramChange && programSteps_ > 0) {
                    if (o.word <= programSteps_)
                        paramChanges_.set(o.paramId, static_cast<double>(o.word) / programSteps_, t);
                    else
                        unsupportedControllers_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    paramChanges_.set(o.paramId, o.value, t);
                }
            } else if (o.kind == engine::MpeOut::Kind::Control && !o.previousMpeWire &&
                       (!legacyMpe || unsupportedController)) {
                unsupportedControllers_.fetch_add(1, std::memory_order_relaxed);
            } else {
                events_.addOut(o, off, n);
            }
        }

        // ADR-0196, 27a item 1: AUTOMATION. A device-addressed ParamValue
        // becomes an IParameterChanges point, beside the router's mapped CCs
        // that already ride this same queue (ADR-0073: the process call is
        // indivisible, so taking the events means taking the parameters).
        //
        // The router DROPS these on purpose -- `mpe_output.cpp` calls them
        // "addressed, not a note stream" -- so until now an automation lane
        // reached a VST3 plug-in and stopped at the door. `Vst3Device::process`
        // never looked at `EventType::ParamValue` at all.
        //
        // SEGMENT-RELATIVE, like everything else here (ADR-0081): the event's
        // frame is BLOCK-relative and the plug-in is handed one segment, so
        // the offset comes off and a mismatch is COUNTED rather than clamped
        // into the wrong place.
        //
        // The value goes through UNCONVERTED because the wire unit is already
        // what VST3 wants: ADR-0124 puts normalized 0..1 on the wire, and
        // `IParamValueQueue::addPoint` takes a normalized double. CLAP is the
        // format that needs a conversion, not this one.
        auto queueParamValue = [&](const engine::Event& e) {
            if (e.type != engine::EventType::ParamValue) return;
            const std::int32_t t = e.frame - off;
            if (t < 0 || t >= n) { ++routedOutOfRange_; return; }
            paramChanges_.set(static_cast<SV::ParamID>(e.paramId), e.value, t);
            recordFollowed(e.paramId, e.value); // SC-311: for the controller to follow
        };
        for (const auto& e : io.events) queueParamValue(e);
        // The injected list too, and BEFORE it was cleared -- the router
        // consumes it and zeroes the count, so reading it after the reset
        // would silently drop every parameter a caller pushed by hand.
        for (std::size_t i = 0; i < injectedThisSegment; ++i) queueParamValue(injected_[i]);

        // ADR-0207 d2: the width the plug-in was set up at. `channelBuffers32`
        // and `channelBuffers64` share their storage, and `symbolicSampleSize`
        // says which one is meant; it must match `setupProcessing`.
        Steinberg::Vst::ProcessData pd{};
        pd.processMode = inst_->isNonRealtime() ? Steinberg::Vst::kOffline : Steinberg::Vst::kRealtime;
        pd.symbolicSampleSize = double_ ? Steinberg::Vst::kSample64 : Steinberg::Vst::kSample32;
        pd.numSamples = n;
        for(auto& bus:inputBuses_)bus.silenceFlags=0;
        for(auto& bus:outputBuses_)bus.silenceFlags=0;
        // Bus zero is the programme output and can alias the main input.
        // Each auxiliary output has its own sink for this processing segment.
        for (std::size_t i = 1; i < outputBuses_.size(); ++i) {
            const auto& bus = outputBuses_[i];
            for (std::int32_t c = 0; c < bus.numChannels; ++c) {
                if (double_) std::fill_n(bus.channelBuffers64[c], n, 0.0);
                else std::fill_n(bus.channelBuffers32[c], n, 0.0f);
            }
        }
        pd.numInputs = static_cast<Steinberg::int32>(inputBuses_.size());
        pd.numOutputs = static_cast<Steinberg::int32>(outputBuses_.size());
        pd.inputs = inputBuses_.empty()?nullptr:inputBuses_.data();
        pd.outputs = outputBuses_.empty()?nullptr:outputBuses_.data();
        pd.inputEvents = &events_;
        outputEvents_.clear();
        pd.outputEvents = io.noteOutput ? &outputEvents_ : nullptr;
        pd.inputParameterChanges = &paramChanges_;
        pd.outputParameterChanges = &outParams_;
        Steinberg::Vst::ProcessContext context{};
        if (const auto* clock = io.deviceTransport) {
            using Context = Steinberg::Vst::ProcessContext;
            context.state = Context::kProjectTimeMusicValid | Context::kBarPositionValid |
                            Context::kTempoValid | Context::kTimeSigValid;
            if (clock->playing) context.state |= Context::kPlaying;
            if (clock->recording) context.state |= Context::kRecording; // SC-333
            context.sampleRate = sampleRate_;
            context.projectTimeSamples = clock->sample;
            context.projectTimeMusic = clock->quarterNotes;
            context.barPositionMusic = clock->barStart;
            context.tempo = clock->bpm;
            context.timeSigNumerator = clock->numerator;
            context.timeSigDenominator = clock->denominator;
            if (clock->looping) {
                context.state |= Context::kCycleActive | Context::kCycleValid;
                context.cycleStartMusic = clock->loopBeginQuarterNotes;
                context.cycleEndMusic = clock->loopEndQuarterNotes;
            }
            pd.processContext = &context;
        }

        const Steinberg::tresult r = processor_->process(pd);
        if (r != Steinberg::kResultOk) {
            // The plugin did not write the output, so copying it out hands
            // the graph last block's audio. Silence for this segment only --
            // at its offset, which this wrote from the block's start before
            // ADR-0207 d2 rewrote it: an error in a later segment wiped the
            // segments before it and left its own stale.
            silence(io);
            return;
        }

        for (int i = 0; io.noteOutput && i < outputEvents_.getEventCount(); ++i) {
            SV::Event event{};
            if (outputEvents_.getEvent(i, event) != Steinberg::kResultOk || event.busIndex != 0) continue;
            if (event.type == SV::Event::kNoteOnEvent) {
                const auto& on = event.noteOn;
                io.noteOutput->note(event.sampleOffset, true, on.channel, on.pitch, on.noteId, on.velocity);
            } else if (event.type == SV::Event::kNoteOffEvent) {
                const auto& offNote = event.noteOff;
                io.noteOutput->note(event.sampleOffset, false, offNote.channel, offNote.pitch, offNote.noteId, offNote.velocity);
            }
        }
        copyOut(io, n, ch);
        continuousTime_ += n;
        return;
    }

    midi_.clear();
    // THE EVENT PATH IS NOT WIRED, AND IT IS EMPTY RATHER THAN APPROXIMATE.
    //
    // Translating `engine::Event` into this MidiBuffer is the obvious next
    // line and it is deliberately not written. Every per-note expression value
    // would be quantised to 7 bits and anchored to a noteId JUCE hardcodes to
    // -1, so an instrument would play and MPE+ would silently not work -- the
    // exact shape ADR-0054 warns about, where nothing fails and the extra bits
    // simply stop arriving. An empty buffer is a plugin that makes no sound,
    // which is a bug report; a 7-bit buffer is a plugin that sounds nearly
    // right, which is not. ADR-0057 has the route.

    playHead_.clock = io.deviceTransport;
    if (double_) {
        juce::AudioBuffer<double> view(scratch64_.getArrayOfWritePointers(), scratch64_.getNumChannels(), n);
        inst_->processBlock(view, midi_);
    } else {
        juce::AudioBuffer<float> view(scratch_.getArrayOfWritePointers(), scratch_.getNumChannels(), n);
        inst_->processBlock(view, midi_);
    }
    playHead_.clock = nullptr;
    copyOut(io, n, ch);
}

void Vst3Device::copyIn(const engine::NodeIo& io, std::int32_t n, std::int32_t /*ch*/) noexcept {
    const auto off=io.blockOffset;
    auto& narrow=processor_?inputScratch_:scratch_;
    auto& wide=processor_?inputScratch64_:scratch64_;
    for(std::size_t b=0;b<inputLayout_.size();++b) {
        const auto& bus=inputLayout_[b];
        const bool main=mainInputBus_>=0 && b==static_cast<std::size_t>(mainInputBus_);
        const bool key=keyInputBus_>=0 && b==static_cast<std::size_t>(keyInputBus_);
        const auto* source32=main?io.in:key?io.sidechain:nullptr;
        const auto* source64=main?io.in64:key?io.sidechain64:nullptr;
        for(int c=0;c<bus.channels;++c) {
            const auto* src32=c<io.channels && source32?source32[c]:nullptr;
            const auto* src64=c<io.channels && source64?source64[c]:nullptr;
            if(double_) {
                auto* dst=processor_?rawIn64_[static_cast<std::size_t>(bus.offset+c)]:wide.getWritePointer(bus.offset+c);
                if(io.wide() && src64)std::copy_n(src64+off,n,dst);
                else if(!io.wide() && src32)for(int i=0;i<n;++i)dst[i]=src32[off+i];
                else std::fill_n(dst,n,0.);
            } else {
                auto* dst=processor_?rawIn_[static_cast<std::size_t>(bus.offset+c)]:narrow.getWritePointer(bus.offset+c);
                if(!io.wide() && src32)std::copy_n(src32+off,n,dst);
                else if(io.wide() && src64)for(int i=0;i<n;++i)dst[i]=static_cast<float>(src64[off+i]);
                else std::fill_n(dst,n,0.f);
            }
        }
        // SC-315: a plug-in with one main input hears both sides of a stereo channel, folded.
        if(main && bus.channels==1 && io.channels>=2) {
            if(double_) {
                auto* dst=processor_?rawIn64_[static_cast<std::size_t>(bus.offset)]:wide.getWritePointer(bus.offset);
                if(io.wide() && source64 && source64[1])foldIntoMono(dst,source64[1]+off,n);
                else if(!io.wide() && source32 && source32[1])
                    for(int i=0;i<n;++i){const double r=source32[1][off+i];foldIntoMono(dst+i,&r,1);}
            } else {
                auto* dst=processor_?rawIn_[static_cast<std::size_t>(bus.offset)]:narrow.getWritePointer(bus.offset);
                if(!io.wide() && source32 && source32[1])foldIntoMono(dst,source32[1]+off,n);
                else if(io.wide() && source64 && source64[1])
                    for(int i=0;i<n;++i){const float r=static_cast<float>(source64[1][off+i]);foldIntoMono(dst+i,&r,1);}
            }
        }
    }
}

void Vst3Device::copyOut(const engine::NodeIo& io, std::int32_t n, std::int32_t ch) noexcept {
    for (auto* sink = io.pluginOutputs; sink; sink = sink->next) {
        if (!sink->index || sink->index >= outputBuses_.size() || n != io.frames) continue;
        const auto& bus = outputBuses_[sink->index];
        if (double_) sink->write(io, bus.channelBuffers64, bus.numChannels);
        else sink->write(io, bus.channelBuffers32, bus.numChannels);
    }
    const std::int32_t off = io.blockOffset;
    // A segment shorter than the buffer leaves the tail untouched, and the
    // tail is last block's audio: the rest of the segment is silenced.
    for (std::int32_t c = 0; c < io.channels; ++c) {
        // SC-315: a plug-in with one main output is heard on both sides.
        const std::int32_t s = sourceChannelFor(c, std::min(ch, mainOutputChannels_));
        if (io.wide()) {
            double* out = io.out64[c];
            if (out == nullptr) continue;
            out += off;
            if (s >= 0 && double_) std::copy(scratch64_.getReadPointer(s), scratch64_.getReadPointer(s) + n, out);
            else if (s >= 0)       for (std::int32_t i = 0; i < n; ++i) out[i] = scratch_.getReadPointer(s)[i];
            else                   std::fill(out, out + n, 0.0);
            for (std::int32_t i = n; i < io.frames; ++i) out[i] = 0.0;
        } else {
            float* out = io.out[c];
            if (out == nullptr) continue;
            out += off;
            if (s >= 0 && !double_) std::copy(scratch_.getReadPointer(s), scratch_.getReadPointer(s) + n, out);
            else if (s >= 0)
                for (std::int32_t i = 0; i < n; ++i) out[i] = static_cast<float>(scratch64_.getReadPointer(s)[i]);
            else std::fill(out, out + n, 0.0f);
            for (std::int32_t i = n; i < io.frames; ++i) out[i] = 0.0f;
        }
    }
}

void Vst3Device::silence(const engine::NodeIo& io) noexcept {
    const std::int32_t off = io.blockOffset;
    for (std::int32_t c = 0; c < io.channels; ++c) {
        if (io.wide()) {
            if (io.out64[c] != nullptr) std::fill(io.out64[c] + off, io.out64[c] + off + io.frames, 0.0);
        } else if (io.out[c] != nullptr) {
            std::fill(io.out[c] + off, io.out[c] + off + io.frames, 0.0f);
        }
    }
}

std::int64_t Vst3Device::readTail() const noexcept {
    if (inst_ == nullptr) return 0;
    const double secs = inst_->getTailLengthSeconds();

    // A branch, not arithmetic. JUCE reports an unbounded tail as infinity,
    // and `infinity * sampleRate` cast to int64 is undefined behaviour rather
    // than a large number -- which is how a "never suspend" declaration turns
    // into a node suspended on its first block.
    if (!std::isfinite(secs) || secs < 0.0) return engine::kInfiniteTail;

    const double rate = inst_->getSampleRate();
    if (rate <= 0.0) return engine::kInfiniteTail;   // not prepared yet: conservative

    const double samples = secs * rate;
    if (samples >= static_cast<double>(std::numeric_limits<std::int64_t>::max()))
        return engine::kInfiniteTail;
    return static_cast<std::int64_t>(samples);
}

std::int32_t Vst3Device::latencySamples() const noexcept {
    return latencyReport().samples;
}

engine::LatencyReport Vst3Device::latencyReport() const noexcept {
    if (inst_ == nullptr || !prepared_) return {0, false};
    const auto samples = inst_->getLatencySamples();
    return samples < 0 ? engine::LatencyReport{0, false} : engine::LatencyReport{samples, true};
}

std::vector<std::string> Vst3Device::stateRoles() const {
    if (inst_ == nullptr) return {};
    // One role today. JUCE's getStateInformation already merges VST3's
    // component and controller streams into one opaque block, so splitting
    // them here would invent a boundary we cannot honour on the way back in.
    // `plugin_state.stream_role` still admits both because the FORMAT must
    // represent a file another implementation wrote (SPEC 7).
    return {"chunk"};
}

namespace {
class Vst3MemoryReadStream final : public Steinberg::IBStream {
public:
    Vst3MemoryReadStream(const void* data, std::size_t size) noexcept
        : data_(static_cast<const std::uint8_t*>(data)), size_(size) {}

    Steinberg::tresult PLUGIN_API read(void* buffer, Steinberg::int32 numBytes,
                                       Steinberg::int32* numBytesRead) override {
        if (numBytesRead != nullptr) *numBytesRead = 0;
        if (numBytes < 0 || (numBytes > 0 && buffer == nullptr)) return Steinberg::kInvalidArgument;
        const std::size_t avail = size_ - pos_;
        const std::size_t take = std::min<std::size_t>(static_cast<std::size_t>(numBytes), avail);
        if (take > 0) {
            std::memcpy(buffer, data_ + pos_, take);
            pos_ += take;
        }
        if (numBytesRead != nullptr) *numBytesRead = static_cast<Steinberg::int32>(take);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API write(void*, Steinberg::int32,
                                        Steinberg::int32* numBytesWritten) override {
        if (numBytesWritten != nullptr) *numBytesWritten = 0;
        return Steinberg::kNotImplemented;
    }
    Steinberg::tresult PLUGIN_API seek(Steinberg::int64 pos, Steinberg::int32 mode,
                                       Steinberg::int64* result) override {
        Steinberg::int64 base = 0;
        if (mode == kIBSeekSet) base = 0;
        else if (mode == kIBSeekCur) base = static_cast<Steinberg::int64>(pos_);
        else if (mode == kIBSeekEnd) base = static_cast<Steinberg::int64>(size_);
        else return Steinberg::kInvalidArgument;
        if ((pos > 0 && base > std::numeric_limits<Steinberg::int64>::max() - pos) ||
            (pos < 0 && base < std::numeric_limits<Steinberg::int64>::min() - pos))
            return Steinberg::kInvalidArgument;
        const Steinberg::int64 next = base + pos;
        if (next < 0 || next > static_cast<Steinberg::int64>(size_))
            return Steinberg::kInvalidArgument;
        pos_ = static_cast<std::size_t>(next);
        if (result != nullptr) *result = next;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API tell(Steinberg::int64* pos) override {
        if (pos == nullptr) return Steinberg::kInvalidArgument;
        *pos = static_cast<Steinberg::int64>(pos_);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID id, void** obj) override {
        if (obj == nullptr) return Steinberg::kInvalidArgument;
        if (std::memcmp(id, Steinberg::IBStream::iid, sizeof(Steinberg::TUID)) == 0 ||
            std::memcmp(id, Steinberg::FUnknown::iid, sizeof(Steinberg::TUID)) == 0) {
            *obj = static_cast<Steinberg::IBStream*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1000; }
    Steinberg::uint32 PLUGIN_API release() override { return 1000; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
};

class Vst3MemoryWriteStream final : public Steinberg::IBStream {
public:
    Steinberg::tresult PLUGIN_API read(void*, Steinberg::int32,
                                       Steinberg::int32* numBytesRead) override {
        if (numBytesRead != nullptr) *numBytesRead = 0;
        return Steinberg::kNotImplemented;
    }
    Steinberg::tresult PLUGIN_API write(void* buffer, Steinberg::int32 numBytes,
                                        Steinberg::int32* numBytesWritten) override {
        if (numBytesWritten != nullptr) *numBytesWritten = 0;
        if (numBytes < 0 || (numBytes > 0 && buffer == nullptr)) return Steinberg::kInvalidArgument;
        const auto count = static_cast<std::size_t>(numBytes);
        if (count > 0) {
            if (count > maxBytes - pos_) return fail();
            try {
                if (pos_ + count > bytes_.size()) bytes_.resize(pos_ + count);
            } catch (const std::bad_alloc&) {
                return fail();
            }
            std::memcpy(bytes_.data() + pos_, buffer, count);
            pos_ += count;
        }
        if (numBytesWritten != nullptr) *numBytesWritten = numBytes;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API seek(Steinberg::int64 pos, Steinberg::int32 mode,
                                       Steinberg::int64* result) override {
        Steinberg::int64 base = 0;
        if (mode == kIBSeekSet) base = 0;
        else if (mode == kIBSeekCur) base = static_cast<Steinberg::int64>(pos_);
        else if (mode == kIBSeekEnd) base = static_cast<Steinberg::int64>(bytes_.size());
        else return Steinberg::kInvalidArgument;
        if ((pos > 0 && base > std::numeric_limits<Steinberg::int64>::max() - pos) ||
            (pos < 0 && base < std::numeric_limits<Steinberg::int64>::min() - pos))
            return Steinberg::kInvalidArgument;
        const Steinberg::int64 next = base + pos;
        if (next < 0) return Steinberg::kInvalidArgument;
        if (next > static_cast<Steinberg::int64>(maxBytes)) return fail();
        pos_ = static_cast<std::size_t>(next);
        if (result != nullptr) *result = next;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API tell(Steinberg::int64* pos) override {
        if (pos == nullptr) return Steinberg::kInvalidArgument;
        *pos = static_cast<Steinberg::int64>(pos_);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID id, void** obj) override {
        if (obj == nullptr) return Steinberg::kInvalidArgument;
        if (std::memcmp(id, Steinberg::IBStream::iid, sizeof(Steinberg::TUID)) == 0 ||
            std::memcmp(id, Steinberg::FUnknown::iid, sizeof(Steinberg::TUID)) == 0) {
            *obj = static_cast<Steinberg::IBStream*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1000; }
    Steinberg::uint32 PLUGIN_API release() override { return 1000; }

    const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }
    bool failed() const noexcept { return failed_; }

private:
    // Bound each private rollback copy. A failed snapshot must not be replayed.
    static constexpr std::size_t maxBytes = 64u * 1024u * 1024u;
    Steinberg::tresult fail() noexcept {
        failed_ = true;
        return Steinberg::kResultFalse;
    }
    bool failed_ = false;
    std::vector<std::uint8_t> bytes_;
    std::size_t pos_ = 0;
};

std::optional<unsigned> vst3StateStreams(const void* bytes, std::size_t size) {
    if (size == 0 || size > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return std::nullopt;
    const auto state = juce::AudioProcessor::getXmlFromBinary(bytes, static_cast<int>(size));
    if (!state || !state->hasTagName("VST3PluginState"))
        return std::nullopt;
    return (state->getChildByName("IComponent") ? 1U : 0U) |
           (state->getChildByName("IEditController") ? 2U : 0U);
}
}

std::vector<std::uint8_t> Vst3Device::saveState(const std::string& role) const {
    if (inst_ == nullptr || role != "chunk") return {};
    juce::MemoryBlock mb;
    {
        const ReactivationGate::Hold hold(gate_);
        inst_->getStateInformation(mb);
    }
    // JUCE omits a stream whose getState refused while still serializing the
    // wrapper. Preserve each stream in the last complete or loaded state.
    // An omitted stream with no prior data can be optional, including for an
    // entirely stateless plug-in, so its absence alone does not mean refusal.
    const auto streams = vst3StateStreams(mb.getData(), mb.getSize());
    if (!streams || (*streams & stateStreams_) != stateStreams_)
        return {};
    stateStreams_ = *streams;
    const auto* p = static_cast<const std::uint8_t*>(mb.getData());
    return std::vector<std::uint8_t>(p, p + mb.getSize());
}

bool Vst3Device::loadState(const std::string& role, const std::vector<std::uint8_t>& b) {
    if (audio::onAudioThread || inst_ == nullptr || role != "chunk") return false;
    if (b.empty() || b.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return false;
    const auto stateXml = juce::AudioProcessor::getXmlFromBinary(b.data(), static_cast<int>(b.size()));
    if (!stateXml || !stateXml->hasTagName("VST3PluginState")) return false;
    const auto* compEl = stateXml->getChildByName("IComponent");
    const auto* ctrlEl = stateXml->getChildByName("IEditController");
    juce::MemoryBlock compBytes;
    if (compEl != nullptr && !compBytes.fromBase64Encoding(compEl->getAllSubText())) return false;
    juce::MemoryBlock ctrlBytes;
    if (ctrlEl != nullptr && !ctrlBytes.fromBase64Encoding(ctrlEl->getAllSubText())) return false;
    const unsigned streams = (compEl != nullptr ? 1U : 0U) | (ctrlEl != nullptr ? 2U : 0U);

    // ADR-0142: muted, as our own setParam is (ADR-0124). A plugin handed
    // its state commonly answers with restartComponent(kParamValuesChanged),
    // and JUCE turns that -- synchronously, on this thread -- into a value
    // broadcast per changed parameter and a program-changed notification.
    // None of it is an edit: the op that caused this load is in the log.
    HostMutationScope mute(*this);
    if(!mute.admitted)return false;
    {
        const ReactivationGate::Hold hold(gate_);
        // When both IComponent and IEditController are reachable directly (single-component
        // VST3), flush JUCE's parameterDispatcher via an empty container first, snapshot
        // both available streams for rollback, then drive component + controller
        // streams once and check every tresult without calling handles_[i]->setValue().
        // When IEditController is private to JUCE (split-component VST3) or the processor is
        // a non-VST3 mock, hand the validated container to JUCE once.
        const ScopedVst3Controller ec(inst_.get());
        auto* comp = ec.component;
        if (comp != nullptr && ec.ptr != nullptr) {
            const juce::XmlElement emptyState("VST3PluginState");
            juce::MemoryBlock emptyEncoded;
            juce::AudioProcessor::copyXmlToBinary(emptyState, emptyEncoded);
            inst_->setStateInformation(emptyEncoded.getData(), static_cast<int>(emptyEncoded.getSize()));

            const auto accepted = [](Steinberg::tresult res) noexcept {
                return res == Steinberg::kResultOk || res == Steinberg::kNotImplemented;
            };
            Vst3MemoryWriteStream prevComp, prevCtrl;
            const bool havePrevComp = compEl && comp->getState(&prevComp) == Steinberg::kResultOk;
            const bool havePrevCtrl = (compEl || ctrlEl) && ec.ptr->getState(&prevCtrl) == Steinberg::kResultOk;
            if (prevComp.failed() || prevCtrl.failed()) return false;
            const auto rollback = [&] {
                if (havePrevComp) {
                    Vst3MemoryReadStream restoreComp(prevComp.bytes().data(), prevComp.bytes().size());
                    (void)comp->setState(&restoreComp);
                    Vst3MemoryReadStream restoreSync(prevComp.bytes().data(), prevComp.bytes().size());
                    (void)ec.ptr->setComponentState(&restoreSync);
                }
                if (havePrevCtrl) {
                    Vst3MemoryReadStream restoreCtrl(prevCtrl.bytes().data(), prevCtrl.bytes().size());
                    (void)ec.ptr->setState(&restoreCtrl);
                }
                return false;
            };
            if (compEl != nullptr) {
                Vst3MemoryReadStream compStream(compBytes.getData(), compBytes.getSize());
                if (!accepted(comp->setState(&compStream))) return rollback();
                Vst3MemoryReadStream syncStream(compBytes.getData(), compBytes.getSize());
                if (!accepted(ec.ptr->setComponentState(&syncStream))) return rollback();
            }
            if (ctrlEl != nullptr) {
                Vst3MemoryReadStream ctrlStream(ctrlBytes.getData(), ctrlBytes.getSize());
                if (!accepted(ec.ptr->setState(&ctrlStream))) return rollback();
            }
        } else {
            inst_->setStateInformation(b.data(), static_cast<int>(b.size()));
        }
        discardPendingPosted();
        invalidateMeasuredSilence();
    }
    stateStreams_ = streams;
    return true;
}

// SC-329: the plug-in's own programs and `.vstpreset` files, chosen by the user from the device's menu.
// Unmuted: the plug-in's state changes as the user's act, a capture boundary (`stateEpoch` moves), which
// the parameter glue records as one undo step, as a preset picked in the plug-in's own browser is.
std::vector<std::string> Vst3Device::programNames() const {
    std::vector<std::string> names;
    if (inst_ == nullptr) return names;
    const int count = inst_->getNumPrograms();
    if (count <= 1) return names; // JUCE reports one unnamed program for a plug-in that declares none
    names.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) names.push_back(inst_->getProgramName(i).toStdString());
    return names;
}

std::int32_t Vst3Device::currentProgram() const {
    if (!inst_ || inst_->getNumPrograms() <= 1) return -1;
    if (programSteps_ > 0) {
        const ScopedVst3Controller ec(inst_.get());
        if (const auto live = ec.read(caps_.programParam[0]))
            return static_cast<std::int32_t>(std::lround(*live * (inst_->getNumPrograms() - 1)));
    }
    return inst_->getCurrentProgram();
}

bool Vst3Device::selectProgram(std::int32_t index) {
    if (audio::onAudioThread || inst_ == nullptr || index < 0 || index >= inst_->getNumPrograms()) return false;
    // JUCE hands a program change to the controller and to its own process queue, which ADI's raw
    // process call never reads (ADR-0073, SC-310): every value the change moved is posted to the
    // processor here, the program parameter's among them.
    std::vector<double> before(handles_.size());
    {
        const ReactivationGate::Hold hold(gate_);
        const ScopedVst3Controller ec(inst_.get());
        const auto valueAt = [&](std::size_t i) {
            if (wireValid_[i] != 0)
                if (const auto live = ec.read(wireIds_[i])) return *live;
            return handles_[i] ? static_cast<double>(handles_[i]->getValue()) : 0.0;
        };
        for (std::size_t i = 0; i < handles_.size(); ++i) before[i] = valueAt(i);
        inst_->setCurrentProgram(index);
        discardPendingPosted();
        invalidateMeasuredSilence();
        for (std::size_t i = 0; i < handles_.size(); ++i) {
            const auto after = valueAt(i);
            if (after != before[i]) postToProcessor(i, after);
        }
    }
    auto signal = beginStateSignal();
    stateEpoch_.fetch_add(1, std::memory_order_release);
    return true;
}

bool Vst3Device::loadPresetFile(const std::string& path, std::string& error) {
    if (inst_ == nullptr) {
        error = "The plug-in is not loaded.";
        return false;
    }
    juce::MemoryBlock bytes;
    if (!juce::File(juce::String::fromUTF8(path.c_str())).loadFileAsData(bytes) || bytes.getSize() == 0) {
        error = "The preset file could not be read.";
        return false;
    }
    auto* client = inst_->getVST3Client();
    bool loaded = false;
    {
        const ReactivationGate::Hold hold(gate_);
        loaded = client != nullptr && client->setPreset(bytes);
        if (loaded) {
            discardPendingPosted();
            invalidateMeasuredSilence();
        }
    }
    if (!loaded) {
        error = "The plug-in did not take that preset file (a .vstpreset of another plug-in?).";
        return false;
    }
    // The state went to the component and the controller directly; the processor is the component.
    auto signal = beginStateSignal();
    stateEpoch_.fetch_add(1, std::memory_order_release);
    return true;
}

void* Vst3Device::rawComponent() const noexcept {
    if (inst_ == nullptr) return nullptr;
    if (const auto* c = inst_->getVST3Client()) return c->getIComponentPtr();
    return nullptr;
}

void Vst3Device::audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& d) {
    // ADR-0066. REPORT AND RETURN. Steinberg calls restartComponent from
    // whichever thread the plugin felt like, and recomputing the compensated
    // schedule here -- on that thread, while it waits -- is the bug the ADR
    // exists to prevent. A mode switch reports several times in milliseconds,
    // so the message thread coalesces these and republishes once.
    if (d.latencyChanged)
        latencyEpoch_.fetch_add(1, std::memory_order_release);
    if (d.latencyChanged || d.parameterInfoChanged || d.programChanged || d.nonParameterStateChanged)
        layoutCheckEpoch_.fetch_add(1, std::memory_order_release);
    if (d.parameterInfoChanged)
        titlesEpoch_.fetch_add(1, std::memory_order_release); // SC-332: read on the message thread
    if (d.parameterInfoChanged || d.programChanged || d.nonParameterStateChanged) {
        // ADR-0142: the answer to our own load or set is not a boundary.
        if (hostMutationOnCurrentThread()) mutedStateSignals_.fetch_add(1, std::memory_order_release);
        else {
            auto signal=beginStateSignal();
            if(hostMutations_.load(std::memory_order_acquire)!=0)reportCaptureFault();
            stateEpoch_.fetch_add(1, std::memory_order_release);
        }
    }
}

namespace detail {
ReactivationGate* vst3GateForTesting(Vst3Device& device) noexcept { return &device.gate_; }
}

}  // namespace adi::device
