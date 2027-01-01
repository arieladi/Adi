// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Export page (EX-11; Live 12 manual 5.2.1, File > Export Audio/Video, Ctrl/Cmd+Shift+R), as the agreed
// sheet draws it (collab/window/design/proposals/export-1, ADR-0243 d1; ADR-0270): one page in three states.
//   - Set up: What (the source, the range and its start and length, the tail, Render as Loop), File (the type,
//     the rate, the depth, the dither, a mono file too), Level (a loudness target and its true-peak ceiling),
//     Where (the file, and Choose...); what stands in the way of Export under "Before it starts"; the length,
//     time and size of what will be written; Cancel and Export.
//   - Running: the page dimmed under the file's name, a bar, the bar of the song being rendered, the percent
//     and the time left, and Cancel. Playback is stopped and the song cannot be edited (ADR-0270 d1).
//   - Done: the file is written, its length, rate, depth and size, its level where it was measured, and Close.
//     The one button after an export is the Status Bar's "Show in Browser", on the line that stays after the
//     page closes (SC-470; ADR-0275 d3).
// What the renderer cannot do yet stays on the page and says why under "Before it starts"; Export is offered
// once nothing stands in the way.
#pragma once
#include "adi/render/normalization.hpp"
#include "adi/ui/export_choices.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
namespace adi::ui {
class ExportAdvanced;
class ExportPresets;
// How an export ended. `output` is a written file (the first of a batch), empty when none was written;
// `message` the Status Bar's line. When files were written: how many, the first one's length and format,
// all their bytes, and the first one's level where the renderer measured it (a loudness or peak target).
struct ExportCompletion {
    ExportCompletion() = default;
    ExportCompletion(std::string said, std::filesystem::path written = {})
        : message(std::move(said)), output(std::move(written)) {}
    std::string message;
    std::filesystem::path output;
    std::size_t files = 0;
    double seconds = 0, sampleRate = 0;
    int bitDepth = 0; // 32 is float
    std::uintmax_t bytes = 0;
    std::optional<double> peakDb, lufs; // true peak in dBTP, integrated loudness in LUFS
    std::string warning;                // said beside the result, never in place of it
};
ExportCompletion exportCompletion(const std::vector<render::Entry> &, bool cancelled);
// Sheet 2's "a text file listing what was exported, from which state of the song": each file written, its
// source, its range and its rate, the state of the song it was rendered from (its journal's head), then the
// run's whole report for a machine. Written beside the files under a name of its own (a number added when the
// name is taken), whole or not at all; the path written, or empty with `error` saying why.
std::string exportListText(const std::vector<render::Entry> &, const render::RunReport &, const std::filesystem::path &song);
std::filesystem::path writeExportList(const std::filesystem::path &folder, const std::string &songName,
                                      const std::string &text, std::string &error);
// A line under "Before it starts", and whether it keeps Export back.
struct ExportNotice {
    std::string text;
    bool blocks = true;
    std::optional<std::int64_t> leavesOut; // on the advanced side: the source left out instead of blocking
};
// What the page shows besides the choices. Everything is optional: a page made without it offers Whole song
// as the range it was given and leaves out the time, the size and the folder.
struct ExportSurroundings {
    std::optional<ExportRange> loop, selection, song;
    int projectRate = 0;                           // marked "(the project's)" in Sample rate
    std::function<double(std::int64_t)> secondsAt; // a tick of the song as seconds on its tempo map
    std::filesystem::path destination;             // the file Export writes until Choose... picks another
    std::filesystem::path songFolder;              // Where shows the file from this folder's parent
    // ADR-0270 d2: what would make the file differ from what plays, by name. A notice that blocks keeps
    // Export back until it is gone (a track through a hardware MIDI output); one that does not says what the
    // file will leave out (a plug-in that could not be loaded, bypassed as in playback).
    std::function<std::vector<ExportNotice>(const ExportChoices &)> beforeItStarts;
    // The owner's admission of the choices before the render (the export-safety work, ADR-0270 d2): why they
    // cannot be exported, by name (a track that needs real time, a plug-in that cannot be restored), or empty.
    // It keeps Export back, first under "Before it starts".
    std::function<std::string(const ExportChoices &)> admission;
    std::function<double()> clock; // seconds, for the time left (a test's own clock)
    // For the advanced side: the locators in time order (name, position), the song's name and its tempo.
    std::vector<std::pair<std::string, std::int64_t>> locators;
    std::string songName;
    std::function<double(std::int64_t)> tempoAt; // bpm at a tick
};
// The tempo's text at a tick (as the renderer writes it), for names with Tempo in them; none without a tempo.
std::function<std::string(std::int64_t)> exportTempoText(const ExportSurroundings &);
// One of several, as the language sheet's part D: a group with the chosen one lit. Left and Right move the
// choice when it has the keyboard.
class OneOfChoice final : public juce::Component {
  public:
    explicit OneOfChoice(juce::StringArray labels);
    int choice() const noexcept { return choice_; } // -1 when none is lit
    void setChoice(int index, juce::NotificationType = juce::dontSendNotification);
    void setItemEnabled(int index, bool enabled);
    bool isItemEnabled(int index) const;
    const juce::StringArray &labels() const noexcept { return labels_; }
    std::function<void()> onChange;
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;
    bool keyPressed(const juce::KeyPress &) override;

  private:
    juce::StringArray labels_;
    std::vector<bool> enabled_;
    int choice_ = -1;
};
void setExportEncodingChoices(OneOfChoice &depths, juce::ComboBox &rates, juce::ComboBox &dithers,
                              juce::ComboBox &levels, bool mp3, bool flac, int bits, int projectRate, bool setup);
// The running and done states' ground over Set up's controls, below their own buttons.
class ExportVeil final : public juce::Component {
  public:
    std::function<void(juce::Graphics &)> painter;
    void paint(juce::Graphics &g) override {
        if (painter)
            painter(g);
    }
};
class ExportPage final : public juce::Component {
  public:
    using AdmissionCheck = std::function<std::string(const ExportChoices &)>;
    // `tracks`: the project's track choices, including Main with ID zero.
    // `meters`: the project's time signatures, for the start and length.
    ExportPage(ExportChoices initial, std::vector<ExportTrack> tracks, std::vector<textproj::Meter> meters,
               ExportSurroundings = {});
    // With only the admission check (a page without the rest of its surroundings).
    ExportPage(ExportChoices initial, std::vector<ExportTrack> tracks, std::vector<textproj::Meter> meters,
               AdmissionCheck admission);
    ~ExportPage() override;
    // The choices as the page holds them now, and the file Export writes.
    const ExportChoices &choices() const noexcept { return choices_; }
    const std::filesystem::path &destination() const noexcept { return destination_; }
    // Export: the page's choices, once they can render; Cancel (in every state: the owner stops a running
    // export or hides the page); Choose...: the owner asks for a file and hands it to setDestination.
    std::function<void(const ExportChoices &)> onExport;
    std::function<void()> onCancel, onChoose;
    void setDestination(std::filesystem::path);
    // The file the page writes when Choose... has not picked one: replaced when the song moves (Save As).
    void setDefaultDestination(std::filesystem::path file, std::filesystem::path songFolder);
    bool destinationChosen() const noexcept { return chosen_; }
    // The states. Preparing and progress are Running; written and done are Done; a problem keeps Set up and
    // says why under "Before it starts" until a choice changes.
    enum class State { SetUp, Running, Done };
    State state() const noexcept { return state_; }
    void showPreparing(std::string message);
    void showProgress(double fraction);
    void showWarning(const std::string &message);
    void showCancelling();
    void showWritten(const ExportCompletion &);
    void showDone(const std::string &message); // an export that ended without a file
    void showProblem(const std::string &message);
    // The reasons Export is not offered now (the choices the renderer cannot take, and ADR-0270 d2's names),
    // as "Before it starts" lists them; empty when Export is offered. Then what it says without keeping Export
    // back: what the file will leave out, and a problem from the last attempt (gone at the next).
    const std::vector<std::string> &refusals() const noexcept { return refusals_; }
    const std::vector<std::string> &notes() const noexcept { return notes_; }
    // The texts the page draws, for the tests: the line under the box, the file under Where, and the running
    // and done states'.
    juce::String summaryText() const;
    juce::String whereText() const;
    juce::String headlineText() const { return headline_; }
    juce::String progressText() const { return progressLeft_; }
    juce::String remainingText() const { return progressRight_; }
    juce::String detailText() const { return detail_; }
    juce::String measureText() const { return measure_; }
    void resized() override;
    void paint(juce::Graphics &) override;
    // The head strip (both sheets): Simple or Advanced; on the advanced side, the presets (sheet 2).
    OneOfChoice side{{"Simple", "Advanced"}};
    juce::ComboBox preset;
    juce::TextButton savePreset{"Save"}, saveAsNew{"Save as new..."}, keepPreset{"Keep"};
    juce::TextEditor presetName; // the name Save as new... asks for, in the strip
    bool isAdvanced() const noexcept { return choices_.batch.advanced; }
    void setAdvanced(bool);
    ExportAdvanced &advanced() { return *advanced_; }
    void setFolder(std::filesystem::path); // the advanced side's folder, from its Choose...
    void setPresets(ExportPresets *);      // the user's presets, kept by the owner
    std::function<void()> onChooseFolder, onPresetsChanged;
    std::function<void()> onSizeChanged; // after Simple or Advanced changes the page's size
    // Set up's controls, in the sheet's order.
    juce::ComboBox renderedTrack, sampleRate, dither, loudness;
    OneOfChoice range{{"Loop", "Selection", "Whole song"}};
    class TimeField final : public juce::TextEditor {
      public:
        void mouseDown(const juce::MouseEvent &) override;
        void mouseDrag(const juce::MouseEvent &) override;
        void mouseUp(const juce::MouseEvent &) override;
        std::function<std::int64_t()> ticks;
        std::function<void(std::int64_t, int, int)> adjust;
      private:
        juce::Range<int> selected_;
        std::int64_t original_ = 0;
        int part_ = 0, steps_ = 0;
        bool primary_ = false;
    } start, length;
    juce::TextEditor truePeak;
    juce::ToggleButton includeTail, renderAsLoop, monoFileToo;
    OneOfChoice fileType{{"WAV", "AIFF", "FLAC", "MP3"}};
    OneOfChoice bitDepth{{"16", "24", "32 float"}};
    juce::TextButton choose{"Choose..."}, exportButton{"Export"}, cancelButton{"Cancel"}, closeButton{"Close"};
    ExportVeil veil;
    // The sheet's measures (export-1): the page's width, its gutter, a row's pitch, a control's size, the
    // width of a value box, the gap after a section and after its head, a button's height.
    static constexpr int kWidth = 590, kPad = 18, kRow = 28, kControlWidth = 250, kControlHeight = 20,
                         kBoxWidth = 120, kSectionGap = 36, kHeadGap = 12, kButtonHeight = 30;
    // The page's height: its head strip (the sheet's 30), its content, room for four lines under "Before it
    // starts", and its buttons. READING: the sheet draws the page 870 tall below its title, most of it empty.
    static constexpr int kHead = 30, kHeight = 730;
    // The advanced side (sheet 2): 1872 wide, its head strip 34, its columns 560 tall from 58, its buttons
    // under them (where the sheet draws the command line, which is not built).
    static constexpr int kAdvancedWidth = 1872, kAdvancedHead = 34, kAdvancedHeight = 690;

  private:
    void read();  // the controls into `choices_`
    void judge(); // `refusals_`, and Export enabled when there are none
    void fillRange(int which);
    void setRangeFields(ExportRange);
    void showRangeChoice();
    void setState(State);
    std::optional<ExportRange> rangeOf(int which) const;
    SongEnd songEndFor(std::int64_t start, std::int64_t length) const;
    double seconds(std::int64_t start, std::int64_t length) const;
    void paintVeil(juce::Graphics &);
    void seedBatch();
    void fillPresets();
    bool refusePresetSave(); // the presets file could not be read: said, and true
    std::string replacing_;  // the kept preset's name Save as new... asks to replace
    void showSide();
    std::unique_ptr<ExportAdvanced> advanced_;
    ExportPresets *presets_ = nullptr;
    ExportChoices choices_;
    std::vector<ExportTrack> tracks_;
    std::vector<textproj::Meter> meters_;
    ExportSurroundings around_;
    std::filesystem::path destination_;
    bool startOk_ = true, lengthOk_ = true, peakOk_ = true;
    juce::String shownStart_, shownLength_;
    std::int64_t exactStart_ = 0, exactLength_ = 0;
    SongEnd exactSongEnd_{};
    std::vector<std::string> refusals_, notes_, problems_, warnings_;
    bool chosen_ = false;
    juce::String shownPeak_;
    double exactPeak_ = -1;
    State state_ = State::SetUp;
    bool cancelling_ = false, written_ = false;
    double progress_ = -1, startedAt_ = -1; // -1: no progress yet (a bar with no fill)
    juce::String headline_, progressLeft_, progressRight_, detail_, measure_;
    struct Row {
        juce::String label;
        juce::Component *control;
        int top = 0;
    };
    std::vector<Row> rows_;
    std::vector<double> targets_; // the loudness targets the Loudness chooser offers, in its order
    std::vector<std::pair<juce::String, int>> heads_;
    int whereTop_ = 0, boxTop_ = 0;
};
// The page's own window. Native Close and Escape follow the page's Cancel while it owns input.
class AudioExportWindow final : public juce::DialogWindow {
  public:
    AudioExportWindow(std::unique_ptr<ExportPage>, juce::Component *owner, bool native = true);
    std::function<void()> onClose;
    void closeButtonPressed() override;
    void parentSizeChanged() override;
    bool keyPressed(const juce::KeyPress &) override;
    void parentSizeChanged() override;
    // Clamp the window to the display's usable area and scroll the page when the screen is smaller.
    void fitToArea(juce::Rectangle<int> usableArea, juce::Component *centreOn = nullptr);
    // The page's own tooltips, plain: why a line cannot be ticked, said when the pointer rests on it. The
    // app's tooltip window shows only icons' titles, and only in ADI's window.
    const juce::TooltipWindow &tooltips() const noexcept { return *tooltips_; }
    juce::Viewport &viewport() noexcept { return *viewport_; }

  private:
    juce::Component::SafePointer<juce::Component> owner_;
    bool native_ = true;
    juce::Viewport *viewport_ = nullptr;
    std::unique_ptr<juce::TooltipWindow> tooltips_;
};
} // namespace adi::ui
