// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_mixview.hpp"
#include "ui_look.hpp"
#include "adi/ui/meters.hpp"
#include <cmath>
#include "ui_shell.hpp"
#include <algorithm>
namespace adi::ui {
void FloatButton::paintButton(juce::Graphics &g, bool over, bool) {
    const auto r = getLocalBounds().toFloat();
    look::box(g, r, getToggleState() ? look::accent : over ? look::chooser : look::button);
    // Two boxes, the front one offset down and right: a window over the window.
    g.setColour(look::text);
    const float s = std::min(r.getWidth(), r.getHeight());
    const juce::Rectangle<float> back(r.getX() + s * .25f, r.getY() + s * .22f, s * .42f, s * .34f);
    g.drawRect(back, look::hairline);
    const auto front = back.translated(s * .14f, s * .2f);
    g.setColour(getToggleState() ? look::accent : look::button);
    g.fillRect(front);
    g.setColour(look::text);
    g.drawRect(front, look::hairline);
}
void ReferenceButton::paintButton(juce::Graphics &g, bool over, bool) {
    const auto r = getLocalBounds().toFloat();
    look::box(g, r, getToggleState() ? look::accent : over ? look::chooser : look::button);
    g.setColour(look::text);
    g.setFont(look::font(look::fontBody, true));
    g.drawText("REF", r, juce::Justification::centred);
}
void ReferenceButton::mouseDown(const juce::MouseEvent &e) {
    juce::Button::mouseDown(e);
    root_.referenceKey(true, static_cast<std::int64_t>(juce::Time::getMillisecondCounter()));
    setToggleState(root_.reference().on(), juce::dontSendNotification);
}
void ReferenceButton::mouseUp(const juce::MouseEvent &e) {
    juce::Button::mouseUp(e);
    root_.referenceKey(false, static_cast<std::int64_t>(juce::Time::getMillisecondCounter()));
    setToggleState(root_.reference().on(), juce::dontSendNotification);
}
void EyeButton::paintButton(juce::Graphics &g, bool over, bool) {
    const auto r = getLocalBounds().toFloat();
    look::box(g, r, getToggleState() ? look::accent : over ? look::chooser : look::button);
    // The eye: an almond and its pupil.
    const juce::Rectangle<float> eye(r.getX() + 5, r.getCentreY() - 3.5f, 14, 7);
    juce::Path almond;
    almond.startNewSubPath(eye.getX(), eye.getCentreY());
    almond.quadraticTo(eye.getCentreX(), eye.getY() - 3, eye.getRight(), eye.getCentreY());
    almond.quadraticTo(eye.getCentreX(), eye.getBottom() + 3, eye.getX(), eye.getCentreY());
    g.setColour(look::text);
    g.strokePath(almond, juce::PathStrokeType(look::hairline));
    g.fillEllipse(eye.getCentreX() - 2, eye.getCentreY() - 2, 4, 4);
    g.setFont(look::font());
    g.drawText("Reference Track", r.withTrimmedLeft(24), juce::Justification::centredLeft);
}
namespace {
int songBraceHeight() noexcept { return look::border; }
}

MixSongStrip::MixSongStrip(AdiRootComponent& root) : root_(root) {
    setTitle("Song overview and ruler");
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
}
int MixSongStrip::headX(std::int64_t tick) const noexcept {
    return look::gap + juce::roundToInt(static_cast<double>(std::clamp(tick, std::int64_t{}, span_))
          / static_cast<double>(span_) * std::max(0, getWidth() - 2 * look::gap - 1));
}
std::int64_t MixSongStrip::tickAt(float x) const noexcept {
    const auto width = std::max(1, getWidth() - 2 * look::gap - 1);
    return std::llround(std::clamp((static_cast<double>(x) - look::gap) / width, 0., 1.)
                        * static_cast<double>(span_));
}
void MixSongStrip::drawSong(juce::Graphics& g, const SnapshotReader& reader) {
    g.fillAll(look::frame);
    const auto rulerHeight = look::fieldHeight + look::border / 2;
    const int rulerY = std::max(0, getHeight() - rulerHeight);
    const auto rows = root_.arrangement.geometry.rows(reader);
    const float lane = static_cast<float>(std::max(0, rulerY - look::border))
                     / static_cast<float>(std::max<std::size_t>(1, rows.size()));
    for (const auto row : rows) {
        g.setColour(row.track->color ? look::paletteColour(*row.track->color) : look::trackColour(row.position));
        for (const auto& clip : row.track->clips) {
            const auto x = headX(clip->posTicks);
            const auto right = headX(clip->posTicks + clip->lengthTicks);
            g.fillRect(static_cast<float>(x), look::hairline * 2 + lane * static_cast<float>(row.position),
                       static_cast<float>(std::max(1, right - x)), std::max(look::hairline, lane - look::hairline));
        }
    }
    const auto& transport = reader.transport();
    if (transport.loopEndTicks > transport.loopStartTicks) {
        const auto left = headX(transport.loopStartTicks), right = headX(transport.loopEndTicks);
        g.setColour(transport.loopEnabled ? look::loopOn : look::loopOff);
        g.fillRect(left, rulerY, right - left, songBraceHeight());
    }
    const auto lastBar = barPosition(span_, reader.meters()).bar;
    const auto slots = std::max(1, getWidth() / look::mixSongLabelSpacing);
    std::int64_t stride = 1;
    while (lastBar / stride > slots) stride *= 2;
    g.setFont(look::font(look::fontTiny));
    for (std::int64_t bar = 1; bar <= lastBar; bar += stride) {
        const auto tick = tickOf({bar, 1, 1}, reader.meters());
        if (!tick) continue;
        const auto x = headX(*tick);
        g.setColour(look::gridLine);
        g.drawVerticalLine(x, static_cast<float>(rulerY), static_cast<float>(getHeight()));
        g.setColour(look::text);
        g.drawText(juce::String(static_cast<juce::int64>(bar)), x + look::border, rulerY + songBraceHeight(),
                   look::mixSongLabelSpacing - look::border, rulerHeight - songBraceHeight(),
                   juce::Justification::centredLeft);
    }
}
void MixSongStrip::frame(const SnapshotReader& reader, std::int64_t tick, look::Appearance appearance) {
    if (getWidth() <= 0 || getHeight() <= 0) return;
    if (appearance_ != appearance || generation_ != root_.generation() || snapshot_ != reader.get()
        || map_.getWidth() != getWidth() || map_.getHeight() != getHeight()) {
        appearance_ = appearance;
        span_ = std::max(root_.arrangement.geometry.end(reader), reader.transport().loopEndTicks);
        map_ = juce::Image(juce::Image::RGB, getWidth(), getHeight(), false, juce::SoftwareImageType{});
        juce::Graphics g(map_);
        drawSong(g, reader);
        generation_ = root_.generation();
        snapshot_ = reader.get();
        repaint();
    }
    if (!dragging_) moveHead(headX(tick));
}
void MixSongStrip::moveHead(int x) {
    if (x == head_) return;
    const int radius = look::border + static_cast<int>(look::hairline);
    if (head_ >= 0) repaint(head_ - radius, 0, 2 * radius + 1, getHeight());
    head_ = x;
    repaint(head_ - radius, 0, 2 * radius + 1, getHeight());
}
void MixSongStrip::paint(juce::Graphics& g) {
    if (map_.isValid()) g.drawImageAt(map_, 0, 0);
    else g.fillAll(look::frame);
    if (head_ < 0) return;
    const auto x = static_cast<float>(head_);
    const auto r = static_cast<float>(look::border);
    g.setColour(look::text);
    g.drawVerticalLine(head_, 0.f, static_cast<float>(getHeight()));
    juce::Path marker;
    marker.addTriangle(x - r, 0.f, x + r, 0.f, x, 2.f * r);
    g.fillPath(marker);
}
void MixSongStrip::mouseDown(const juce::MouseEvent& e) {
    dragging_ = e.mods.isLeftButtonDown();
    if (dragging_) moveHead(headX(tickAt(e.position.x)));
}
void MixSongStrip::mouseDrag(const juce::MouseEvent& e) {
    if (dragging_) moveHead(headX(tickAt(e.position.x)));
}
void MixSongStrip::mouseUp(const juce::MouseEvent& e) {
    if (!dragging_) return;
    dragging_ = false;
    root_.playFrom(tickAt(e.position.x));
}
MixViewPanel::MixViewPanel(AdiRootComponent &root) : song(root), ref(root), stack(root), channels(root), focusPage(root), root_(root) {
    setTitle("Mix View");
    addAndMakeVisible(song);
    addAndMakeVisible(channels);
    addChildComponent(focusPage);
    addChildComponent(info);
    addAndMakeVisible(mainMeter);
    focusPage.onEdit = [this](std::int64_t id) {
        if (tab() != Tab::Focus) return;
        stack.revealFiltered(id);
    };
    focusPage.onMembersChanged = [this] {
        if (ownerReady_ && tab() == Tab::Focus) stack.filterChannels(focusPage.channelIds(), true);
    };
    info.onOpen = [this] { root_.chooseMixViewTab(static_cast<int>(Tab::Analysis)); };
    channels.onChoose = [this](std::int64_t id) {
        if (!root_.reader().findTrack(id)) return;
        root_.arrangement.geometry.selection.track = id;
        root_.publishSelection();
        if (tab() == Tab::Stack) stack.revealFiltered(id);
    };
    channels.onFilter = [this](auto ids) { if (tab() == Tab::Stack) stack.filterChannels(std::move(ids)); };
    setLookAndFeel(&look::liveLook());
    for (int i = 0; i < kTabCount; ++i) {
        auto button = std::make_unique<juce::TextButton>(kTabNames[static_cast<std::size_t>(i)]);
        button->setTitle(kTabNames[static_cast<std::size_t>(i)]);
        button->setClickingTogglesState(false);
        button->setColour(juce::TextButton::buttonColourId, look::button);
        button->setColour(juce::TextButton::buttonOnColourId, look::accent);
        button->setColour(juce::TextButton::textColourOffId, look::text);
        button->setColour(juce::TextButton::textColourOnId, look::text);
        button->setMouseClickGrabsKeyboardFocus(false);
        button->onClick = [this, i] { root_.chooseMixViewTab(i); };
        addChildComponent(*button);
        button->setVisible(std::find(pages.begin(), pages.end(), static_cast<Tab>(i)) != pages.end());
        tabs[static_cast<std::size_t>(i)] = std::move(button);
    }
    floating.setTooltip("Mix View in a Window. Moves the Mix View to a window of its own, onto any display; "
                        "again, back to the centre.");
    floating.setMouseClickGrabsKeyboardFocus(false);
    floating.onClick = [this] { root_.command(AppCommands::DetachMixView); };
    addAndMakeVisible(floating);
    ref.setTooltip("REF. Plays the Reference track alone, the Main bypassed: hold to audition, tap to latch "
                   "(Shift+R).");
    ref.setMouseClickGrabsKeyboardFocus(false);
    addAndMakeVisible(ref);
    eye.setTooltip("Reference Track. Shows the Reference track in the arrangement; it is hidden by default.");
    eye.setMouseClickGrabsKeyboardFocus(false);
    eye.onClick = [this] { root_.command(AppCommands::ToggleReferenceTrack); };
    addAndMakeVisible(eye);
    addChildComponent(stack);
    addChildComponent(spectrum);
    addChildComponent(analysers);
    addChildComponent(analyzerDock);
    addAndMakeVisible(analyzerToggle);
    analyzerToggle.setMouseClickGrabsKeyboardFocus(false);
    analyzerToggle.onClick = [this] { setAnalyzerDock(analyzerToggle.getToggleState()); };
    analyzerDock.onChange = [this] { persistAnalyzerSettings(); };
    analyzerDock.onExpand = [this](std::int64_t track) { if (root_.openAnalyzer) root_.openAnalyzer(track); };
    analysis.onExpand = [this](std::int64_t track) { if (root_.openAnalyzer) root_.openAnalyzer(track); };
    analysis.onPaletteChange = [this] {
        auto &state = root_.state();
        const auto before = state.analysisPalette; const bool wasReversed = state.analysisPaletteReverse;
        state.analysisPalette = analysis.requestedPalette(); state.analysisPaletteReverse = analysis.reverseButton.getToggleState();
        if (!root_.persist()) {
            state.analysisPalette = before; state.analysisPaletteReverse = wasReversed;
            analysis.restorePaletteControls(before, wasReversed); return;
        }
        analysis.setPalette(state.analysisPalette, state.analysisPaletteReverse);
    };
    analysis.onSpectrumSlopeChange = [this] {
        auto &state = root_.state();
        const auto before = state.analysisSpectrumSlope;
        state.analysisSpectrumSlope = spectrumSlopeId(analysis.requestedSpectrumSlope());
        if (!root_.persist()) {
            state.analysisSpectrumSlope = before;
            analysis.restoreSlopeControls(spectrumSlopeFromId(before)); return;
        }
        analysis.setSpectrumSlope(spectrumSlopeFromId(state.analysisSpectrumSlope));
    };
}
MixViewPanel::~MixViewPanel() { setLookAndFeel(nullptr); }
void MixViewPanel::adoptViewState() {
    ownerReady_ = true;
    const auto &state = root_.state();
    analyzerDock.configure(state.mixAnalyzerSource, state.mixAnalyzerPoint, state.mixAnalyzerChannel,
                           state.mixAnalyzerWidth);
    analysis.setPalette(state.analysisPalette, state.analysisPaletteReverse);
    analysis.setSpectrumSlope(spectrumSlopeFromId(state.analysisSpectrumSlope));
    resized();
}
bool MixViewPanel::hasAnalyzerControlFocus() const {
    return AnalysisPane::anyControlsFocused() || analyzerToggle.hasKeyboardFocus(true) ||
        (analyzerDock.isVisible() && analyzerDock.hasKeyboardFocus(true)) ||
        (analysers.isVisible() && analysers.hasKeyboardFocus(true));
}
MixViewPanel::Tab MixViewPanel::tab() const noexcept {
    const auto saved = static_cast<Tab>(std::clamp(root_.state().mixViewTab, 0, kTabCount - 1));
    return saved == Tab::Stack || saved == Tab::Focus ? saved : Tab::Analysis;
}
juce::Rectangle<int> MixViewPanel::body() const noexcept {
    return appliedBody_;
}
juce::Rectangle<int> MixViewPanel::strip() const noexcept {
    return appliedStrip_;
}
juce::Rectangle<int> MixViewPanel::timeline() const noexcept {
    const auto s = strip();
    const int left = eye.getRight() + look::gap;
    return {left, s.getY() + look::border, std::max(0, s.getRight() - look::gap - left), std::max(0, s.getHeight() - 2 * look::border)};
}
juce::String MixViewPanel::referenceText() const {
    if (const auto id = root_.referenceTrack(); id != 0)
        if (const auto *t = root_.reader().findTrack(id))
            return juce::String::fromUTF8(t->name.c_str());
    return "None yet";
}
void MixViewPanel::frame(const SnapshotReader &reader) {
    const juce::Component::SafePointer<MixViewPanel> alive(this);
    const auto appearance = look::appearance();
    song.frame(reader, root_.timelineTick(), appearance);
    focusPage.setAppearance(appearance);
    mainMeter.setAppearance(appearance);
    info.setAppearance(appearance);
    analysers.setAppearance(appearance);
    channels.frame(reader);
    if (!alive) return;
    floating.setToggleState(root_.state().mixViewDetached, juce::dontSendNotification);
    if (ref.getToggleState() != root_.reference().on() || eye.getToggleState() != root_.state().showReference ||
        root_.playing()) {
        ref.setToggleState(root_.reference().on(), juce::dontSendNotification);
        eye.setToggleState(root_.state().showReference, juce::dontSendNotification);
        repaint(strip());
    }
    const int shown = static_cast<int>(tab());
    if (shown != shownTab_) {
        shownTab_ = shown;
        for (int i = 0; i < kTabCount; ++i)
            tabs[static_cast<std::size_t>(i)]->setToggleState(i == shown, juce::dontSendNotification);
        const bool focus = tab() == Tab::Focus;
        stack.setVisible(tab() == Tab::Stack || focus);
        if (focus) stack.filterChannels(focusPage.channelIds(), true);
        else if (tab() == Tab::Stack) stack.filterChannels(channels.filterMembership());
        if (!alive) return;
        focusPage.setVisible(tab() == Tab::Focus);
        spectrum.setVisible(false);
        if (!alive) return;
        analysers.setVisible(tab() == Tab::Analysis);
        if (!alive) return;
        layoutPending_ = true;
        repaint();
    }
    if (layoutPending_ || appliedAppearance_ != appearance || appliedDock_ != root_.state().mixAnalyzerDock ||
        appliedWidth_ != root_.state().mixAnalyzerWidth) resized();
    if (!alive) return;
    // STACK's rows follow the tracks; a frame that changes none of them builds nothing.
    if (stack.isVisible()) {
        stack.frame(reader);
        if (!alive) return;
    }
    if (focusPage.isVisible()) focusPage.frame(reader);
    if (!alive) return;
    mainMeter.frame(root_.sharedAnalysis, root_.analysisTrack(reader), mainMeterSource.lock());
    if (!alive) return;
    const auto selected = root_.analysisTrack(reader, true);
    info.frame(root_.sharedAnalysis, selected, analysis.view);
    if (analysers.isVisible()) analysers.frame(root_.sharedAnalysis, reader, root_.analysisTrack(reader), selected);
    if (!alive) return;
    analyzerDock.spectrum.setSpectrumLook(analysis.view.spectrumLook());
    analyzerDock.frame(root_.sharedAnalysis, root_.analysisTrack(reader), root_.analysisTrack(reader, true));
}
bool MixViewPanel::setAnalyzerDock(bool visible) {
    auto &state = root_.state();
    const bool before = state.mixAnalyzerDock;
    state.mixAnalyzerDock = visible;
    if (!root_.persist()) { state.mixAnalyzerDock = before; analyzerToggle.setToggleState(before, juce::dontSendNotification); return false; }
    resized(); return true;
}
bool MixViewPanel::setAnalyzerWidth(int width) {
    auto &state = root_.state();
    const int before = state.mixAnalyzerWidth;
    state.mixAnalyzerWidth = std::clamp(width, kDockMinimumWidth, 420);
    if (!root_.persist()) { state.mixAnalyzerWidth = before; return false; }
    analyzerDock.configure(state.mixAnalyzerSource, state.mixAnalyzerPoint, state.mixAnalyzerChannel,
                           state.mixAnalyzerWidth);
    resized(); return true;
}
bool MixViewPanel::persistAnalyzerSettings() {
    auto &state = root_.state();
    const auto before = std::array{state.mixAnalyzerSource, state.mixAnalyzerPoint, state.mixAnalyzerChannel,
                                   state.mixAnalyzerWidth};
    state.mixAnalyzerSource = analyzerDock.source(); state.mixAnalyzerPoint = analyzerDock.point();
    state.mixAnalyzerChannel = analyzerDock.channel(); state.mixAnalyzerWidth = analyzerDock.requestedWidth();
    if (!root_.persist()) {
        state.mixAnalyzerSource = before[0]; state.mixAnalyzerPoint = before[1];
        state.mixAnalyzerChannel = before[2]; state.mixAnalyzerWidth = before[3];
        analyzerDock.restoreControls(before[0], before[1], before[2], before[3]); return false;
    }
    analyzerDock.configure(state.mixAnalyzerSource, state.mixAnalyzerPoint, state.mixAnalyzerChannel,
                           state.mixAnalyzerWidth);
    resized(); return true;
}
void MixViewPanel::resized() {
    const juce::Component::SafePointer<MixViewPanel> alive(this);
    if (!ownerReady_) { layoutPending_ = true; return; }
    // Preserve the complete applied child/header/canvas geometry while an edit is
    // held. The next owner frame coalesces requested changes after release.
    if (stack.model().capture()) { layoutPending_ = true; return; }
    layoutPending_ = false;
    const auto &state = root_.state();
    appliedDock_ = state.mixAnalyzerDock; appliedWidth_ = state.mixAnalyzerWidth;
    appliedAppearance_ = look::appearance();
    const bool singleRow = getWidth() >= look::mixHeaderSingleRowWidth;
    headerHeight_ = look::mixHeaderHeight * (singleRow ? 1 : 2);
    const auto songHeight = std::min(look::mixSongHeight, std::max(0, getHeight() / 5));
    song.setBounds(0, 0, getWidth(), songHeight);
    appliedBody_ = getLocalBounds().withTrimmedTop(songHeight + headerHeight_ + look::mixReferenceHeight).reduced(look::border);
    const int railWidth = std::min(std::clamp(getWidth() / 8, look::mixMeterMinWidth, look::mixMeterMaxWidth), std::max(0, appliedBody_.getWidth() - kStackMinimumWidth));
    mainMeter.setBounds(appliedBody_.removeFromRight(railWidth));
    mainMeter.setVisible(railWidth > 0);
    if (railWidth > 0) appliedBody_.removeFromRight(std::min(look::gap, std::max(0, appliedBody_.getWidth() - kStackMinimumWidth)));
    appliedStrip_ = {look::border, songHeight + headerHeight_, std::max(0, getWidth() - 2 * look::border), look::mixReferenceHeight - look::border / 2};
    analyzerToggle.setToggleState(appliedDock_, juce::dontSendNotification);
    // The tabs along the top, from the left, as Live's view choosers sit on its band.
    int x = look::gap;
    const int y = songHeight + (look::mixHeaderHeight - look::fieldHeight) / 2;
    const int tabsWidth = std::max(0, getWidth() - look::gap * 2 -
        ((singleRow ? look::mixDockButtonWidth + look::gap : 0) +
         look::mixFloatButtonWidth + look::border));
    int remaining = tabsWidth;
    for (const auto page : pages) {
        const auto i = static_cast<int>(page);
        const int nominal = look::mixTabWidth;
        const int w = std::min(remaining, std::max(0, std::min(nominal, tabsWidth / static_cast<int>(pages.size()) - look::border / 2)));
        tabs[static_cast<std::size_t>(i)]->setBounds(x, y, w, look::fieldHeight);
        x += w + look::border / 2;
        remaining = std::max(0, remaining - w - look::border / 2);
    }
    floating.setBounds(std::max(0, getWidth() - look::gap - look::mixFloatButtonWidth), y, std::min(look::mixFloatButtonWidth, getWidth()), look::fieldHeight);
    analyzerToggle.setBounds(singleRow ? std::max(x, floating.getX() - look::mixDockButtonWidth - look::border) : look::gap,
                             y + (singleRow ? 0 : look::mixHeaderHeight),
                             std::min(look::mixDockButtonWidth, std::max(0, getWidth() - look::gap * 2)), look::fieldHeight);
    const auto s = strip();
    const int sy = s.getY() + (s.getHeight() - look::fieldHeight) / 2;
    const int refTextWidth = look::mixReferenceLabelWidth + look::mixReferenceNameWidth + look::gap * 2;
    ref.setBounds(s.getX() + refTextWidth, sy, look::mixReferenceButtonWidth, look::fieldHeight);
    eye.setBounds(ref.getRight() + look::border, sy, look::mixReferenceVisibilityWidth, look::fieldHeight);
    auto content = body();
    const bool beside = tab() == Tab::Stack || tab() == Tab::Overview;
    const bool fits = content.getWidth() >= kStackMinimumWidth + look::gap + kDockMinimumWidth &&
                      content.getHeight() >= kDockMinimumHeight;
    analyzerDock.setVisible(appliedDock_ && beside && fits);
    if (!alive) return;
    if (analyzerDock.isVisible()) {
        const int width = std::min(appliedWidth_, content.getWidth() - kStackMinimumWidth - look::gap);
        analyzerDock.setBounds(content.removeFromRight(width)); content.removeFromRight(look::gap);
        if (!alive) return;
    }
    analyzerToggle.setTooltip(appliedDock_ && beside && !fits ?
        "Analyzer dock requested. Enlarge this view to retain 320 px for channel tools and 240 by 420 px for analyzers." :
        "Show or hide meters, phase and spectrum beside the Stack.");
    const int navWidth = std::clamp(getWidth() / 6, look::mixNavigationMinWidth, look::mixNavigationMaxWidth);
    channels.setVisible(content.getWidth() >= look::mixNavigationWorkspaceWidth + navWidth);
    if (channels.isVisible()) {
        auto nav = content.removeFromLeft(navWidth);
        info.setBounds(nav.removeFromBottom(std::min(look::mixInfoHeight, nav.getHeight()/3)));
        channels.setBounds(nav);
        content.removeFromLeft(look::gap);
    }
    info.setVisible(channels.isVisible());
    if (tab() == Tab::Focus) {
        auto chains = content;
        auto graph = chains.removeFromTop(chains.getHeight() * 3 / 5);
        focusPage.setBounds(graph);
        stack.setBounds(chains.withTrimmedTop(look::gap));
    } else {
        stack.setBounds(content);
    }
    if (!alive) return;
    spectrum.setBounds(content);
    if (!alive) return;
    analysers.setBounds(content);
}
void MixViewPanel::paint(juce::Graphics &g) {
    // Live's panel: the dark band with its rounded 4 pt edge, the tabs on it, the body inside.
    g.setColour(look::band);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), look::radiusPanel);
    const auto inner = body();
    g.setColour(look::frame);
    g.fillRect(inner);
    // The ★ Reference strip: its name, [REF] and [Reference Track], then the track's clips against
    // the arrangement's length, with the playhead.
    const auto s = strip();
    g.setColour(look::panel);
    g.fillRect(s);
    g.setColour(look::text);
    g.setFont(look::font(look::fontField, true));
    const juce::String star = juce::String(juce::CharPointer_UTF8("\xe2\x98\x85"));
    g.drawText(star + " Reference", s.getX() + look::gap, s.getY(), look::mixReferenceLabelWidth, s.getHeight(), juce::Justification::centredLeft);
    g.setFont(look::font(look::fontField));
    const auto reference = root_.referenceTrack();
    g.setColour(reference != 0 ? look::text : look::textDim);
    g.drawText(referenceText(), s.getX() + look::gap + look::mixReferenceLabelWidth, s.getY(), look::mixReferenceNameWidth, s.getHeight(), juce::Justification::centredLeft, true);
    const auto line = timeline();
    g.setColour(look::lane);
    g.fillRect(line);
    const auto *track = reference != 0 ? root_.reader().findTrack(reference) : nullptr;
    if (track == nullptr) {
        g.setColour(look::textDim);
        g.setFont(look::font());
        g.drawText("Choose a reference track to see its clips here.",
                   line.reduced(look::border, 0), juce::Justification::centredLeft, true);
    } else if (line.getWidth() > 0) {
        const auto end = static_cast<double>(root_.arrangement.geometry.end(root_.reader()));
        const auto rows = root_.arrangement.geometry.rows(root_.reader());
        const float lx = static_cast<float>(line.getX()), lw = static_cast<float>(line.getWidth());
        auto xOf = [&](std::int64_t tick) { return static_cast<float>(static_cast<double>(tick) / end) * lw; };
        g.setColour(root_.arrangement.colourFor(rows.find(reference)));
        for (const auto &c : track->clips)
            g.fillRect(lx + xOf(c->posTicks), static_cast<float>(line.getY() + 2), std::max(1.f, xOf(c->lengthTicks)),
                       static_cast<float>(line.getHeight() - 4));
        const auto px = lx + xOf(root_.timelineTick());
        g.setColour(look::text);
        g.fillRect(px, static_cast<float>(line.getY()), 1.f, static_cast<float>(line.getHeight()));
    }

}
} // namespace adi::ui
