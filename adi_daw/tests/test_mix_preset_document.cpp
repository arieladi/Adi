// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix_preset_file.hpp"
#include "adi/mix_preset_runtime.hpp"
#include "adi/ui/project_document.hpp"
#include "juce/builtin_host.hpp"
#if defined(ADI_PRESET_FULL_MIX)
#include "juce/mix_pipeline_host.hpp"
#endif
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <stdexcept>
namespace {
using namespace adi;
int checks = 0, failures = 0;
void check(bool yes, const char *why) {
    ++checks;
    if (!yes) {
        ++failures;
        std::printf("FAIL %s\n", why);
    }
}
ui::DevicePanelData shown(ui::ProjectDocument &d, mix::Function kind, std::int64_t track = 2) {
    d.tick(0);
    for (const auto &p : *d.parameterFeed().current())
        if (p.track == track && p.uid == mix::functionInfo(kind)->uid)
            return p;
    throw std::runtime_error("native function publication missing");
}
engine::DeviceLoader presetTestLoader() {
#if defined(ADI_PRESET_FULL_MIX)
    return device::withFullMixFunctions(device::withBuiltinDevices());
#else
    return device::withBuiltinDevices();
#endif
}
void portableSnapshot() {
    test::TempDirectory temp("mix_preset_document", "portable-state");
    std::string error;
    auto doc = ui::ProjectDocument::open(temp.path() / "snapshot.adi", true, presetTestLoader(), error);
    if (!doc || !doc->addMixFunction(mix::Function::Limiter, 2))
        throw std::runtime_error(doc ? doc->error() : error);
    const auto target = shown(*doc, mix::Function::Limiter);
    auto *instance = doc->session().instanceFor(target.id);
    const auto disk = temp.path() / "snapshot.adifunction";
    check(doc->saveFunctionPreset(target, disk), "save the running Limiter as a function preset");
    const auto saved = mix::readPreset(disk, error);
    const auto baseline = mix::captureFunctionPreset(*instance, mix::Function::Limiter, error, true);
    if (!saved || !baseline)
        throw std::runtime_error(error);
    const auto &image = saved->set.functions.at(0);
    auto portable = Payload::from_cbor(image.states.at("state"));
    const auto projectBytes = instance->saveState("state");
    const auto project = Payload::from_cbor(projectBytes);
    check(portable.at("continuation").is_binary() && portable.at("continuation").get_binary().empty(),
          "the saved Limiter file omits signal-dependent continuation");
    check(baseline->states.at("state") == projectBytes,
          "Undo captures the full Limiter state used for project recall");
#if defined(ADI_PRESET_FULL_MIX)
    check(!project.at("continuation").get_binary().empty(),
          "the full Clip and Limiter provider keeps its continuation for project and Undo capture");
#endif
    portable["continuation"] = project.at("continuation");
    check(portable == project, "the portable snapshot retains every other authored Limiter state field");
}
void unrealisedRackFunction() {
    test::TempDirectory temp("mix_preset_document", "rack");
    std::string error;
    auto doc = ui::ProjectDocument::open(temp.path() / "rack.adi", true, device::withBuiltinDevices(), error);
    if (!doc || !doc->addMixFunction(mix::Function::Eq, 2) || !doc->addMixFunction(mix::Function::Limiter, 2))
        throw std::runtime_error(doc ? doc->error() : error);
    const auto eq = shown(*doc, mix::Function::Eq);
    const auto limiter = shown(*doc, mix::Function::Limiter);
    const auto submit = [&](std::string type, Payload values) {
        OpRequest request;
        request.opType = std::move(type);
        request.payload = std::move(values);
        const auto result = doc->ops().submit(request);
        if (!result.ok)
            throw std::runtime_error(result.error);
    };
    submit("device.insert", {{"id", 1000}, {"chain", eq.chain}, {"ord", 2}, {"rack", true}, {"name", "Effects"}});
    submit("chain.create", {{"id", 1001}, {"device", 1000}, {"name", "Effects chain"}});
    submit("device.move", {{"id", limiter.id}, {"chain", 1001}, {"ord", 0}});
    if (!doc->synchronise())
        throw std::runtime_error(doc->error());
    const auto head = OpJournal(doc->store()).headSeq();
    const auto empty = temp.path() / "empty.adimixset";
    const auto destination = temp.path() / "with-rack.adimixset";
    const auto part = temp.path() / "eq.adifunction";
    check(doc->saveMixSetPreset(3, empty), "an unrelated channel may still save an empty set");
    check(!doc->saveMixSetPreset(2, destination) && !std::filesystem::exists(destination),
          "an unrealised nested function refuses a partial Mix Set save");
    check(!doc->loadMixSetPreset(2, empty) && OpJournal(doc->store()).headSeq() == head &&
              doc->store().db().execAndGet("SELECT count(*) FROM devices WHERE chain_id=1001").getInt() == 1,
          "a Mix Set cannot remove an unrealised rack function or add a partial Undo step");
    const auto remaining = shown(*doc, mix::Function::Eq);
    check(doc->saveFunctionPreset(remaining, part) && doc->loadFunctionPreset(remaining, part),
          "the root EQ still saves and loads its own preset while another function is in a rack");
}
void releasedPresetFixture(const std::filesystem::path &file, bool accepted, bool targetCompressor) {
    test::TempDirectory temp("mix_preset_document", "fixture");
    std::string error;
    auto doc = ui::ProjectDocument::open(temp.path() / "fixture.adi", true, presetTestLoader(), error);
    if (!doc)
        throw std::runtime_error(error);
    const auto scope = mix::presetScopeForFile(file);
    if (!scope || !std::filesystem::is_regular_file(file))
        throw std::runtime_error("fixture needs an existing function or set file");
    const auto authored = mix::readPreset(file, error);
    const bool isFunction = *scope == mix::PresetScope::Function;
    auto kind = isFunction ? mix::Function::Compressor : mix::Function::Eq;
    if (isFunction && !targetCompressor && authored && authored->scope == *scope)
        kind = authored->set.functions.at(0).kind;
    if (!doc->addMixFunction(kind, 2))
        throw std::runtime_error(doc->error());
    const auto before = shown(*doc, kind);
    const auto beforeState = doc->session().instanceFor(before.id)->saveState("state");
    const auto head = OpJournal(doc->store()).headSeq();
    const bool loaded = isFunction ? doc->loadFunctionPreset(before, file) : doc->loadMixSetPreset(2, file);
    if (loaded != accepted) {
        std::printf("fixture %s: %s\n", file.filename().string().c_str(), doc->error().c_str());
        check(false, "released fixture returned its expected load result");
        return;
    }
    if (!accepted) {
        check(OpJournal(doc->store()).headSeq() == head &&
                  doc->session().instanceFor(before.id)->saveState("state") == beforeState,
              "a rejected released file keeps the graph, live state and Undo head intact");
        return;
    }
    if (!authored)
        throw std::runtime_error("accepted fixture has no readable state");
    doc->tick(1);
    std::size_t appliedCount = 0;
    for (const auto &panel : *doc->parameterFeed().current()) {
        if (panel.track != 2 || !mix::functionForUid(panel.uid)) continue;
        ++appliedCount;
    }
    check(appliedCount == authored->set.functions.size(), "all fixture functions are present after recall");
    for (const auto &function : authored->set.functions) {
        const auto active = shown(*doc, function.kind);
        check(active.enabled == function.enabled.value_or(true), "fixture preserves outer enable");
        const auto *actual = doc->session().instanceFor(active.id);
        for (const auto &[id, normalized] : function.parameters)
            check(std::abs(actual->getParam(id).normalized - normalized) <= 0.000002,
                  "released fixture numeric control reaches its saved value");
    }
    check(doc->ops().undo().ok && doc->synchronise(), "released preset is reversible in one Undo");
    doc->tick(2);
    check(shown(*doc, kind).id == before.id && doc->session().instanceFor(before.id)->saveState("state") == beforeState,
          "Undo of the released preset restores the original native identity and state");
}
void run() {
    test::TempDirectory temp("mix_preset_document", "authored");
    std::string error;
    const auto path = temp.path() / "session.adi", one = temp.path() / "one.adifunction",
               set = temp.path() / "set.adimixset";
    auto doc = ui::ProjectDocument::open(path, true, device::withBuiltinDevices(), error);
    if (!doc)
        throw std::runtime_error(error);
    check(doc->addMixFunction(mix::Function::Eq, 2) &&
              doc->addMixFunction(mix::Function::Limiter, 2),
          "real native EQ and limiter insert");
    auto eq = shown(*doc, mix::Function::Eq), l = shown(*doc, mix::Function::Limiter);
    const auto virgin = doc->session().instanceFor(eq.id)->saveState("state");
    auto image =
        mix::captureFunctionPreset(*doc->session().instanceFor(eq.id), mix::Function::Eq, error);
    check(image.has_value(), "capture real native physical state");
    if (!image)
        return;
    const auto canonical = mix::preflightFunctionPreset(*image, device::withBuiltinDevices(),
                                                        doc->session().spec(), error);
    check(canonical && canonical->states == image->states &&
              canonical->parameters == image->parameters,
          "preflight preserves exact physical floats and normalized controls");
    check(doc->saveFunctionPreset(eq, one) && doc->saveMixSetPreset(2, set),
          "save function and complete set");
    mix::FunctionPreset changed{mix::Function::Limiter, {{"0", .2}}, {}};
    const auto gain = temp.path() / "gain.adifunction";
    // An independent fixture keeps a change to both writer and reader from masking a v1 break.
    std::ofstream(gain) << R"({"format":"adi.native-presets","version":1,"scope":"function","functions":[)"
                          R"({"uid":"org.adidaw.mix.limiter","enabled":true,"parameters":{"0":0.2},"states":{}}]})";
    const auto presetCaption = [&] {
        const auto stored = doc->store().db().execAndGet(
            "SELECT preset_name FROM devices WHERE id=" + std::to_string(l.id)).getString();
        check(shown(*doc, mix::Function::Limiter).presetName == stored,
              "the panel publishes the same preset name as the authored device");
        return stored;
    };
    const auto old = doc->session().instanceFor(l.id)->saveState("state");
    const auto headBeforeLoad = OpJournal(doc->store()).headSeq();
    auto stale = l;
    ++stale.instance;
    const auto staleFile = temp.path() / "stale.adifunction";
    check(!doc->saveFunctionPreset(stale, staleFile) && !std::filesystem::exists(staleFile) &&
              !doc->loadFunctionPreset(stale, gain) && OpJournal(doc->store()).headSeq() == headBeforeLoad,
          "the retained caller's instance stamp guards both save and load");
    const auto future = temp.path() / "future.adifunction";
    std::ofstream(future) << R"({"format":"adi.native-presets","version":2,"scope":"function","functions":[]})";
    check(!doc->loadFunctionPreset(l, future) && OpJournal(doc->store()).headSeq() == headBeforeLoad &&
              doc->session().instanceFor(l.id)->saveState("state") == old,
          "a future file version is refused before changing live state or adding an Undo step");
    check(doc->loadFunctionPreset(l, gain), "load via common prepared batch");
    doc->tick(1);
    check(presetCaption() == "gain", "function recall stores the displayed library name");
    check(doc->session().instanceFor(l.id)->getParam("0").real == 6,
          "receipt updates running native");
    check(doc->session().instanceFor(eq.id)->saveState("state") == virgin,
          "other native is byte-unchanged");
    check(doc->ops().undo().ok && doc->synchronise(), "first-touch preset is one Undo");
    doc->tick(2);
    check(presetCaption().empty(), "the same Undo restores the original preset name");
    check(doc->session().instanceFor(l.id)->saveState("state") == old,
          "Undo restores previously unstored exact state");
    check(doc->ops().redo().ok && doc->synchronise(), "one Redo restores preset");
    doc->tick(3);
    check(presetCaption() == "gain", "Redo restores the recalled preset name and state together");
    check(doc->session().instanceFor(l.id)->getParam("0").real == 6, "Redo reaches actual runtime");
    const auto count = [&] {
        return doc->store().db().execAndGet("SELECT count(*) FROM devices").getInt();
    };
    const auto before = count();
    const auto empty = temp.path() / "empty.adimixset";
    check(doc->saveMixSetPreset(3, empty), "empty channel saves empty set");
    check(doc->loadMixSetPreset(2, empty) && count() == before - 2,
          "empty set removes all native functions");
    check(doc->ops().undo().ok && doc->synchronise(), "one Undo restores removed functions");
    doc->tick(4);
    eq = shown(*doc, mix::Function::Eq);
    l = shown(*doc, mix::Function::Limiter);
    check(doc->session().instanceFor(eq.id)->saveState("state") == virgin &&
              doc->session().instanceFor(l.id)->getParam("0").real == 6,
          "removal Undo restores both actual authored images");
    const auto head = OpJournal(doc->store()).headSeq();
    auto bad = *image;
    bad.states["state"] = {0, 1, 2};
    const auto broken = temp.path() / "bad.adimixset";
    check(mix::writePreset(broken, {mix::PresetScope::MixSet, {{bad, changed}}}).ok,
          "invalid state has a syntactically valid carrier");
    check(!doc->loadMixSetPreset(2, broken) && OpJournal(doc->store()).headSeq() == head &&
              count() == before,
          "invalid state preflight causes no partial mutation or history");
    check(!doc->loadFunctionPreset(eq, set) && !doc->loadMixSetPreset(2, one),
          "scope mismatch refuses");
    auto off = changed; off.enabled = false;
    const auto disabled = temp.path()/"disabled.adifunction";
    check(mix::writePreset(disabled,{mix::PresetScope::Function,{{off}}}).ok &&
              doc->loadFunctionPreset(l,disabled),"saved compatibility bypass is part of authored state");
    doc->tick(6);
    check(!shown(*doc,mix::Function::Limiter).enabled,"preset bypass reaches the actual device row");
    check(doc->ops().undo().ok && doc->synchronise(),"one Undo restores bypass and settings together");
    doc->tick(7); l=shown(*doc,mix::Function::Limiter);
    check(l.enabled,"Undo restores active membership");
    using K = engine::ParamEventKind;
    check(doc->parameterGestureExpected(l.id, "0", K::Begin, .2, l.runtime, l.instance),
          "hold common owner");
    check(!doc->loadMixSetPreset(2, set), "held target gesture refuses replacement");
    check(doc->parameterGestureExpected(l.id, "0", K::End, .2, l.runtime, l.instance),
          "original owner remains finishable");
    check(doc->loadMixSetPreset(2, set), "load complete saved set");
    check(presetCaption().empty(), "channel recall clears individual preset captions");
    doc->tick(5);
    check(doc->session().instanceFor(l.id)->getParam("0").real == 0, "set reset reaches limiter");
    std::filesystem::remove(one);
    std::filesystem::remove(set);
    doc.reset();
    doc = ui::ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
    check(doc != nullptr, "project reopens without preset files");
    if (doc) {
        l = shown(*doc, mix::Function::Limiter);
        eq = shown(*doc, mix::Function::Eq);
        check(doc->session().instanceFor(l.id)->getParam("0").real == 0 &&
                  doc->session().instanceFor(eq.id)->saveState("state") == virgin,
              "reopen retains exact applied states");
    }
}
} // namespace
int main(int argc, char **argv) {
    try {
        run();
        portableSnapshot();
        unrealisedRackFunction();
        for (int index = 1; index < argc; index += 2) {
            const std::string_view action = argv[index];
            if (index + 1 >= argc || (action != "--accept" && action != "--reject" && action != "--reject-compressor"))
                throw std::runtime_error("expected --accept, --reject or --reject-compressor followed by a preset file");
            releasedPresetFixture(argv[index + 1], action == "--accept", action == "--reject-compressor");
        }
    } catch (const std::exception &e) {
        ++failures;
        std::printf("EXCEPTION %s\n", e.what());
    }
    std::printf("mix preset document: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
