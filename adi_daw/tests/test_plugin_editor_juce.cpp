// SPDX-License-Identifier: GPL-3.0-or-later
#include "juce/vst3_host.hpp"
#include "juce/editor_host_component.hpp"
#include <cstdio>

namespace {
using namespace adi::device;
struct Counts{int created=0,closed=0,processorClosed=0;bool badOrder=false;};
class Processor final:public juce::AudioPluginInstance {
public:
    explicit Processor(Counts& counts)
        : juce::AudioPluginInstance(BusesProperties()
              .withInput("In", juce::AudioChannelSet::stereo(), true)
              .withOutput("Out", juce::AudioChannelSet::stereo(), true)
              .withOutput("Aux", juce::AudioChannelSet::stereo(), false)),
          counts_(counts) {}
    bool isBusesLayoutSupported(const BusesLayout&)const override{return true;}
    ~Processor()override{counts_.badOrder=getActiveEditor()!=nullptr;++counts_.processorClosed;}
    const juce::String getName()const override{return "Editor fixture";}
    void fillInPluginDescription(juce::PluginDescription& description)const override {description.name=getName();description.pluginFormatName="VST3";}
    void prepareToPlay(double,int)override{}
    void releaseResources()override{}
    void processBlock(juce::AudioBuffer<float>&,juce::MidiBuffer&)override{}
    double getTailLengthSeconds()const override{return tailSeconds;}
    double tailSeconds=0.0;
    bool acceptsMidi()const override{return false;}
    bool producesMidi()const override{return false;}
    int getNumPrograms()override{return 1;}
    int getCurrentProgram()override{return 0;}
    void setCurrentProgram(int)override{}
    const juce::String getProgramName(int)override{return {};}
    void changeProgramName(int,const juce::String&)override{}
    void getStateInformation(juce::MemoryBlock&)override{}
    void setStateInformation(const void*,int)override{}
    bool hasEditor()const override{return enabled;}
    class Editor final:public juce::AudioProcessorEditor {
    public:
        Editor(Processor& owner,Counts& counts,int width,int height):juce::AudioProcessorEditor(owner),counts_(counts) {
            ++counts_.created;setResizable(true,false);setResizeLimits(160,90,900,700);setSize(width,height);
        }
        ~Editor()override{++counts_.closed;}
    private:Counts& counts_;
    };
    juce::AudioProcessorEditor* createEditor()override{return refuse?nullptr:new Editor(*this,counts_,editorWidth,editorHeight);}
    bool enabled=true,refuse=false;
    int editorWidth=640,editorHeight=360;
private:Counts& counts_;
};
}

bool runPluginEditorJuceTests() {
    int checks=0,failures=0;
    auto check=[&](bool ok,const char* message){++checks;if(!ok){++failures;std::printf("FAIL editor JUCE: %s\n",message);}};
    {
        Counts shapeCounts;
        auto layoutProc = std::make_unique<Processor>(shapeCounts);
        auto* rawLayout = layoutProc.get();
        Vst3Device shaped(std::move(layoutProc), DeviceIdentity{});
        shaped.prepare(48000.0, 64);
        const auto shapeBefore = shaped.shapeEpoch();
        const auto activationsBefore = shaped.activations();
        check(shaped.tailSamples() == 0, "initial VST3 tail is 0 samples");
        rawLayout->tailSeconds = 2.0;
        // Change per-bus layout while keeping total output channels equal (2+0 -> 1+1)
        // so preparationShapeEpoch() must hash per-bus widths, not only total channels.
        if (auto* mainOut = rawLayout->getBus(false, 0))
            (void)mainOut->setCurrentLayout(juce::AudioChannelSet::mono());
        if (auto* auxOut = rawLayout->getBus(false, 1)) {
            (void)auxOut->setCurrentLayout(juce::AudioChannelSet::mono());
            (void)auxOut->enable(true);
        }
        rawLayout->updateHostDisplay(
            juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
        shaped.pumpMainThread();
        check(shaped.tailSamples() == 96000,
              "audioProcessorChanged refreshes VST3 tailSamples on pumpMainThread");
        check(shaped.shapeEpoch() > shapeBefore,
              "live VST3 bus layout change advances shapeEpoch so DeviceHost rebuilds");
        shaped.prepare(48000.0, 64);
        check(shaped.activations() == activationsBefore + 1,
              "rebuild after sum-preserving VST3 bus layout change reactivates and re-prepares audio buses");
    }
    Counts counts;
    auto processor=std::make_unique<Processor>(counts);auto* raw=processor.get();
    auto device=std::make_unique<Vst3Device>(std::move(processor),DeviceIdentity{});
    std::string error;
    raw->enabled=false;
    check(!device->createEditor(EditorMode::Hosted,error) && !error.empty(),"headless VST3 refuses cleanly");
    raw->enabled=true;raw->refuse=true;
    check(!device->createEditor(EditorMode::Hosted,error) && !error.empty(),"plugin refusal has a reason");
    raw->refuse=false;
    check(!device->createEditor(EditorMode::Floating,error),"VST3 uses hosted component mode");
    auto component=createEditorComponent(*device,error);
    check(component && error.empty() && counts.created==1,"factory creates one JUCE editor");
    if(!component)return false;
    check(!createEditorComponent(*device,error) && component->editor()->valid(),"duplicate floating content cannot steal or close existing editor");
    auto editor=component->editor();
    check(raw->getActiveEditor()==editor->component(),"JUCE active editor is registered");
    check(component->getWidth()==640 && component->getHeight()==360,"floating content starts at plugin's own size");
    check(component->nativeParent().isOpaque(),
          "a native editor's parent window is opaque, never a see-through layered window (SC-322)");
    check(editor->component()->getParentComponent()==component.get(),"same editor component is placed in floating content");
    check(device->createEditor(EditorMode::Hosted,error)==editor && counts.created==1,"second open shares current editor lease");
    editor->component()->setSize(700,400);
    check(component->getWidth()==700 && component->getHeight()==400,"plugin initiated resize updates wrapper immediately");
    component->setSize(1100,800);
    check(component->getWidth()==900 && component->getHeight()==700,"host resize obeys plugin constrainer");
    check(editor->hide() && !editor->visible() && editor->show() && editor->visible(),"visibility maps to JUCE component");
    {
        // walk-A A6: FloatingHost puts the wrapper in its window with setContentNonOwned, which makes it
        // visible before it has a parent. The plug-in's component must stay visible, or JUCE's VST3 window
        // never sees isShowing() turn true and never attaches the plug-in's view: a blank window.
        juce::DocumentWindow window("A6",juce::Colours::black,0,false);
        window.setContentNonOwned(component.get(),true);
        check(editor->visible(),"editor stays visible when its wrapper becomes a window's content");
        window.setVisible(true);window.setVisible(false);component->setVisible(false);component->setVisible(true);
        check(editor->visible(),"editor stays visible through its window's and wrapper's hide and show");
        window.clearContentComponent();
    }
    component.reset();
    check(!editor->valid() && raw->getActiveEditor()==nullptr && counts.closed==1,"wrapper close unregisters active editor before deleting it");
    component=createEditorComponent(*device,error);
    check(component && counts.created==2,"editor reopens on same processor");
    editor=component->editor();device.reset();component->frame();
    check(!editor->valid() && !component->isVisible() && counts.closed==2 && counts.processorClosed==1 && !counts.badOrder,
          "device removal closes editor before processor and leaves safe wrapper/lease");
    component.reset();editor->close();check(counts.closed==2,"retained wrapper destruction never double deletes editor");
    {
        Counts zeroCounts;
        auto zeroProc=std::make_unique<Processor>(zeroCounts);auto* rawZero=zeroProc.get();
        Vst3Device zeroDevice(std::move(zeroProc),DeviceIdentity{});
        std::string zeroErr;
        rawZero->editorWidth=0;rawZero->editorHeight=0;
        check(!zeroDevice.createEditor(EditorMode::Hosted,zeroErr) && !zeroErr.empty() &&
              rawZero->getActiveEditor()==nullptr && zeroCounts.created==1 && zeroCounts.closed==1,
              "zero-sized VST3 editor is refused, unregistered, and destroyed cleanly");
        rawZero->editorWidth=640;rawZero->editorHeight=360;
        auto zeroComp=createEditorComponent(zeroDevice,zeroErr);
        check(zeroComp && zeroErr.empty(),"valid VST3 editor opens after zero-size refusal");
        if(zeroComp) {
            auto zeroEd=zeroComp->editor();
            zeroEd->component()->setSize(700,400);
            zeroEd->component()->setSize(0,0);
            std::string dupErr;
            check(!createEditorComponent(zeroDevice,dupErr) && zeroEd->valid(),
                  "duplicate open while live editor transiently reports zero size refuses without closing it");
            zeroComp->frame();
            check(zeroComp->getWidth()==700 && zeroComp->getHeight()==400,
                  "transient zero size never collapses open editor window");
            if(auto* juceEd=dynamic_cast<juce::AudioProcessorEditor*>(zeroEd->component()))
                juceEd->setResizable(false,false);
            zeroComp->resized();
            check(zeroComp->getWidth()==700 && zeroComp->getHeight()==400,
                  "host resize while editor reports zero size never collapses open editor window");
        }
    }
    std::printf("JUCE editor: %d checks, %d failures\n",checks,failures);
    return failures==0;
}
