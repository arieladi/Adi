// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/settings/registry.hpp"
#include "adi/settings/store.hpp"
#include "adi/ui/settings_tabs.hpp"
#include "ui_place.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
namespace adi::ui {
class SettingsPanel;
// One setting on its page: its name on the left, its value on the right, as Live's
// Settings draw them, with the scope's mark when it is not the application's (R-03).
class SettingRow final : public juce::Component, public juce::SettableTooltipClient {
  public:
    SettingRow(SettingsPanel &, const settings::Setting &);
    void paint(juce::Graphics &) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent &) override;
    void focusOfChildComponentChanged(FocusChangeType) override;
    bool keyFocused() const noexcept { return keyFocus_; }
    // Shows the value in force, from the store.
    void refresh();
    const settings::Setting &setting;
    std::unique_ptr<juce::Component> control;
    // Live 11's Preferences, measured: names 17 units into the page, controls at 191, a
    // chooser 197 wide and a switch or value box 97, on a 21-unit pitch.
    static constexpr int kHeight = 21, kLabelX = 17, kControlX = 191, kWide = 197, kNarrow = 97;

  private:
    void commit(const settings::Value &);
    SettingsPanel &panel_;
    std::unique_ptr<juce::TextButton> pathPicker_;
    const bool available_;
    bool keyFocus_ = false;
    bool clickFocus_ = false; // the control has the focus a click gave it
};
// A page's head that holds some of its page's settings among its own controls, where Live has them
// (the Audio page's Driver Error Compensation among the latencies, Live 11's Preferences). The row
// stays the panel's, which keeps it up to date and writes its changes; the head places it.
class SettingsPageHead {
  public:
    virtual ~SettingsPageHead() = default;
    // True when the head holds `key`'s row: it has taken `row` as its child at its place.
    virtual bool hold(const std::string &key, SettingRow &row) = 0;
    // The panel has released the previous page's rows.
    virtual void clearHeld() {}
    // Re-read the head's own controls after settings were updated or restored.
    virtual void refreshFromSettings() {}
};
// A page's or a group's heading, as Live's: the words in bold, a rule to the page's edge.
class SettingsHeading final : public juce::Component {
  public:
    explicit SettingsHeading(const juce::String &);
    void paint(juce::Graphics &) override;
    static constexpr int kHeight = 25;
};
// The page chooser: Live's ten tabs down the left, then ADI's own, a word to a line, the open
// one joined to its page (R-01). Taller than the window, the column scrolls with the wheel and
// keeps the open tab in view.
class SettingsPageList final : public juce::Component {
  public:
    explicit SettingsPageList(SettingsPanel &);
    void paint(juce::Graphics &) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    bool keyPressed(const juce::KeyPress &) override;
    // Each page's tab, top to bottom, where the column's scroll puts it.
    std::vector<juce::Rectangle<int>> tabs() const;
    // A page's name as its tab shows it: one word to a line, "&" and commas dropped.
    static juce::StringArray lines(const std::string &page);
    // The tabs' whole height, scrolled or not; and how far they are scrolled.
    int contentHeight() const;
    int scroll() const noexcept { return scroll_; }
    void scrollTo(int y);
    // Scrolls the open tab into view.
    void reveal();
    // The gap between Live's ten tabs and ADI's own pages.
    static constexpr int kOwnGap = 10;

  private:
    SettingsPanel &panel_;
    int scroll_ = 0;
};
// SC-651: Live 12's busy wheel beside Cancel on the Plug-Ins page while the plug-ins are scanned; it
// turns only while it shows, its window's closing and opening included.
class SettingsSpinner final : public juce::Component, private juce::Timer {
  public:
    void paint(juce::Graphics &) override;
    bool turning() const { return isTimerRunning(); }

  private:
    void timerCallback() override;
    void follow();
    struct Watch final : juce::ComponentMovementWatcher {
        explicit Watch(SettingsSpinner &s) : ComponentMovementWatcher(&s), spinner(s) {}
        using ComponentMovementWatcher::componentMovedOrResized;
        using ComponentMovementWatcher::componentVisibilityChanged;
        void componentMovedOrResized(bool, bool) override {}
        void componentPeerChanged() override { spinner.follow(); }
        void componentVisibilityChanged() override { spinner.follow(); }
        SettingsSpinner &spinner;
    };
    Watch watch_{*this};
    int step_ = 0;
};
// Live's Settings window (ADR-0203 d11, Master Reference V.1): the page chooser on the
// left and one page at a time, values as switches, choosers and value boxes; REAPER's Find
// box above; the hovered setting's help in a line at the foot; every change applied and
// written at once, with no OK button; Esc closes. The pages are Live's ten tabs in Live's
// order, then ADI's own (`settingsTabs`, ADR-0203 d11), each reading and writing the registry.
class SettingsPanel final : public juce::Component, private juce::ComponentListener {
  public:
    // `audioDevices` makes the Audio page's device chooser, where the application has an
    // audio device to choose.
    SettingsPanel(settings::AppSettings &,
                  std::function<std::unique_ptr<juce::Component>()> audioDevices = {});
    ~SettingsPanel() override;
    void paint(juce::Graphics &) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress &) override;
    void showPage(const std::string &);
    const std::string &page() const noexcept { return page_; }
    const std::vector<std::string> &pageNames() const noexcept { return pageNames_; }
    // REAPER's Find (R-02): every setting matching each word, from every page.
    void find(const juce::String &query);
    bool finding() const noexcept { return search.getText().isNotEmpty(); }
    void setHelp(const juce::String &);
    const juce::String &help() const noexcept { return help_; }
    // Writes one value and saves the file; the help line says why when it cannot.
    bool change(const settings::Setting &, const settings::Value &);
    bool acceptLibraryFolder(const settings::Setting &, const juce::File &);
    settings::Value value(const settings::Setting &) const;
    bool testTone() const noexcept { return testTone_; }
    void stopTestTone();
    const std::vector<std::unique_ptr<SettingRow>> &rows() const noexcept { return rows_; }
    // Shows the values in force again, after something else changed them (the audio
    // device's own chooser, the agent).
    void refreshValues();
    juce::Component *audioDevices() const noexcept { return audio_.get(); }
    settings::AppSettings &store;
    std::function<void()> onClose;
    // After every value the window sets, so what the application keeps of the settings
    // follows at once (no OK button: a change applies as it is made).
    std::function<void()> onChange;
    // Before Audio > Restore Defaults mutates `audio.*`, so live recording or export can refuse
    // the reset without changing settings on disk or promising an unscheduled deferred apply.
    std::function<bool(std::string &why)> canRestoreAudioDefaults;
    // After Audio > Restore Defaults resets `audio.*`, so the live device manager
    // reopens with the restored defaults instead of overwriting them on the next event.
    std::function<void()> onRestoreAudioDefaults;
    juce::TextEditor search;
    SettingsPageList pageList{*this};
    juce::TextButton defaults{"Restore Defaults"};
    juce::TextButton restoreWarnings{"Restore \"Don't Show Again\" Warnings"};
    // SC-162: Restore Defaults asks first, for it cannot be undone. The button calls `onAskRestoreDefaults`
    // with the page and the reset to run on yes, when set (the tests' seam); otherwise it shows the question.
    std::function<void(const std::string &page, std::function<void()> restore)> onAskRestoreDefaults;
    // Puts every application setting on the page shown back to its default, at once, and saves.
    void restoreDefaults();
    // Live's Rescan on the Plug-Ins page (DF-W34): scans the plug-in folders again in the background.
    // Shown on that page only, and only where the application can scan (`onRescanPlugins` set).
    juce::TextButton rescanPlugins{"Rescan"};
    // Returns why the scan did not start; empty when it runs.
    std::function<std::string()> onRescanPlugins;
    // SC-651: while a scan runs, Cancel and a spinner stand in Rescan's place and the Plug-Ins controls are
    // greyed, as Live 12's; Cancel calls `onCancelPluginScan`. The application says when a scan runs.
    juce::TextButton cancelPluginScan{"Cancel"};
    SettingsSpinner pluginScanSpinner;
    std::function<void()> onCancelPluginScan;
    void setPluginScanning(bool scanning);
    // The Tempo & MIDI page's MIDI Ports table (SRF-05), where the application has ports to list: made
    // the first time the page shows, at the page's head, in place of the `midi.ports` record's row.
    std::function<std::unique_ptr<juce::Component>()> midiPorts;
    juce::Component *midiPortsTable() const noexcept { return midi_.get(); }
    // The Shortcuts page's key editor (WIN-04), where the application has commands to map: made the first
    // time the page shows, in place of the `shortcuts.overrides` record's row.
    std::function<std::unique_ptr<juce::Component>()> shortcutKeys;
    juce::Component *shortcutsEditor() const noexcept { return shortcuts_.get(); }
    // Lays the page out again where it stands (the MIDI Ports table grew or shrank), keeping its rows and
    // where it is scrolled to.
    void relayout() { layoutRows(); }
    // Live's tab column and the page's frame; ADI's help line and buttons at its foot.
    static constexpr int kPageListWidth = 94, kHelpHeight = 58;

  private:
    friend class SettingRow;
    void choosePath(const settings::Setting &);
    void clearRows();
    juce::Component *showEditor(const std::string &name);
    void addSetting(const settings::Setting &, juce::Component *editor);
    void layoutRows();
    // Rescan or Cancel with the spinner, Restore Defaults, and the Plug-Ins rows, for the scan and `onPage`.
    void showPluginScan(bool onPage);
    bool pluginScanning_ = false;
    std::vector<std::string> pageNames_;
    std::string page_;
    juce::String help_;
    std::function<std::unique_ptr<juce::Component>()> makeAudio_;
    std::unique_ptr<juce::Component> audio_;
    // The Audio page grows a line while microphone access is not granted: the rows below follow it.
    void componentMovedOrResized(juce::Component &, bool wasMoved, bool wasResized) override;
    std::unique_ptr<juce::Component> midi_;
    std::unique_ptr<juce::Component> shortcuts_;
    juce::Viewport scroll_;
    juce::Component content_;
    std::vector<std::unique_ptr<SettingRow>> rows_;
    std::unique_ptr<juce::FileChooser> pathChooser_;
    juce::ScopedMessageBox restorePrompt_;
    std::vector<std::unique_ptr<SettingsHeading>> headings_;
    std::vector<juce::Component *> order_; // the page, top to bottom
    bool testTone_ = false;
    juce::Rectangle<int> pageArea() const noexcept;
};
// The Settings window: floating, remembered where it was for the session, closed with
// Esc or its close button (R-01).
class SettingsWindow final : public juce::DocumentWindow {
  public:
    SettingsWindow(settings::AppSettings &, std::function<std::unique_ptr<juce::Component>()> audioDevices,
                   juce::Component *owner = nullptr);
    ~SettingsWindow() override;
    void closeButtonPressed() override;
    void resized() override;
    void parentSizeChanged() override;
    void setOwner(juce::Component *owner) noexcept { owner_ = owner; }
    // WTS-01: a test launch's Settings window shows without taking the foreground; set before it shows.
    bool quiet = false;
    void visibilityChanged() override;
    SettingsPanel &panel() noexcept { return *panel_; }
  private:
    PlaceWatch place;
    SafePointer<juce::Component> owner_;
    SettingsPanel *panel_ = nullptr;
};
} // namespace adi::ui
