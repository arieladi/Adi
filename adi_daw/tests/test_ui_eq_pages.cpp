// SPDX-License-Identifier: AGPL-3.0-or-later
// Native EQ presentation using synthetic descriptors and a software-only peer.
// No native window, desktop input, audio device or reference plug-in is used.
#include "../src/juce/ui_shell.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/history.hpp"
#include "juce/builtin_host.hpp"
#include <cmath>
#include "temp_directory.hpp"
#include "ui_fake_peer.hpp"
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using namespace adi;
using namespace adi::ui;
namespace {
int checks = 0, failures = 0;
void check(bool okay, const char *what) {
    ++checks;
    if (!okay) { ++failures; std::printf("FAIL %s\n", what); }
}
DevicePanelData eqData(std::int64_t id, bool plugin = false) {
    DevicePanelData data;
    data.id = id; data.track = 2; data.chain = 22; data.instance = 91;
    data.available = true; data.name = "EQ"; data.uid = "org.adidaw.mix.eq"; data.plugin = plugin;
    const auto add = [&](std::string parameter, std::int32_t band, const char *section, const char *name, bool writable) {
        data.declared.push_back({parameter, name, writable, writable});
        panel::Record record;
        record.id = parameter; record.name = name; record.playing = record.stored = .25; record.text = "Current value";
        data.records.push_back(record); data.defaults[parameter] = .25;
        data.parameterGroups[parameter] = {"eq", "EQ", false, band, section, name};
    };
    for (int i = 0; i < 10; ++i) add("global-" + std::to_string(i), -1, "global", "Global", true);
    for (std::int32_t band = 0; band < 24; ++band)
        for (int field = 0; field < 30; ++field) {
            const char *section = field < 8 ? "basic" : field < 17 ? "dynamics" : field < 26 ? "detector" : "spectral";
            const char *name = field < 8 ? "Basic" : field < 17 ? "Dynamics" : field < 26 ? "Detector" : "Spectral";
            add("band-" + std::to_string(band) + "-" + std::to_string(field), band, section, name, field != 17);
            auto &record = data.records.back();
            if (field == 1) {
                record.shape = panel::Shape::Menu; record.stepCount = 11; record.playing = record.stored = .2;
                record.choiceLabels = {"Bell", "Low Shelf", "High Cut", "High Shelf", "Low Cut", "Notch",
                                       "Band Pass", "Tilt Shelf", "Flat Tilt", "All Pass", "Flat Gain"};
            } else if (field == 2) {
                record.shape = panel::Shape::Menu; record.stepCount = 3; record.choiceLabels = {"First", ""};
            }
        }
    // Simulate the ordinary default-panel threshold. Native pages must remain
    // usable without silently relying on the first 64 descriptor ordinals.
    data.resolved.modifiableCount = data.declared.size(); data.resolved.showsConfigureHint = true;
    return data;
}
DevicePanelData combinedData(std::int64_t id) {
    auto data = eqData(id);
    const auto add = [&](std::string parameter, const char *group, const char *name, bool enable,
                         std::int32_t band = -1, const char *section = "", const char *sectionName = "") {
        data.declared.push_back({parameter, name, true, true});
        panel::Record record; record.id = parameter; record.name = name;
        record.playing = record.stored = enable ? (std::string(group) == "eq" ? 1. : 0.) : .25;
        record.text = "Synthetic value";
        data.records.push_back(record); data.defaults[parameter] = record.playing;
        const auto groupName = std::string(group) == "eq" ? "EQ" : std::string(group) == "focus" ? "Focus" : "Carve";
        data.parameterGroups[parameter] = {group, groupName, enable, band, section, sectionName};
    };
    add("eq-enable", "eq", "EQ enabled", true);
    add("carve-enable", "carve", "Carve enabled", true);
    add("carve-amount", "carve", "Amount", false);
    add("carve-attack", "carve", "Attack", false);
    add("carve-release", "carve", "Release", false);
    add("focus-enable", "focus", "Focus enabled", true);
    add("focus-wet", "focus", "Wet", false, -1, "global", "Global");
    for (std::int32_t node = 0; node < 10; ++node) {
        const auto base = "node-" + std::to_string(node);
        add(base + "-frequency", "focus", "Frequency", false, node, "basic", "Basic");
        add(base + "-q", "focus", "Q", false, node, "basic", "Basic");
        add(base + "-threshold", "focus", "Threshold", false, node, "detector", "Detector");
    }
    return data;
}
struct Event { std::int64_t device; std::string parameter; engine::ParamEventKind kind; double value; std::uint64_t instance; };
void plottedGestures(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto doc = ProjectDocument::open(directory / "curve-handles.adi", true, device::withBuiltinDevices(), error);
    check(doc && doc->addMixFunction(mix::Function::Eq, 2), "graph fixture inserts real native EQ");
    if (!doc) return;
    doc->tick(0);
    const auto initial = doc->parameterFeed().current();
    const auto found = std::find_if(initial->begin(), initial->end(), [](const auto &p) { return p.uid == "org.adidaw.mix.eq"; });
    if (found == initial->end()) { check(false, "graph fixture publishes real device"); return; }
    const auto id = found->id;
    doc->setParameterDemand(doc.get(), {id});
    using K = engine::ParamEventKind;
    const auto apply = [&](const std::string &parameter, K kind, double v) {
        return doc->parameterGestureExpected(id, parameter, kind, v, found->runtime, found->instance);
    };
    check(apply("34", K::Begin, 0) && apply("34", K::Value, 1) && apply("34", K::End, 1), "Band 2 enabled");
    doc->tick(1);
    const auto live = doc->parameterFeed().current();
    const auto shown = std::find_if(live->begin(), live->end(), [id](const auto &p) { return p.id == id; });
    if (shown == live->end()) { check(false, "enabled band published"); return; }
    AdiRootComponent root(doc->view(), doc->ops(), doc->mailbox(), commands, doc->views(), doc->sessionState(), "nodes");
    DevicePanelView card(root.devices, *shown, true);
    bool valid = true;
    card.targetValid = [&] { return valid; };
    card.parameterGesture = apply;
    card.setSize(480, 246);
    const auto graph = card.eqPreviewBounds();
    const float x = graph.getX() + graph.getWidth() * std::log(100.f) / std::log(3000.f);
    const juce::Point<float> point{x, graph.getCentreY()};
    check(card.title.isTransformed() && graph.getX() > static_cast<float>(card.enabled.getRight()),
          "the turned title and activator share a rail beside the EQ graph");
    juce::Image grid(juce::Image::RGB, card.getWidth(), card.getHeight(), true,
                     juce::SoftwareImageType{});
    {
        juce::Graphics graphics(grid);
        card.paint(graphics);
    }
    const int decadeX = juce::roundToInt(x);
    check(grid.getPixelAt(decadeX, 30) != grid.getPixelAt(decadeX + 3, 30),
          "the Stack EQ paints frequency decades at the same log positions as its nodes");
    check(card.pressEqGraph(point) && card.selectedFunctionBand() == 1, "plotted handle selects its actual band");
    const auto gain = point.translated(15.f, 6.f), frequency = point.translated(15.f, -6.f);
    check(card.pressEqGraph(gain) && card.dragEqHandle(gain.translated(20.f, -4.f)) &&
          card.dragEqHandle(gain.translated(30.f, -12.f)), "dB handle accepts a continuous drag");
    card.releaseEqHandle();
    auto real = [&](const std::string &p) { return doc->session().instanceFor(id)->getParam(p).real; };
    check(std::abs(real("39") - 12.f * 36.f / graph.getHeight()) < .001 && std::abs(real("38") - 1000.) < .001 &&
          std::abs(real("14")) < .001, "gain handle edits only its band and axis");
    const auto undoGain = doc->ops().undo();
    const bool gainSynced = doc->synchronise();
    doc->tick(2);
    check(undoGain.ok && gainSynced && std::abs(real("39")) < .001 && real("34") == 2,
          "one undo restores the whole dB drag and keeps band enabled");
    check(card.pressEqGraph(frequency) && card.dragEqHandle(frequency.translated(10.f, 10.f)) &&
          card.dragEqHandle(frequency.translated(25.f, 20.f)), "Hz handle accepts a continuous drag");
    card.releaseEqHandle();
    check(std::abs(real("38") - 1000. * std::pow(3000., 25. / graph.getWidth())) < .01 && std::abs(real("39")) < .001,
          "frequency drag follows the display log scale and authored parameter mapping");
    const auto undoFrequency = doc->ops().undo();
    const bool frequencySynced = doc->synchronise();
    doc->tick(3);
    check(undoFrequency.ok && frequencySynced && std::abs(real("38") - 1000.) < .01,
          "one undo restores the frequency drag");
    check(card.pressEqGraph(gain), "a new gesture acquires the original target");
    valid = false;
    check(!card.dragEqHandle(gain.translated(0.f,-10.f)) && std::abs(real("39")) < .001,
          "invalidation rejects further movement");
    card.releaseEqHandle(); valid = true;
    card.setSize(480, 52);
    check(!card.pressEqGraph({x, 30.f}), "summary thumbnail never acquires a node gesture");

    card.setSize(480, 246);
    std::shared_ptr<const gesture::OwnerToken> pairOwner;
    int pairValueMoves = 0;
    card.parameterPairGesture = [&](const engine::ParameterPair &values, engine::ParameterPairEvent event) {
        if (event == engine::ParameterPairEvent::Value) ++pairValueMoves;
        return doc->parameterPairGestureExpected(id, values, event, found->runtime, found->instance, pairOwner);
    };
    for (const auto handle : {gain, frequency, point}) {
        const auto head = History(doc->store()).head();
        check(card.pressEqGraph(handle) && card.dragEqHandle(handle.translated(20.f, -12.f)) &&
                  (std::abs(real("38") - 1000.) > .01 || std::abs(real("39")) > .001),
              "each EQ handle previews at least one real parameter");
        check(card.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)) && !pairOwner &&
                  std::abs(real("38") - 1000.) < .01 && std::abs(real("39")) < .001,
              "Escape restores both coordinates on single and paired EQ handles");
        check(!card.dragEqHandle(handle.translated(30.f, -16.f)), "no EQ move after Escape");
        card.releaseEqHandle();
        check(History(doc->store()).head() == head && std::abs(real("38") - 1000.) < .01 &&
                  std::abs(real("39")) < .001, "late EQ release writes no parameter or Undo step");
    }
    pairValueMoves = 0;
    check(card.pressEqGraph(point) && pairOwner &&
              card.dragEqHandle(point.translated(20.f, -12.f)),
          "dragging the band itself previews Frequency and Gain under one owner");
    check(std::abs(real("38") - 1000. * std::pow(3000., 20. / graph.getWidth())) < .01 &&
              std::abs(real("39") - 12.f * 36.f / graph.getHeight()) < .001 && std::abs(real("14")) < .001,
          "a diagonal drag edits both coordinates of the selected band only");
    card.releaseEqHandle();
    const bool committed = !pairOwner && doc->synchronise();
    const auto undo = doc->ops().undo();
    doc->tick(1);
    check(committed && undo.ok && std::abs(real("38") - 1000.) < .01 && std::abs(real("39")) < .001,
          "one Undo restores both coordinates of the diagonal gesture");

    // SC-455: mouseUp past the last drag event updates both EQ preview axes in one Undo step,
    // while a stationary release sends no duplicate move.
    const auto mouse = [&](juce::Point<float> from, juce::Point<float> at, juce::ModifierKeys mods, bool dragged) {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent{juce::Desktop::getInstance().getMainMouseSource(), at, mods, 1.f, 0.f, 0.f, 0.f, 0.f,
                                &card, &card, now, from, now, 1, dragged};
    };
    const auto mid = point.translated(12.f, -6.f), release = point.translated(24.f, -12.f);
    pairValueMoves = 0;
    card.mouseDown(mouse(point, point, juce::ModifierKeys::leftButtonModifier, false));
    card.mouseDrag(mouse(point, mid, juce::ModifierKeys::leftButtonModifier, true));
    card.mouseUp(mouse(point, release, {}, true));
    const bool releaseCommitted = !pairOwner && doc->synchronise();
    check(releaseCommitted && pairValueMoves == 2 &&
              std::abs(real("38") - 1000. * std::pow(3000., 24. / graph.getWidth())) < .01 &&
              std::abs(real("39") - 12.f * 36.f / graph.getHeight()) < .001,
          "SC-455: releasing an EQ preview drag beyond the last move updates both axes");
    const auto undoRelease = doc->ops().undo();
    doc->tick(1);
    check(undoRelease.ok && doc->synchronise() && std::abs(real("38") - 1000.) < .01 && std::abs(real("39")) < .001,
          "SC-455: one Undo restores an EQ preview drag finished on mouse release");
    pairValueMoves = 0;
    card.mouseDown(mouse(point, point, juce::ModifierKeys::leftButtonModifier, false));
    card.mouseDrag(mouse(point, mid, juce::ModifierKeys::leftButtonModifier, true));
    card.mouseUp(mouse(point, mid, {}, true));
    check(!pairOwner && doc->synchronise() && pairValueMoves == 1 &&
              std::abs(real("38") - 1000. * std::pow(3000., 12. / graph.getWidth())) < .01 &&
              std::abs(real("39") - 6.f * 36.f / graph.getHeight()) < .001,
          "SC-455: a stationary EQ preview release sends no duplicate movement");
    check(doc->ops().undo().ok && doc->synchronise(), "SC-455: undo stationary EQ preview drag");
    doc->tick(1);

    check(card.pressEqGraph(point) && card.dragEqHandle(point.translated(6.f, 6.f)),
          "the next direct drag acquires a fresh paired owner");
    valid = false;
    check(!card.dragEqHandle(point.translated(10.f, 9.f)) && !pairOwner &&
              doc->synchronise() && std::abs(real("38") - 1000.) < .01 && std::abs(real("39")) < .001,
          "invalidating a held card cancels the paired preview and restores both values");
    valid = true;
}
void exercise(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "eq-pages.adi", true, {}, error);
    check(document != nullptr, "presentation fixture opens without a host");
    if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "eq-pages");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800); peer.setVisible(true); peer.addToDesktop(0); peer.addAndMakeVisible(root);
    check(dynamic_cast<UiFakePeer *>(peer.getPeer()), "component uses the software peer");
    auto publication = std::make_shared<ParameterPublication>(); publication->push_back(eqData(40));
    auto &strip = root.devices;
    strip.setVisible(true); strip.publication = [&] { return publication; };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &, std::uint64_t instance) {
        return std::any_of(publication->begin(), publication->end(), [&](const auto &data) {
            return data.id == id && data.instance == instance && data.available;
        });
    };
    std::vector<Event> events;
    strip.guardedGesture = [&](std::int64_t id, const std::string &parameter, engine::ParamEventKind kind,
                                double value, const engine::DeviceRuntimeToken &, std::uint64_t instance) {
        events.push_back({id, parameter, kind, value, instance}); return true;
    };
    int actions = 0;
    strip.submit = [&](const std::string &, Payload) { ++actions; return true; };
    strip.frame(2);
    auto *panel = strip.panels.front().get();
    const auto findControl = [&](const std::string &id) -> ParameterControl * {
        const auto at = std::find_if(panel->controls.begin(), panel->controls.end(), [&](const auto &control) { return control->parameter == id; });
        return at == panel->controls.end() ? nullptr : at->get();
    };
    check(publication->front().declared.size() == 730 && panel->controls.size() == 8 && panel->functionBand.getNumItems() == 24,
          "730 descriptors construct only one basic band while all 24 bands remain reachable");
    check(panel->parameterPages.size() == 1 && panel->parameterPages[0].id == "eq",
          "native EQ only presents its available processing page before keyed stages are admitted");
    check(!panel->configureButton.isVisible() && panel->selectedFunctionSection() == "basic" &&
              panel->selectedFunctionBand() == 0 && panel->functionSection.getNumItems() == 5,
          "native EQ uses explicit band and section selectors instead of generic Configure");
    const auto *shape = findControl("band-0-1");
    check(shape && shape->menu.getItemText(0) == "Bell" && shape->menu.getItemText(2) == "High Cut" &&
              shape->menu.getSelectedId() == 3 && shape->menu.getText() == "High Cut",
          "named shape choices identify the current selected value without displaying ordinal numbers");
    const auto *partialLabels = findControl("band-0-2");
    check(partialLabels && partialLabels->menu.getItemText(0) == "First" && partialLabels->menu.getItemText(1) == "2" &&
              partialLabels->menu.getItemText(2) == "3", "missing or empty choice labels retain the ordinary numeric fallback");
    check(panel->chooseFunctionBand(23) && findControl("band-23-0") && panel->controls.size() == 8,
          "last band is available beyond the aggregate 64-control threshold");
    check(panel->controlsMatch(publication->front()), "STACK validates the visible EQ control set rather than all descriptor ordinals");
    auto changed = publication->front();
    std::erase_if(changed.records, [](const auto &record) { return record.id == "band-23-0"; });
    check(!panel->controlsMatch(changed), "removing a displayed field invalidates the held inline control set");
    check(!panel->chooseFunctionBand(24) && !panel->chooseFunctionBand(-1) && !panel->chooseFunctionSection("absent"),
          "invalid presentation selections cannot alias a different band or section");
    check(events.empty() && actions == 0, "selection alone sends no parameter, state or journal writes");
    auto *shapeEdit = findControl("band-23-1");
    shapeEdit->menu.setSelectedId(5, juce::sendNotificationSync);
    check(events.size() == 3 && events[0].kind == engine::ParamEventKind::Begin && events[1].parameter == "band-23-1" &&
              events[1].value == .4 && events[2].kind == engine::ParamEventKind::End,
          "named menu choices preserve normalized step order and one common balanced gesture");
    events.clear();
    publication = std::make_shared<ParameterPublication>(*publication);
    for (auto &record : publication->front().records)
        if (record.id == "band-23-1") record.choiceLabels[2] = "High Cut revised";
    strip.frame(2);
    check(findControl("band-23-1")->menu.getItemText(2) == "High Cut revised" &&
              findControl("band-23-1")->menu.getSelectedId() == 3 && events.empty(),
          "label refresh updates a retained control and selected choice without a parameter write");
    auto *control = findControl("band-23-0");
    if (!control) return;
    const auto delayed = control->parameterGesture;
    control->slider.onDragStart(); control->slider.setValue(.6, juce::sendNotificationSync);
    panel->chooseFunctionBand(0);
    check(events.size() == 3 && events.back().parameter == "band-23-0" && events.back().kind == engine::ParamEventKind::Cancel &&
              events.back().value == .6, "band selection cancels the exact held parameter at its last accepted value");
    check(!delayed("band-23-0", engine::ParamEventKind::Value, .9), "a disposed band control cannot resume a delayed value");
    panel->chooseFunctionBand(23); control = findControl("band-23-0");
    control->slider.onDragStart();
    check(!delayed("band-23-0", engine::ParamEventKind::End, .9), "a disposed control cannot end a newly acquired same-id gesture");
    control->slider.onDragEnd();
    check(events.size() == 5 && events.back().kind == engine::ParamEventKind::End,
          "replacement control keeps a balanced independent gesture");
    events.clear();
    check(panel->chooseFunctionSection("global") && panel->controls.size() == 10 && findControl("global-9") && !panel->functionBand.isEnabled(),
          "global controls stay accessible without duplicating them on every band section");
    check(panel->chooseFunctionSection("detector") && panel->controls.size() == 9 && findControl("band-23-17") &&
              !findControl("band-23-17")->isEnabled(), "unsupported linked edit remains visible at its real value but read-only");
    findControl("band-23-17")->slider.onDragStart();
    check(events.empty(), "read-only detector field cannot claim a working edit gesture");
    for (const auto *page : {"carve", "focus"}) {
        check(!panel->chooseParameterPage(page) && panel->controls.size() == 9 &&
                  panel->functionBand.isVisible() && panel->functionSection.isVisible(),
              "a stage without enabled routed processing has no selectable placeholder page");
        check(!panel->setParameterPageEnabled(page, true) && events.empty() && actions == 0,
              "deferred page cannot enable fake processing or apply an analysis result");
    }
    panel->chooseParameterPage("eq");
    check(panel->selectedFunctionBand() == 23 && panel->selectedFunctionSection() == "detector" && panel->controls.size() == 9,
          "refusing unavailable pages preserves the chosen band and section");
    const auto hydrated = publication;
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->front().records.clear(); publication->front().declared.clear();
    publication->front().defaults.clear(); publication->front().parameterGroups.clear();
    strip.frame(2);
    check(panel->controls.empty() && panel->selectedFunctionBand() == 23 && panel->selectedFunctionSection() == "detector",
          "a metadata-only offscreen row retains its runtime's selected band and section");
    publication = hydrated; strip.frame(2);
    check(panel->controls.size() == 9 && panel->selectedFunctionSection() == "detector",
          "renewed parameter demand restores the selected controls without a processing edit");
    publication = std::make_shared<ParameterPublication>(*publication);
    std::reverse(publication->front().records.begin(), publication->front().records.end());
    std::reverse(publication->front().declared.begin(), publication->front().declared.end());
    strip.frame(2);
    check(strip.panels.front().get() == panel && panel->selectedFunctionBand() == 23 && panel->selectedFunctionSection() == "detector" &&
              findControl("band-23-25") && panel->controls.size() == 9,
          "descriptor reorder and refreshed publication preserve stable band identity");
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->insert(publication->begin(), eqData(41, true));
    strip.frame(2);
    check(strip.panels.size() == 2 && strip.panels[1].get() == panel && panel->selectedFunctionBand() == 23 &&
              panel->selectedFunctionSection() == "detector", "adding an adjacent device retains native EQ presentation identity");
    auto *ordinary = strip.panels[0].get();
    check(!ordinary->nativeFunction() && ordinary->parameterPages.size() == 1 && ordinary->controls.empty() &&
              !ordinary->functionBand.isVisible() && ordinary->configureButton.isVisible(),
          "ordinary plug-in UID coincidence keeps generic Configure and no native EQ band UI or deferred pages");
    events.clear(); control = findControl("band-23-25"); control->slider.onDragStart();
    publication = std::make_shared<ParameterPublication>(*publication);
    std::reverse(publication->begin(), publication->end()); strip.frame(2);
    check(strip.panels.front().get() == panel && events.size() == 2 && events.back().kind == engine::ParamEventKind::Cancel &&
              events.back().parameter == "band-23-25" && events.back().instance == 91,
          "chain reorder keeps selection and closes the exact retained edit owner");
    check(panel->selectedFunctionBand() == 23 && panel->selectedFunctionSection() == "detector" && actions == 0,
          "chain reorder never changes processing through presentation state");
    events.clear();
    publication = std::make_shared<ParameterPublication>(*publication); ++publication->front().instance;
    check(!panel->chooseFunctionBand(0) && !panel->chooseParameterPage("carve") && events.empty(),
          "stale runtime selection refuses delayed presentation callbacks");
    strip.frame(2);
    check(strip.panels.front()->selectedFunctionBand() == 0 && strip.panels.front()->selectedFunctionSection() == "basic",
          "a new runtime begins a fresh presentation instead of inheriting another instance's selection");
    peer.removeChildComponent(&root); peer.removeFromDesktop();
}
void groupSelections(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "function-groups.adi", true, {}, error);
    check(document != nullptr, "group fixture opens without a host"); if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "function-groups");
    root.setSize(1200, 800);
    UiPeerRoot peer; peer.setSize(1200, 800); peer.setVisible(true); peer.addToDesktop(0); peer.addAndMakeVisible(root);
    auto publication = std::make_shared<ParameterPublication>(); publication->push_back(combinedData(70));
    auto &strip = root.devices; strip.setVisible(true); strip.publication = [&] { return publication; };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &, std::uint64_t instance) {
        return publication->front().id == id && publication->front().instance == instance;
    };
    std::vector<Event> events; int actions = 0; bool changePageOnCancel = false;
    DevicePanelView *panel = nullptr;
    strip.guardedGesture = [&](std::int64_t id, const std::string &parameter, engine::ParamEventKind kind,
                                double value, const engine::DeviceRuntimeToken &, std::uint64_t instance) {
        events.push_back({id, parameter, kind, value, instance});
        if (changePageOnCancel && kind == engine::ParamEventKind::Cancel) {
            changePageOnCancel = false; panel->chooseParameterPage("eq");
        }
        return true;
    };
    strip.submit = [&](const std::string &, Payload) { ++actions; return true; };
    strip.frame(2); panel = strip.panels.front().get();
    const auto find = [&](const std::string &parameter) -> ParameterControl * {
        const auto at = std::find_if(panel->controls.begin(), panel->controls.end(), [&](const auto &c) { return c->parameter == parameter; });
        return at == panel->controls.end() ? nullptr : at->get();
    };
    check(panel->parameterPages.size() == 3 && panel->parameterPages[0].id == "eq" &&
          panel->parameterPages[1].id == "carve" && panel->parameterPages[2].id == "focus" &&
          std::all_of(panel->parameterPages.begin(), panel->parameterPages.end(), [](const auto &page) {
              return page.unavailableReason.empty() && !page.enableParameter.empty();
          }), "real group metadata replaces placeholders without duplicate pages or invented unavailable status");
    panel->chooseFunctionBand(23); panel->chooseFunctionSection("spectral");
    check(panel->chooseParameterPage("focus") && panel->functionBand.getNumItems() == 10 &&
          panel->functionBand.getItemText(9) == "Node 10" && panel->selectedFunctionBand() == 0 &&
          panel->selectedFunctionSection() == "basic" && panel->controls.size() == 2 && find("node-0-frequency"),
          "Focus begins with its own ten-node metadata rather than EQ's band and section selection");
    check(!panel->chooseFunctionBand(23) && panel->chooseFunctionBand(9) && panel->chooseFunctionSection("detector") &&
          panel->controls.size() == 1 && find("node-9-threshold"), "Focus node and section choices expose only their own stable fields");
    check(panel->chooseParameterPage("carve") && panel->controls.size() == 3 && find("carve-amount") &&
          !panel->functionBand.isVisible() && !panel->functionSection.isVisible() && panel->selectedFunctionSection().empty(),
          "Carve's global metadata survives an EQ or Focus section without inheriting hidden node filters");
    panel->chooseParameterPage("eq");
    check(panel->selectedFunctionBand() == 23 && panel->selectedFunctionSection() == "spectral" &&
          panel->functionBand.getNumItems() == 24 && panel->controls.size() == 4 && find("band-23-29"),
          "returning to EQ restores its own band and section independently");
    panel->chooseParameterPage("focus");
    check(panel->selectedFunctionBand() == 9 && panel->selectedFunctionSection() == "detector" &&
          panel->functionBand.getNumItems() == 10 && find("node-9-threshold") && events.empty() && actions == 0,
          "returning to Focus restores its node with no parameter, state or journal writes");
    auto *held = find("node-9-threshold"); const auto late = held->parameterGesture;
    held->slider.onDragStart(); held->slider.setValue(.7, juce::sendNotificationSync);
    panel->chooseParameterPage("carve");
    check(events.size() == 3 && events.back().parameter == "node-9-threshold" &&
          events.back().kind == engine::ParamEventKind::Cancel && events.back().value == .7 &&
          !late("node-9-threshold", engine::ParamEventKind::Value, .9),
          "group change cancels the exact held node and rejects a delayed disposed-control value");
    events.clear(); panel->chooseParameterPage("focus"); panel->chooseFunctionSection("global");
    check(panel->controls.size() == 1 && find("focus-wet") && !panel->functionBand.isEnabled(),
          "global Focus fields use their own section and disable the irrelevant node selector");
    panel->chooseFunctionSection("detector");
    panel->setParameterPageEnabled("focus", true); panel->setParameterPageEnabled("eq", false);
    check(events.size() == 6 && events[1].parameter == "focus-enable" && events[1].value == 1. &&
          events[4].parameter == "eq-enable" && events[4].value == 0.,
          "real independent group activators retain bounded common begin/value/end paths");
    events.clear();
    publication = std::make_shared<ParameterPublication>(*publication);
    std::reverse(publication->front().records.begin(), publication->front().records.end());
    std::reverse(publication->front().declared.begin(), publication->front().declared.end()); strip.frame(2);
    check(strip.panels.front().get() == panel && panel->selectedParameterPage() == "focus" &&
          panel->selectedFunctionBand() == 9 && panel->selectedFunctionSection() == "detector" &&
          panel->parameterPages[0].id == "eq" && panel->parameterPages[1].id == "carve" &&
          panel->parameterPages[2].id == "focus" && find("node-9-threshold") && events.empty(),
          "record reorder keeps stable group order and each selected logical node/section");
    const auto complete = publication;
    publication = std::make_shared<ParameterPublication>(*publication);
    auto &missing = publication->front();
    std::erase_if(missing.records, [&](const auto &r) { return missing.parameterGroups.at(r.id).groupId == "focus"; });
    std::erase_if(missing.declared, [&](const auto &r) { return missing.parameterGroups.at(r.id).groupId == "focus"; });
    std::erase_if(missing.parameterGroups, [](const auto &entry) { return entry.second.groupId == "focus"; });
    strip.frame(2);
    check(panel->selectedParameterPage() == "eq" && panel->parameterPages.size() == 2 &&
          !panel->chooseParameterPage("focus"), "a missing real group has no unsupported placeholder selector");
    publication = complete; strip.frame(2);
    check(panel->chooseParameterPage("focus") && panel->selectedFunctionBand() == 9 && panel->selectedFunctionSection() == "detector" &&
          panel->parameterPageUnavailableReason().empty() && panel->controls.size() == 1 && find("node-9-threshold"),
          "same-runtime metadata return restores the retained Focus selection");
    events.clear(); find("node-9-threshold")->slider.onDragStart(); changePageOnCancel = true;
    check(!panel->chooseFunctionBand(0) && panel->selectedParameterPage() == "eq" && panel->selectedFunctionBand() == 23 &&
          panel->selectedFunctionSection() == "spectral" && events.size() == 2 && events.back().kind == engine::ParamEventKind::Cancel,
          "a Cancel callback changing groups cannot apply the old node request to another group's selection");
    peer.removeChildComponent(&root); peer.removeFromDesktop();
}
void destructionDuringSelection(AppCommands &commands, const std::filesystem::path &directory, int action) {
    std::string error;
    auto document = ProjectDocument::open(directory / ("group-destroy-" + std::to_string(action) + ".adi"), true, {}, error);
    check(document != nullptr, "group destruction fixture opens without a host"); if (!document) return;
    auto root = std::make_unique<AdiRootComponent>(document->view(), document->ops(), document->mailbox(), commands,
                                                  document->views(), document->sessionState(), "group-destruction");
    root->setSize(1200, 800);
    UiPeerRoot peer; peer.setSize(1200, 800); peer.setVisible(true); peer.addToDesktop(0); peer.addAndMakeVisible(*root);
    const juce::Component::SafePointer<AdiRootComponent> observed(root.get());
    auto publication = std::make_shared<ParameterPublication>(); publication->push_back(combinedData(80));
    auto *strip = &root->devices; strip->setVisible(true); strip->publication = [&] { return publication; };
    strip->targetCurrent = [](std::int64_t, const engine::DeviceRuntimeToken &, std::uint64_t) { return true; };
    int begins = 0, ends = 0; bool destroy = false;
    strip->guardedGesture = [&](std::int64_t, const std::string &, engine::ParamEventKind kind,
                                 double, const engine::DeviceRuntimeToken &, std::uint64_t) {
        if (kind == engine::ParamEventKind::Begin) ++begins;
        if (kind == engine::ParamEventKind::Cancel) { ++ends; if (destroy) root.reset(); }
        return true;
    };
    strip->frame(2); auto *panel = strip->panels.front().get();
    panel->chooseParameterPage("focus"); panel->chooseFunctionBand(9);
    panel->controls.front()->slider.onDragStart(); destroy = true;
    const bool changed = action == 0 ? panel->chooseParameterPage("carve") :
                         action == 1 ? panel->chooseFunctionBand(0) : panel->chooseFunctionSection("detector");
    check(!changed && !root && !observed && begins == 1 && ends == 1,
          "group, node and section selection stop safely when held Cancel destroys their complete owner");
    peer.removeFromDesktop();
}
void destructionDuringFrame(AppCommands &commands, const std::filesystem::path &directory, bool reorder) {
    std::string error;
    auto document = ProjectDocument::open(directory / (reorder ? "eq-destroy-reorder.adi" : "eq-destroy-present.adi"), true, {}, error);
    check(document != nullptr, "destruction fixture opens without a host");
    if (!document) return;
    auto root = std::make_unique<AdiRootComponent>(document->view(), document->ops(), document->mailbox(), commands,
                                                  document->views(), document->sessionState(), "eq-destruction");
    root->setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800); peer.setVisible(true); peer.addToDesktop(0); peer.addAndMakeVisible(*root);
    const juce::Component::SafePointer<AdiRootComponent> observed(root.get());
    auto publication = std::make_shared<ParameterPublication>();
    publication->push_back(eqData(60)); publication->push_back(eqData(61, true));
    auto *strip = &root->devices;
    strip->setVisible(true); strip->publication = [&] { return publication; };
    strip->targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &, std::uint64_t instance) {
        return std::any_of(publication->begin(), publication->end(), [&](const auto &data) {
            return data.id == id && data.instance == instance && data.available;
        });
    };
    int begins = 0, ends = 0;
    bool destroy = false;
    strip->guardedGesture = [&](std::int64_t, const std::string &, engine::ParamEventKind kind,
                                 double, const engine::DeviceRuntimeToken &, std::uint64_t) {
        if (kind == engine::ParamEventKind::Begin) ++begins;
        if (kind == engine::ParamEventKind::Cancel) {
            ++ends;
            if (destroy) root.reset();
        }
        return true;
    };
    strip->frame(2);
    auto *control = strip->panels.front()->controls.front().get();
    control->slider.onDragStart();
    check(begins == 1, "destruction fixture acquires one real retained edit owner");
    destroy = true;
    publication = std::make_shared<ParameterPublication>(*publication);
    if (reorder) std::reverse(publication->begin(), publication->end());
    else std::erase_if(publication->front().records, [](const auto &record) { return record.id == "band-0-0"; });
    strip->frame(2); // Cancel destroys root/strip synchronously inside this frame.
    check(!root && !observed && ends == 1 && begins == 1,
          reorder ? "reconciliation Cancel can destroy the strip without local panels or a post-callback dereference"
                  : "presentation-rebuild Cancel can destroy the strip without resuming the outer frame");
    peer.removeFromDesktop();
}
} // namespace
int main() {
    juce::ScopedJuceInitialiser_GUI init;
    test::TempDirectory temporary("ui_eq_pages", "component");
    settings::AppSettings settings(appdata::App::Daw, temporary.path() / "settings.json");
    AppCommands commands(settings);
    exercise(commands, temporary.path());
    plottedGestures(commands, temporary.path());
    groupSelections(commands, temporary.path());
    for (int action = 0; action < 3; ++action) destructionDuringSelection(commands, temporary.path(), action);
    destructionDuringFrame(commands, temporary.path(), true);
    destructionDuringFrame(commands, temporary.path(), false);
    std::printf("%d checks, %d failures (software-peer EQ presentation)\n", checks, failures);
    return failures ? 1 : 0;
}
