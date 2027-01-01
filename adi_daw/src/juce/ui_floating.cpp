// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_floating.hpp"
#include "ui_computer_midi_keys.hpp"
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <chrono>
#include <utility>
namespace adi::ui {
namespace {
std::vector<window_place::Monitor> asPlaces(const std::vector<MonitorArea> &screens) {
    std::vector<window_place::Monitor> out;
    for (const auto &s : screens)
        out.push_back({s.id, toPlace(s.area.isEmpty() ? s.usable : s.area), toPlace(s.usable), s.dpi, s.main});
    return out;
}
} // namespace
// WIN-02: the one placement rule (adi/ui/window_place.hpp). A record from before the monitor's area was
// kept reads as on its monitor unchanged, or, with that monitor gone, at its own coordinates.
juce::Rectangle<int> restoreFloating(const FloatingState &s, const std::vector<MonitorArea> &screens) {
    if (screens.empty())
        return {0, 0, 800, 420};
    window_place::Place p;
    p.display = s.monitor;
    p.area = {s.areaX, s.areaY, s.areaWidth, s.areaHeight};
    p.dpi = s.dpi;
    p.rect = {s.x, s.y, s.width, s.height};
    return fromPlace(window_place::restore(p, asPlaces(screens), 100, 100));
}
juce::Point<int> fitPluginPosition(const juce::DocumentWindow &frame, juce::Rectangle<int> bounds,
                                   const std::vector<MonitorArea> &screens) {
    if (screens.empty())
        return bounds.getPosition();
    const auto rect = toPlace(bounds);
    const auto places = asPlaces(screens);
    auto fitted = window_place::wholly(rect, places);
    const int index = window_place::monitorOf(rect, places);
    // A fixed-size editor can be wider than the display. Keep the side with Close in reach.
    const auto *close = frame.getCloseButton();
    if (index >= 0) {
        const auto &usable = places[static_cast<std::size_t>(index)].usable;
        if (fitted.w > usable.w && close && close->getX() > fitted.w / 2)
            fitted.x = usable.right() - fitted.w;
    }
    return {fitted.x, fitted.y};
}
juce::Point<int> firstPluginPosition(const juce::DocumentWindow &frame, const std::vector<MonitorArea> &screens,
                                     const std::vector<window_place::Rect> &others) {
    if (screens.empty())
        return frame.getPosition();
    auto home = screens.front();
    for (const auto &m : screens)
        if (m.main) {
            home = m;
            break;
        }
    const auto corner = home.usable.getPosition() + juce::Point<int>(2 * window_place::kCascade, 2 * window_place::kCascade);
    const auto start = toPlace(frame.getBounds().withPosition(corner));
    // SC-428: the cascade offset can put even the first frame beyond the work area.
    const auto placed = window_place::cascade(start, others, toPlace(home.usable));
    return fitPluginPosition(frame, fromPlace(placed), {home});
}
std::vector<MonitorArea> currentMonitors() {
    std::vector<MonitorArea> result;
    for (const auto &d : juce::Desktop::getInstance().getDisplays().displays)
        result.push_back({displayId(d), d.userBounds.toNearestInt(), d.logicalBounds.toNearestInt(),
                          static_cast<int>(d.dpi), d.isMain});
    return result;
}
AnalyserModel::AnalyserModel(std::shared_ptr<const engine::ScopeTap> tap) : tap_(std::move(tap)) {
    broker_ = std::make_shared<SharedAnalysis>([tap = tap_](std::int64_t, engine::ScopePoint) { return tap; },
                                              [](std::int64_t, engine::ScopePoint) {}, SharedAnalysis::Mode::Manual);
}
AnalyserModel::AnalyserModel(std::shared_ptr<SharedAnalysis> broker, std::int64_t track)
    : broker_(std::move(broker)), track_(track) {}
AnalyserModel::~AnalyserModel() = default;
void AnalyserModel::analyseOnce() noexcept {
    if (!broker_) return;
    try { if (!diagnostic_) diagnostic_ = broker_->acquire({track_}); broker_->pump(); } catch (...) {}
}
bool AnalyserModel::read(std::array<float, 513> &out, std::uint64_t &revision) const noexcept {
    const auto result = diagnostic_.read();
    if (!result || result->revision == revision || result->binsDbfs.size() != out.size()) return false;
    std::copy(result->binsDbfs.begin(), result->binsDbfs.end(), out.begin()); revision = result->revision;
    return true;
}
double AnalyserModel::sampleRate() const noexcept {
    if (const auto result = diagnostic_.read()) return result->sampleRate;
    return tap_ ? tap_->sampleRate() : 0;
}
AnalyserView::AnalyserView(std::shared_ptr<AnalyserModel> model) : model_(std::move(model)) {
    setName("Track spectrum");
    addAndMakeVisible(view_);
    view_.present(model_->broker(), model_->track());
}
void AnalyserView::frame() noexcept {
    view_.present(model_->broker(), model_->track()); view_.frame();
}
void AnalyserView::paint(juce::Graphics &g) {
    g.fillAll(look::editorBack);
}
namespace {
// An ADI view at its floating window's own interface zoom, as ZoomHost holds the main
// window's root: the view lays out in logical units and the transform scales it.
struct Zoomed final : juce::Component {
    explicit Zoomed(juce::Component &c) : view(c) {
        addAndMakeVisible(view);
        setSize(view.getWidth(), view.getHeight());
    }
    void resized() override {
        view.setTransform(juce::AffineTransform::scale(zoom));
        view.setBounds(0, 0, juce::roundToInt(static_cast<float>(getWidth()) / zoom),
                       juce::roundToInt(static_cast<float>(getHeight()) / zoom));
    }
    juce::Component &view;
    float zoom = 1;
};
// A floating window's name in `window.zoom` (N4): "floating:" and its key.
std::string zoomKey(const std::string &key) { return "floating:" + key; }
constexpr auto kPluginWindowPrefix = "plugin:";
constexpr auto kAnalysersKey = "Analysers";
} // namespace
struct FloatingHost::Entry final : juce::AsyncUpdater {
    std::string key;
    std::int64_t device = 0;
    bool closing = false, scaled = true, hidden = false, onTop = false, userResizable = false;
    bool installing = false, finalizing = false, polling = false;
    bool inUse() const noexcept { return installing || polling; }
    // WIN-03: an owned window (a plug-in's editor, a device's view) goes with the main window: no task
    // bar button, minimised and back with it, above it. The Mix View's window is a normal one.
    bool ownedKind = false, byOwner = false;
    std::string title; // the window's title, where it is not the key
    std::uint64_t drains = 0, pluginOpenOrder = 0;
    juce::Component::SafePointer<juce::Component> component, dock;
    juce::Rectangle<int> dockBounds, first;
    std::unique_ptr<juce::Component> owned;
    std::unique_ptr<Zoomed> zoomed; // an ADI view's, in openView's windows
    std::function<void(const SnapshotReader &)> onFrame;
    std::function<void(bool opened)> onClose;
    std::function<bool()> alive;
    void suspendAnalysers(bool suspend) {
        if (auto *pane = dynamic_cast<AnalysisPane *>(component.getComponent()))
            pane->suspend(suspend);
        if (auto *panels = dynamic_cast<MixAnalysers *>(component.getComponent()))
            panels->suspend(suspend);
    }
    struct Window final : juce::DocumentWindow, juce::KeyListener {
        Window(FloatingHost &host, Entry &entry)
            : DocumentWindow(entry.title.empty() ? entry.key : entry.title, look::ink, buttonsFor(entry), false),
              h(host),
              e(entry), clock(this, [this](double) {
                  if (!e.pluginOpenOrder)
                      followTooltips(*this, h.commands_, tips, tipDelayMs);
                  h.frame(e.key);
              }) {
            // On the desktop here, not in the base's constructor, so the kind's style flags are this
            // window's own.
            if (host.native_)
                addToDesktop(getDesktopWindowStyleFlags());
            setResizable(true, false);
            addKeyListener(this);
            // Tooltips are on in every native window (ADR-0203 d12), as the main one, and
            // follow the Settings window as it does.
            followTooltips(*this, h.commands_, tips, tipDelayMs);
        }
        // A plug-in's window has a close button only, as Live's (the director: "no plugin has a minimize
        // option"); it still goes down and comes back with the main window (WIN-03). The other windows
        // keep theirs until a sheet says otherwise.
        static int buttonsFor(const Entry &entry) noexcept {
            if (entry.key.starts_with(kPluginWindowPrefix))
                return closeButton;
            return entry.scaled ? allButtons : (closeButton | minimiseButton);
        }
        using juce::DocumentWindow::keyPressed;
        using juce::DocumentWindow::keyStateChanged;
        int getDesktopWindowStyleFlags() const override {
            auto style = DocumentWindow::getDesktopWindowStyleFlags();
            if (e.ownedKind)
                style &= ~juce::ComponentPeer::windowAppearsOnTaskbar;
            return style;
        }
        bool keyPressed(const juce::KeyPress &k, juce::Component *) override {
            if (!isEnabled())
                return false;
            // Esc closes ADI's owned tool windows. A plug-in editor stays open.
            if (e.ownedKind && !e.key.starts_with(kPluginWindowPrefix) &&
                k == juce::KeyPress(juce::KeyPress::escapeKey)) {
                closeButtonPressed();
                return true;
            }
            // SC-323 (R67). The editor has had first refusal. Neither key may
            // fall through to the song's selection when the frame gets it.
            if (e.key.starts_with(kPluginWindowPrefix) &&
                (k.isKeyCode(juce::KeyPress::deleteKey) || k.isKeyCode(juce::KeyPress::backspaceKey)))
                return true;
            const auto *mappings = h.commands_.manager.getKeyMappings();
            const auto resolved = nonLatinShortcutFallback(k);
            auto id = mappings->findCommandForKeyPress(k);
            if (id == 0 && resolved != k)
                id = mappings->findCommandForKeyPress(resolved);
            if (id == 0 && isShiftedDigitKey(k))
                id = mappings->findCommandForKeyPress(stripShiftForDigit(k));
            // SC-681: only the detached Mix View routes these edits to the song.
            if ((e.ownedKind || e.key == kAnalysersKey) &&
                (id == AppCommands::DeleteTrack || AppCommands::clipboardOrTimeCommand(id)))
                return true;
            if ((e.ownedKind || e.key == kAnalysersKey) && AppCommands::arrangementEditKey(id))
                return true;
            if (e.ownedKind && !e.scaled) {
                // SC-323: a preset field may receive a key before its text is committed.
                auto *focused = juce::Component::getCurrentlyFocusedComponent();
                if (const auto *text = dynamic_cast<const juce::TextInputTarget *>(focused);
                    text && isParentOf(focused) && text->isTextInputActive())
                    return true;
                // The editor's focused content sees this key first. When it reaches the host
                // frame, keep both native Undo and the project's remapped Undo/Redo local.
                const auto modifiers = resolved.getModifiers();
                const bool nativeUndo = (modifiers.isCommandDown() || modifiers.isCtrlDown()) &&
                    !modifiers.isAltDown() && (resolved.isKeyCode('z') || resolved.isKeyCode('Z'));
                if (nativeUndo || id == AppCommands::Undo || id == AppCommands::Redo)
                    return true;
            }
            // The zoom keys zoom this window; other shortcuts can reach the project.
            if (e.zoomed && (id == AppCommands::ZoomIn || id == AppCommands::ZoomOut)) {
                h.zoom(e.key, id == AppCommands::ZoomIn);
                return true;
            }
            if (e.key == "Mix View" && (id == AppCommands::FocusBrowser || id == AppCommands::SearchBrowser))
                return h.root_.mixViewPanel.focusChannelSearch();
            return h.commands_.key(k, h.root_, !e.ownedKind);
        }
        // A key held from here comes up here: the main window lets it go.
        bool keyStateChanged(bool isKeyDown, juce::Component *) override { return h.root_.keyStateChanged(isKeyDown); }
        void closeButtonPressed() override { h.requestClose(e.key); }
        void syncDisplayZoom() {
            if (!e.zoomed)
                return;
            const auto display = displayAt(getScreenBounds().getCentre());
            if (zoomDisplay == display)
                return;
            zoomDisplay = display;
            if (const auto kept = h.commands_.keptZoom(zoomKey(e.key), display);
                kept && !juce::approximatelyEqual(*kept, e.zoomed->zoom)) {
                e.zoomed->zoom = *kept;
                e.zoomed->resized();
            }
        }
        // WIN-02: saved once it stands still after a move, so it keeps its place after a kill; kept on a
        // screen when the displays change.
        void moved() override {
            DocumentWindow::moved();
            syncDisplayZoom();
            place.moved();
        }
        void resized() override {
            DocumentWindow::resized();
            place.moved();
        }
        // SC-328: a plug-in window resized from its edges has an edge to take. A plug-in's own native
        // view covers the window's content to the pixel, so the edge outside it is all the mouse can
        // grab; one pixel of it, as the desk showed with Surge XT's CLAP, is none in practice.
        juce::BorderSize<int> getBorderThickness() const override {
            if (e.userResizable && !isFullScreen() && !isKioskMode() && !isUsingNativeTitleBar())
                return juce::BorderSize<int>(kResizableEdge);
            return DocumentWindow::getBorderThickness();
        }
        static constexpr int kResizableEdge = 6;
        void parentSizeChanged() override {
            DocumentWindow::parentSizeChanged();
            if (keepReachable(*this, isResizable()))
                place.moved();
            syncDisplayZoom();
        }
        void minimisationStateChanged(bool minimised) override {
            if (e.component.getComponent() == &h.root_.mixViewPanel) {
                h.root_.mixViewPanel.suspendAnalysis(minimised);
                h.root_.mixViewPanel.stack.suspendParameters(minimised || e.hidden || e.closing);
                if (minimised) h.root_.mixViewPanel.stack.cancelInteractions();
            }
            e.suspendAnalysers(minimised || e.hidden || e.closing);
        }
        void visibilityChanged() override {
            // TopLevelWindow would activate each restored editor, taking focus from the project.
            if (!restoringEditorVisibility)
                DocumentWindow::visibilityChanged();
        }
        void showEditor(bool visible, bool restoring = false) {
            const bool keepMinimised = visible && std::exchange(restoreMinimised, false);
            const auto wasRestoring = std::exchange(restoringEditorVisibility, restoring || keepMinimised);
            const juce::Component::SafePointer<Window> safe(this);
            setVisible(visible);
            if (!safe)
                return;
            restoringEditorVisibility = wasRestoring;
            if (keepMinimised && isVisible() && getPeer())
                setMinimised(true);
        }
        void setEditorEnabled(bool enabled) {
            if (isEnabled() == enabled)
                return;
            if (!enabled)
                restoreMinimised = restoreMinimised || isMinimised();
            const juce::Component::SafePointer<Window> safe(this);
            setEnabled(enabled);
            if (safe)
                showEditor(enabled && !e.hidden && !e.byOwner && !e.closing, enabled);
        }
        FloatingHost &h;
        Entry &e;
        std::unique_ptr<juce::TooltipWindow> tips;
        int tipDelayMs = 0;
        std::string zoomDisplay;
        PlaceWatch place;
        juce::VBlankAttachment clock;
        bool restoringEditorVisibility = false;
        bool restoreMinimised = false;
    };
    std::unique_ptr<Window> window;
    void handleAsyncUpdate() override {
        if (!window || closing || inUse() || !window->h.root_.isEnabled())
            return;
        // Native editors may pump messages when polled. Hold this entry until the call returns.
        const juce::ScopedValueSetter<bool> active(polling, true);
        followTooltips(*window, window->h.commands_, window->tips, window->tipDelayMs);
        if (!closing)
            window->h.drainFrame(*this);
    }
};
FloatingHost::FloatingHost(AdiRootComponent &r, AppCommands &c, ViewStateStore &s,
                           engine::ProjectView &p, std::function<bool(std::int64_t)> alive,
                           bool native)
    : root_(r), commands_(c), states_(s), project_(p), alive_(std::move(alive)), native_(native) {}
FloatingHost::~FloatingHost() {
    // The main window's activation and minimise callbacks never reach a host that is gone (WIN-03).
    if (root_.pluginHost == this)
        root_.pluginHost = nullptr;
    closeAll(true);
}
bool FloatingHost::entryAlive(const Entry &e) const {
    return alive_(e.device) && (!e.alive || e.alive());
}
bool FloatingHost::live(const std::string &key) const {
    const auto it = entries_.find(key);
    return it != entries_.end() && !it->second->closing && entryAlive(*it->second);
}
bool FloatingHost::install(std::unique_ptr<Entry> e) {
    if (closingAll_ || (e->key.starts_with(kPluginWindowPrefix) && !root_.isEnabled()) || entries_.contains(e->key) ||
        !e->component || !entryAlive(*e)) {
        auto onClose = std::move(e->onClose);
        e.reset();
        if (onClose)
            onClose(false);
        return false;
    }
    const auto key = e->key;
    auto *raw = e.get();
    if (key.starts_with(kPluginWindowPrefix)) raw->pluginOpenOrder = ++pluginOpenOrder_;
    entries_[key] = std::move(e);
    const juce::ScopedValueSetter<bool> installing(raw->installing, true);
    raw->window = std::make_unique<Entry::Window>(*this, *raw);
    if (raw->owned && raw->scaled)
        raw->zoomed = std::make_unique<Zoomed>(*raw->component);
    if (raw->owned && !raw->scaled) {
        // A plug-in's own window takes the plug-in's size: the window fits it; it is resized from
        // outside only when the plug-in can be (`userResizable`, SC-328), each size then asked of the
        // plug-in, and that is decided here, before the window is on the screen (SC-322). A kept place
        // moves it, never sizes it.
        raw->window->setContentNonOwned(raw->component.getComponent(), true);
        raw->window->setResizable(raw->userResizable, false);
        if (const auto kept = states_.loadFloating(key); !kept.monitor.empty()) {
            const auto screens = currentMonitors();
            raw->window->setTopLeftPosition(restoreFloating(kept, screens).getTopLeft());
            // SC-428: at its kept place but at the plug-in's own size, it could run off the screen: moved,
            // never resized, to lie on the monitor it stands on with Close reachable.
            raw->window->setTopLeftPosition(fitPluginPosition(*raw->window, raw->window->getBounds(), screens));
        }
        else {
            const auto screens = currentMonitors();
            const Entry *previous = nullptr;
            if (raw->pluginOpenOrder)
                for (const auto &[otherKey, other] : entries_)
                    if (other.get() != raw && other->pluginOpenOrder && other->window && shown(otherKey) &&
                        (!previous || other->pluginOpenOrder > previous->pluginOpenOrder))
                        previous = other.get();
            if (previous) {
                const auto corner = previous->window->getPosition() + juce::Point<int>(7, 12);
                const auto bounds = raw->window->getBounds().withPosition(corner);
                raw->window->setTopLeftPosition(screens.empty() ? corner :
                    fitPluginPosition(*raw->window, bounds, screens));
            } else if (!screens.empty()) {
                std::vector<window_place::Rect> others;
                for (const auto &[k, other] : entries_)
                    if (other.get() != raw && other->window)
                        others.push_back(toPlace(other->window->getBounds()));
                raw->window->setTopLeftPosition(firstPluginPosition(*raw->window, screens, others));
            }
        }
        updateVisibility(*raw);
        save(*raw, true);
        raw->window->place.save = [this, raw] { save(*raw, true); };
        return true;
    }
    raw->window->setContentNonOwned(raw->zoomed ? static_cast<juce::Component *>(raw->zoomed.get())
                                                : raw->component.getComponent(),
                                    false);
    if (const auto kept = states_.loadFloating(key); kept.monitor.empty() && !raw->first.isEmpty()) {
        // Never placed: the content where `first` says, the title bar above it, clamped onto its monitor.
        const auto wanted = raw->window->getContentComponentBorder().addedTo(raw->first);
        const auto screens = currentMonitors();
        if (screens.empty()) {
            raw->window->setBounds(wanted);
        } else {
            const auto places = asPlaces(screens);
            const auto original = toPlace(wanted);
            const auto &monitor = places[static_cast<std::size_t>(window_place::monitorOf(original, places))];
            // Keep the exact docked size and placement if the title is already reachable.
            raw->window->setBounds(window_place::reachable(original, places)
                                       ? wanted
                                       : fromPlace(window_place::keptReachable(original, monitor.usable)));
        }
    } else if (kept.monitor.empty()) {
        // Never placed and nowhere asked: cascaded off the windows already open (WIN-02).
        const auto screens = currentMonitors();
        const auto start = restoreFloating(kept, screens);
        std::vector<window_place::Rect> others;
        for (const auto &[k, other] : entries_)
            if (other.get() != raw && other->window)
                others.push_back(toPlace(other->window->getBounds()));
        const auto places = asPlaces(screens);
        const int primaryIndex = window_place::mainOf(places);
        const auto usable = primaryIndex >= 0 ? places[static_cast<std::size_t>(primaryIndex)].usable : toPlace(start);
        raw->window->setBounds(fromPlace(window_place::cascade(toPlace(start), others, usable)));
    } else
        raw->window->setBounds(restoreFloating(kept, currentMonitors()));
    // An ADI view's window opens at the zoom kept for it on its display (N4).
    if (raw->zoomed) {
        raw->window->zoomDisplay = displayAt(raw->window->getBounds().getCentre());
        if (const auto kept = commands_.keptZoom(zoomKey(key), raw->window->zoomDisplay)) {
            raw->zoomed->zoom = *kept;
            raw->zoomed->resized();
        }
    }
    updateVisibility(*raw);
    save(*raw, true);
    raw->window->place.save = [this, raw] { save(*raw, true); };
    return true;
}
bool FloatingHost::detach(const std::string &key, std::int64_t id, juce::Component &component,
                          juce::Component &dock, std::function<void(const SnapshotReader &)> fn,
                          juce::Rectangle<int> first) {
    auto e = std::make_unique<Entry>();
    e->key = key;
    e->device = id;
    e->component = &component;
    e->dock = &dock;
    e->dockBounds = component.getBounds();
    e->first = first;
    e->onFrame = std::move(fn);
    return install(std::move(e));
}
bool FloatingHost::openView(const std::string &key, std::int64_t id,
                            std::unique_ptr<juce::Component> component,
                            std::function<void(const SnapshotReader &)> fn, bool scaled, std::string title,
                            bool userResizable, std::function<void(bool opened)> onClose,
                            std::function<bool()> alive) {
    auto e = std::make_unique<Entry>();
    e->key = key;
    e->title = std::move(title);
    e->device = id;
    e->component = component.get();
    e->owned = std::move(component);
    e->onFrame = std::move(fn);
    e->onClose = std::move(onClose);
    e->alive = std::move(alive);
    e->scaled = scaled;
    e->userResizable = userResizable;
    e->ownedKind = true;
    return install(std::move(e));
}
void FloatingHost::show(const std::string &key, bool on) {
    const auto it = entries_.find(key);
    if (it == entries_.end() || (key.starts_with(kPluginWindowPrefix) && !root_.isEnabled()))
        return;
    auto &e = *it->second;
    e.hidden = !on;
    e.suspendAnalysers(!on || e.closing || (e.window && e.window->isMinimised()));
    if (e.component.getComponent() == &root_.mixViewPanel)
        root_.mixViewPanel.stack.suspendParameters(!on || e.closing || (e.window && e.window->isMinimised()));
    updateVisibility(e);
}
void FloatingHost::updateVisibility(Entry &e) {
    if (!e.window || e.closing)
        return;
    const bool visible = !e.hidden && !e.byOwner;
    if (e.key.starts_with(kPluginWindowPrefix))
        e.window->showEditor(visible && root_.isEnabled());
    else if (native_)
        e.window->setVisible(visible);
}
void FloatingHost::setPluginEditorsEnabled(bool enabled) {
    for (const auto &key : keys(kPluginWindowPrefix)) {
        const auto it = entries_.find(key);
        if (it != entries_.end() && it->second->window)
            it->second->window->setEditorEnabled(enabled);
    }
}
void FloatingHost::ownerMinimised(bool minimised) {
    for (auto &[key, e] : entries_)
        if (e->ownedKind && e->window) {
            e->byOwner = minimised;
            updateVisibility(*e);
        }
}
void FloatingHost::ownerToFront() {
#if JUCE_LINUX || JUCE_BSD
    // JUCE's X11 toFront activates the window whatever it is asked (_NET_ACTIVE_WINDOW): it would take the
    // keys from the main window and bring back one the user minimised. On X11 the owned windows wait for
    // the transient-for hint, with the other platforms' owner windows.
    return;
#else
    // A raise that takes no focus; a window the user minimised stays down (Windows' toFront restores one).
    for (auto &[key, e] : entries_)
        if (e->ownedKind && e->window && !e->closing && e->window->isVisible() && !e->window->isMinimised())
            e->window->toFront(false);
#endif
}
bool FloatingHost::blocksSongEditFocused() const {
    for (const auto &[key, entry] : entries_) {
        if (!entry || entry->closing || entry->hidden || (!entry->ownedKind && key != kAnalysersKey))
            continue;
        const auto *window = entry->window.get();
        if (window && window->isShowing() &&
            (window->hasKeyboardFocus(true) || (native_ && window->isActiveWindow())))
            return true;
    }
    return false;
}
bool FloatingHost::owned(const std::string &key) const {
    const auto it = entries_.find(key);
    return it != entries_.end() && it->second->ownedKind;
}
bool FloatingHost::withOwner(const std::string &key) const {
    const auto it = entries_.find(key);
    return it != entries_.end() && it->second->byOwner;
}
bool FloatingHost::taskbarButton(const std::string &key) const {
    const auto it = entries_.find(key);
    return it != entries_.end() && it->second->window &&
           (it->second->window->getDesktopWindowStyleFlags() & juce::ComponentPeer::windowAppearsOnTaskbar) != 0;
}
bool FloatingHost::shown(const std::string &key) const {
    const auto it = entries_.find(key);
    return it != entries_.end() && !it->second->hidden && !it->second->closing &&
           (!key.starts_with(kPluginWindowPrefix) || root_.isEnabled());
}
void FloatingHost::setAlwaysOnTop(const std::string &key, bool onTop) {
    const auto it = entries_.find(key);
    if (it == entries_.end())
        return;
    it->second->onTop = onTop;
    if (!it->second->window)
        return;
    // SC-313: an owned window floats above ADI's own window, not above every program.
    if (native_ && it->second->ownedKind &&
        floatAboveOwner(*it->second->window, root_.getTopLevelComponent(), onTop)) {
        it->second->window->setAlwaysOnTop(false);
        return;
    }
    it->second->window->setAlwaysOnTop(onTop);
}
bool FloatingHost::floatAboveOwner(juce::Component &window, juce::Component *owner, bool on) {
#if JUCE_WINDOWS
    auto *peer = window.getPeer();
    auto *ownerPeer = owner != nullptr ? owner->getPeer() : nullptr;
    if (peer == nullptr || (on && ownerPeer == nullptr))
        return false;
    const auto hwnd = static_cast<HWND>(peer->getNativeHandle());
    // A topmost window stays topmost whatever its owner: take that off first.
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT,
                      on ? reinterpret_cast<LONG_PTR>(static_cast<HWND>(ownerPeer->getNativeHandle())) : 0);
    return true;
#else
    juce::ignoreUnused(window, owner, on);
    return false;
#endif
}
bool FloatingHost::nativelyOwnedBy(juce::Component &window, juce::Component &owner) {
#if JUCE_WINDOWS
    auto *peer = window.getPeer();
    auto *ownerPeer = owner.getPeer();
    return peer != nullptr && ownerPeer != nullptr &&
           GetWindow(static_cast<HWND>(peer->getNativeHandle()), GW_OWNER) == static_cast<HWND>(ownerPeer->getNativeHandle());
#else
    juce::ignoreUnused(window, owner);
    return false;
#endif
}
bool FloatingHost::nativelyTopmost(juce::Component &window) {
#if JUCE_WINDOWS
    auto *peer = window.getPeer();
    return peer != nullptr &&
           (GetWindowLongPtrW(static_cast<HWND>(peer->getNativeHandle()), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
#else
    juce::ignoreUnused(window);
    return false;
#endif
}
bool FloatingHost::alwaysOnTop(const std::string &key) const {
    const auto it = entries_.find(key);
    return it != entries_.end() && it->second->onTop;
}
std::vector<std::string> FloatingHost::keys(const std::string &prefix) const {
    std::vector<std::string> out;
    for (const auto &[key, entry] : entries_)
        if (key.rfind(prefix, 0) == 0)
            out.push_back(key);
    return out;
}
void FloatingHost::frame(const std::string &key) {
    auto it = entries_.find(key);
    if (it == entries_.end())
        return;
    auto &e = *it->second;
    if (e.closing || e.inUse())
        return;
    if (e.pluginOpenOrder) {
        // DF-W53: an editor can resize across displays and change its vblank listener.
        // Coalesce ticks on the entry itself so a reopened editor cannot inherit them.
        if (root_.isEnabled())
            e.triggerAsyncUpdate();
        return;
    }
    drainFrame(e);
}
void FloatingHost::settleEditorFrame(const std::string &key) {
    if (auto it = entries_.find(key); it != entries_.end())
        it->second->handleUpdateNowIfNeeded();
}
void FloatingHost::drainFrame(Entry &e) {
    if (!entryAlive(e)) {
        requestClose(e.key);
        return;
    }
    SnapshotReader reader(project_.current());
    ++e.drains;
    if (e.onFrame)
        e.onFrame(reader);
}
bool FloatingHost::zoom(const std::string &key, bool in) {
    const auto it = entries_.find(key);
    if (it == entries_.end() || !it->second->zoomed)
        return false;
    auto &zoomed = *it->second->zoomed;
    const auto next = nextZoom(zoomed.zoom, in);
    if (!next)
        return false;
    zoomed.zoom = *next;
    zoomed.resized();
    // Kept for this window on the display it stands on, for the next time it opens (N4).
    if (std::string why; !commands_.keepZoom(zoomKey(key), displayAt(it->second->window->getBounds().getCentre()),
                                             zoomed.zoom, why))
        root_.say("The zoom is not kept for the next launch: " + why);
    else
        root_.status.showZoom(zoomed.zoom);
    return true;
}
float FloatingHost::zoomOf(const std::string &key) const {
    const auto it = entries_.find(key);
    return it == entries_.end() || !it->second->zoomed ? 1.f : it->second->zoomed->zoom;
}
void FloatingHost::save(Entry &e, bool open) {
    auto state = states_.loadFloating(e.key);
    const auto b = e.window->getBounds();
    state.x = b.getX();
    state.y = b.getY();
    state.width = b.getWidth();
    state.height = b.getHeight();
    state.open = open;
    // The monitor showing most of it, with its area and DPI then (WIN-02).
    const auto at = window_place::placeOf(toPlace(b), false, asPlaces(currentMonitors()));
    if (!at.display.empty()) {
        state.monitor = at.display;
        state.areaX = at.area.x;
        state.areaY = at.area.y;
        state.areaWidth = at.area.w;
        state.areaHeight = at.area.h;
        state.dpi = at.dpi;
    }
    std::string ignored;
    states_.saveFloating(e.key, state, ignored);
}
void FloatingHost::flushPlaces() {
    for (auto &[key, e] : entries_)
        if (e->window)
            e->window->place.flush();
}
void FloatingHost::close(const std::string &key) {
    closeEntry(key, false);
}
void FloatingHost::closeEntry(const std::string &key, bool remember) {
    auto it = entries_.find(key);
    if (it == entries_.end() || it->second->finalizing)
        return;
    auto &e = *it->second;
    if (e.inUse()) {
        requestClose(key);
        return;
    }
    // SDK callbacks can pump messages as the editor hides, tears down or serializes.
    // Hold the entry until it finishes so no reentrant close or open can reuse its key.
    e.closing = true;
    e.finalizing = true;
    // DF-W54: hiding or destroying native content can pump messages. Disconnect both clocks first.
    e.window->clock = juce::VBlankAttachment{};
    e.cancelPendingUpdate();
    e.onFrame = nullptr;
    auto onClose = std::move(e.onClose);
    e.window->place.save = nullptr; // closed: its last place is the one saved now
    save(e, remember);
    if (e.component.getComponent() == &root_.mixViewPanel)
        root_.mixViewPanel.stack.suspendParameters(true);
    // Gone before its content leaves it: an empty window never shows (the director's R3).
    e.window->setVisible(false);
    e.window->clearContentComponent();
    if (e.dock && e.component) {
        e.dock->addAndMakeVisible(e.component);
        e.component->setBounds(e.dockBounds);
        if (e.component.getComponent() == &root_.mixViewPanel &&
            (!root_.state().mixView || root_.state().mixViewDetached))
            e.component->setVisible(false);
    }
    // The native view tears down with its parent window still alive (SC-321).
    e.zoomed.reset();
    e.owned.reset();
    if (onClose)
        onClose(true);
    entries_.erase(it);
}
void FloatingHost::requestClose(const std::string &key) {
    const auto it = entries_.find(key);
    if (it == entries_.end() || it->second->closing)
        return;
    it->second->closing = true;
    it->second->suspendAnalysers(true);
    if (it->second->component.getComponent() == &root_.mixViewPanel)
        root_.mixViewPanel.stack.suspendParameters(true);
    if (it->second->window)
        it->second->window->setVisible(false);
}
bool FloatingHost::changingWindows() const noexcept {
    return closingAll_ || root_.openingPluginWindow() ||
           std::any_of(entries_.begin(), entries_.end(), [](const auto &item) {
               return item.second->inUse() || item.second->finalizing;
           });
}
void FloatingHost::collect() {
    if (changingWindows())
        return;
    for (;;) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [this](const auto &item) {
            const auto &e = *item.second;
            return !e.inUse() && !e.finalizing && (e.closing || !entryAlive(e));
        });
        if (it == entries_.end())
            return;
        closeEntry(it->first, false);
    }
}
void FloatingHost::closeAll(bool remember) {
    if (closingAll_)
        return;
    const juce::ScopedValueSetter<bool> closing(closingAll_, true);
    for (;;) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [](const auto &item) {
            return !item.second->inUse() && !item.second->finalizing;
        });
        if (it == entries_.end())
            return;
        closeEntry(it->first, remember);
    }
}
namespace {
constexpr const char *kMixViewKey = "Mix View";
}
bool detachMixView(FloatingHost &host, AdiRootComponent &root, bool detach) {
    root.mixViewPanel.stack.cancelInteractions();
    root.devices.cancelFunctionInteractions();
    root.mixViewPanel.suspendAnalysis(false);
    if (!detach) {
        // Back where it docks: the host returns the panel to the root, which lays it out.
        host.close(kMixViewKey);
        return root.setMixView(root.state().mixView, false);
    }
    if (!root.setMixView(true, true))
        return false;
    if (host.content(kMixViewKey) != nullptr)
        return true;
    auto &panel = root.mixViewPanel;
    // Its first window opens where it stands docked, at its size; after that, where it was left.
    if (host.detach(kMixViewKey, 0, panel, root, [&panel](const SnapshotReader &reader) { panel.frame(reader); },
                    root.localAreaToGlobal(root.mixViewDock())))
        return true;
    root.setMixView(true, false);
    return false;
}
bool toggleMixViewWindow(FloatingHost &host, AdiRootComponent &root) {
    if (!host.shown(kMixViewKey)) {
        if (host.content(kMixViewKey) != nullptr)
            host.close(kMixViewKey);
        return detachMixView(host, root, true);
    }
    host.close(kMixViewKey);
    return root.setMixView(false, true);
}
void syncMixView(FloatingHost &host, AdiRootComponent &root, bool restore) {
    const auto &state = root.state();
    if (!state.mixView || !state.mixViewDetached || host.content(kMixViewKey) != nullptr)
        return;
    if (restore)
        detachMixView(host, root, true);
    else
        root.setMixView(false, true); // its window was closed by its own button
}
bool FloatingHost::openAnalysers() {
    // This window has a place of its own, like Mix View. The single-channel
    // detach button keeps its existing "Analysis" window and key.
    constexpr auto key = kAnalysersKey;
    if (const auto existing = entries_.find(key); existing != entries_.end()) {
        auto &entry = *existing->second;
        if (entry.installing || entry.finalizing || !entry.window) return false;
        entry.closing = false; // a second open before collect processes a close
        const bool native = native_;
        const juce::Component::SafePointer<Entry::Window> safe(entry.window.get());
        show(key, true);
        if (native && safe) safe->setMinimised(false);
        if (native && safe) safe->toFront(true);
        return safe != nullptr;
    }
    auto panels = std::make_unique<MixAnalysers>();
    panels->detail.view.applyInputSettings(root_.commandSettings());
    panels->startFromInfo(root_.mixViewPanel.analysis, root_.infoSpectrum, root_.sharedAnalysis);
    auto entry = std::make_unique<Entry>();
    entry->key = key;
    entry->component = panels.get();
    entry->onFrame = [this, view = panels.get()](const SnapshotReader &reader) {
        view->frame(root_.sharedAnalysis, reader, root_.analysisTrack(reader), root_.analysisTrack(reader, true),
                    root_.projectViewGeneration());
    };
    entry->owned = std::move(panels);
    return install(std::move(entry));
}

bool showAnalyzerWindow(FloatingHost &host, AdiRootComponent &root, std::int64_t track) {
    constexpr const char *key = "Analysis";
    if (track <= 0) track = root.analysisTrack();
    if (track != 0 && !root.reader().findTrack(track)) return false;
    if (track != 0 && track != root.analysisTrack() &&
        track != root.arrangement.geometry.selection.track && root.reader().findTrack(track)) {
        root.arrangement.geometry.selection.track = track;
        root.publishSelection();
    }
    if (auto *existing = dynamic_cast<AnalysisPane *>(host.content(key))) {
        existing->setSource(track == root.analysisTrack() ? AnalysisPane::Source::Main : AnalysisPane::Source::Selected);
        host.show(key, true); return true;
    }
    auto pane = std::make_unique<AnalysisPane>();
    pane->setSize(800, 420);
    pane->view.applyInputSettings(root.commandSettings());
    const auto &settings = root.mixViewPanel.analysis.detail;
    pane->view.setClassicControls(settings.view.classicControls());
    pane->setMode(settings.mode());
    pane->view.setFilledSpectrumCurve(settings.view.filledSpectrumCurve());
    pane->setPoint(settings.point());
    pane->view.setChannel(settings.view.channel());
    pane->channelBox.setSelectedId(static_cast<int>(pane->view.channel()) + 1, juce::dontSendNotification);
    pane->setPalette(settings.view.palette(), settings.view.paletteReversed());
    pane->setSpectrumSlope(settings.view.spectrumSlope());
    pane->setSpectrumScale(settings.view.spectrumScale());
    pane->setHistoryMotion(settings.view.historyMotion());
    pane->setSource(track == root.analysisTrack() ? AnalysisPane::Source::Main : AnalysisPane::Source::Selected);
    pane->expandButton.setButtonText("Mix View");
    pane->onExpand = [&host, owner = juce::Component::SafePointer<AdiRootComponent>(&root),
                     source = juce::Component::SafePointer<AnalysisPane>(pane.get())](std::int64_t channel) {
        if (!owner || !source) return;
        const auto mode = source->mode();
        if (!owner->state().mixView) {
            const bool opened = owner->state().mixViewDetached ? detachMixView(host, *owner.getComponent(), true)
                                                               : owner->setMixView(true, false);
            if (!opened || !owner) return;
        }
        if (owner->state().mixViewDetached && !host.shown(kMixViewKey)) {
            host.show(kMixViewKey, true);
            if (!owner) return;
        }
        // An ordinary open may choose Focus when several channels are soloed.
        if (owner->mixViewPanel.tab() != MixViewPanel::Tab::Analysis &&
            !owner->chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Analysis)))
            return;
        if (!owner) return;

        const SnapshotReader snapshot(owner->current());
        if (channel <= 0 || !snapshot.findTrack(channel)) {
            channel = owner->analysisTrack(snapshot, true);
            if (channel == 0) channel = owner->analysisTrack(snapshot);
        }
        if (channel > 0) {
            owner->arrangement.geometry.selection.track = channel;
            owner->publishSelection();
            if (!owner) return;
        }
        auto &analysis = owner->mixViewPanel.analysis;
        analysis.followSelection(channel != owner->analysisTrack(snapshot));
        analysis.setMode(mode);
        if (owner) owner->mixViewPanel.frame(snapshot);
    };
    auto *view = pane.get();
    return host.openView(key, 0, std::move(pane), [&root, view](const SnapshotReader &reader) {
        view->frame(root.sharedAnalysis, root.analysisTrack(reader), root.analysisTrack(reader, true));
    }, true, "Analysis");
}
juce::Component *FloatingHost::content(const std::string &key) const {
    auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : it->second->component.getComponent();
}
juce::Component *FloatingHost::window(const std::string &key) const {
    auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : it->second->window.get();
}
bool FloatingHost::hasTooltips(const std::string &key) const {
    auto it = entries_.find(key);
    return it != entries_.end() && it->second->window && it->second->window->tips != nullptr;
}
std::uint64_t FloatingHost::drains(const std::string &key) const {
    auto it = entries_.find(key);
    return it == entries_.end() ? 0 : it->second->drains;
}
} // namespace adi::ui
