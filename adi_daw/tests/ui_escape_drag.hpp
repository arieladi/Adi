// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../src/juce/ui_controls.hpp"
#include "adi/history.hpp"
#include "adi/digest.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include "adi/ui/project_document.hpp"
#include <cmath>
#include <initializer_list>
#include <set>
#include <string>

namespace adi::test {
// The key target may be the slider, its menu row or its owning strip.
// Each row must actually move, lose the pointer, and ignore motion and release.
struct EscapeSlider {
    const char *name;
    juce::Slider *slider;
    juce::Component *keys;
    bool liveMixer = false;
    bool twice = false;
};
inline void escapeSliders(Store &store, ui::ProjectDocument *doc, void (*verify)(bool, const char *),
                          std::initializer_list<EscapeSlider> cases) {
    for (const auto &row : cases) {
        const auto expect = [&](bool ok, const char *what) {
            verify(ok, (std::string(row.name) + " - " + what).c_str());
        };
        auto *control = dynamic_cast<ui::ValueSlider *>(row.slider);
        expect(control && row.keys && control->isEnabled(), "editable control");
        if (!control || !row.keys || !control->isEnabled()) continue;
        const auto head = History(store).head();
        const auto song = digestProject(store).text;
        const auto count = [&] { return store.db().execAndGet("SELECT count(*) FROM ops").getInt64(); };
        const auto ops = count();
        const auto overrides = doc ? doc->session().overriddenLanes() : std::set<std::int64_t>{};
        const auto writes = doc ? doc->session().writingAutomationLanes() : std::set<std::int64_t>{};
        const double original = control->getValue();
        const auto start = control->getLocalBounds().getCentre().toFloat();
        const float travel = original > (control->getMinimum() + control->getMaximum()) * .5 ? -36.f : 36.f;
        const auto at = [&](float distance) {
            const auto now = juce::Time::getCurrentTime();
            return juce::MouseEvent{juce::Desktop::getInstance().getMainMouseSource(),
                start.translated(distance, -distance), juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                1.f, 0.f, 0.f, 0.f, 0.f, control, control, now, start, now, 1, distance != 0.f};
        };
        control->mouseDown(at(0.f));
        control->mouseDrag(at(travel));
        expect(control->isValueDragging() && control->getValue() != original, "moved before Escape");
        if (doc) expect(doc->mixerDragging() == row.liveMixer, "expected live preview ownership");
        const juce::KeyPress escape(juce::KeyPress::escapeKey);
        expect(row.keys->keyPressed(escape), "Escape handled while held");
        const auto restored = [&] {
            return !control->isValueDragging() && !control->isPointerDrag() &&
                   std::abs(control->getValue() - original) < 1.e-8 &&
                   History(store).head() == head && count() == ops && digestProject(store).text == song &&
                   (!doc || (!doc->mixerDragging() && doc->session().overriddenLanes() == overrides &&
                             doc->session().writingAutomationLanes() == writes));
        };
        expect(restored(), "value, editor, automation and history restored immediately");
        if (row.twice) (void)row.keys->keyPressed(escape);
        control->mouseDrag(at(travel * 1.2f));
        control->mouseUp(at(travel * 1.5f));
        expect(restored(), "continued motion and release do nothing");
    }
}
} // namespace adi::test
