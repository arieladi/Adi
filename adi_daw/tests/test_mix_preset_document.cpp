// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix_preset_file.hpp"
#include "adi/mix_preset_runtime.hpp"
#include "adi/ui/project_document.hpp"
#include "juce/builtin_host.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <cstdio>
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
    check(mix::writePreset(gain, {mix::PresetScope::Function, {{changed}}}).ok,
          "write generated numeric-only fixture");
    const auto old = doc->session().instanceFor(l.id)->saveState("state");
    check(doc->loadFunctionPreset(l, gain), "load via common prepared batch");
    doc->tick(1);
    check(doc->session().instanceFor(l.id)->getParam("0").real == 6,
          "receipt updates running native");
    check(doc->session().instanceFor(eq.id)->saveState("state") == virgin,
          "other native is byte-unchanged");
    check(doc->ops().undo().ok && doc->synchronise(), "first-touch preset is one Undo");
    doc->tick(2);
    check(doc->session().instanceFor(l.id)->saveState("state") == old,
          "Undo restores previously unstored exact state");
    check(doc->ops().redo().ok && doc->synchronise(), "one Redo restores preset");
    doc->tick(3);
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
int main() {
    try {
        run();
    } catch (const std::exception &e) {
        ++failures;
        std::printf("EXCEPTION %s\n", e.what());
    }
    std::printf("mix preset document: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
