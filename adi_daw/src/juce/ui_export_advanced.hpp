// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Export page's advanced side, as the agreed sheet draws it (collab/window/design/proposals/export-2;
// ADR-0243 d1, ADR-0205 d9, ADR-0270): what Cubase and REAPER do in one run, in ADI's look. Four columns:
//   - What to export: a tick for each track, group and return and for Main, in the Arrangement's order and
//     indented under their groups, with a filter, All / None / Groups only / Selected tracks, and how each
//     is taken (as it reaches the mix, dry, returns printed in, frozen as they are).
//   - Which parts of the song: the whole song, the loop, the time selection, and the parts between locators,
//     each a tick; the tail, Render as Loop, a bar of silence before each.
//   - In which formats: a card for each format (its name, file type, rate, depth, dither and loudness), each
//     a tick, edited in place; "+ Add a format"; a mono file beside each; a text file of what was exported.
//   - Names, and what will be written: the folder, the name as a pattern of tokens, what happens if a file
//     exists, how many files and how large, the first of them by name, and "Before it starts".
// One file for each source, part and format ticked. The command line the sheet draws under the columns is not
// built (the director's order). What the renderer cannot do yet stays on the page and says why.
#pragma once
#include "adi/ui/export_choices.hpp"
#include "ui_export.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>
namespace adi::ui {
// A list of lines with a tick each (the sheet's columns 1 and 2): a line may be indented, carry a colour
// swatch, a start and a right-hand note, be a heading with no tick, or be shown and not tickable.
class ExportTickList final : public juce::Component, public juce::TooltipClient {
  public:
    struct Line {
        std::int64_t id = 0;
        juce::String label, start, note;
        std::optional<juce::Colour> swatch;
        int depth = 0;
        bool on = false, enabled = true, heading = false;
        juce::String why; // the tooltip of a line that cannot be ticked
    };
    void setLines(std::vector<Line>);
    const std::vector<Line> &lines() const noexcept { return lines_; }
    std::function<void(std::size_t, bool)> onToggle; // a line, ticked or not
    // The measures: a line's pitch and the room a heading takes (the sheet's 24 and 24: 4 above, 20 its own).
    static constexpr int kPitch = 24, kHeading = 24;
    int contentHeight() const;
    int lineAt(int y) const; // the index of the line at `y`, or -1
    // Why the line at `y` cannot be ticked (the tooltip), or nothing.
    juce::String whyAt(int y) const;
    juce::String getTooltip() override;
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;

  private:
    std::vector<Line> lines_;
};
// The format cards (the sheet's column 3), each a tick, its name and its two lines, and Edit.
class ExportFormatCards final : public juce::Component {
  public:
    void setFormats(const std::vector<ExportFormat> &, int projectRate);
    std::function<void(std::size_t)> onToggle, onEdit;
    static constexpr int kCard = 74, kPitch = 84;
    juce::Rectangle<int> tickArea(std::size_t) const;
    juce::Rectangle<int> editArea(std::size_t) const;
    // The card's two lines: its rate, depth and dither; its loudness ("as it plays", "loudness -14 LUFS, true
    // peak -1.0 dBTP").
    static juce::String firstLine(const ExportFormat &, int projectRate);
    static juce::String secondLine(const ExportFormat &);
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;

  private:
    std::vector<ExportFormat> formats_;
    int projectRate_ = 48000;
};
// The name's pattern (the sheet's column 4): the tokens in it as chips, the text between them, and the
// tokens that can be added. A click on a token in the name takes it out; a click on the text between two
// changes it in turn ("_", " - ", " ", "."); a click on an added token puts it at the end.
class ExportNameChips final : public juce::Component {
  public:
    void setPattern(std::vector<ExportNamePart>);
    const std::vector<ExportNamePart> &pattern() const noexcept { return pattern_; }
    std::function<void()> onChange;
    // Song, Part and Track while the name lacks them, then Date, Tempo, Key, Number, Format, Preset.
    std::vector<ExportNamePart::Kind> addable() const;
    juce::Rectangle<int> chipArea(std::size_t) const;           // a part of the name
    juce::Rectangle<int> addArea(std::size_t) const;            // an addable token
    void clickPart(std::size_t);
    void clickAdd(std::size_t);
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;

  private:
    std::vector<ExportNamePart> pattern_;
};
class ExportAdvanced final : public juce::Component {
  public:
    ExportAdvanced();
    // The batch it edits (the page's), the lines it lists and what it previews; `refresh` after the page has
    // judged, with what stands before Export.
    void setUp(ExportBatch *, std::vector<ExportTrack>, std::vector<textproj::Meter>, const ExportSurroundings &);
    void refresh(const std::vector<std::string> &refusals, const std::vector<std::string> &notes);
    std::function<void()> onChange, onChooseFolder;
    // The tracks' lines and the parts' lines, in the sheet's order.
    void fillSources();
    void fillParts();
    void fillFormats();
    // The list of files it will write, by name, as the column shows them (the first `limit`).
    std::vector<std::pair<juce::String, juce::String>> preview(std::size_t limit) const;
    juce::String countText() const;   // "56 files · about 1.9 GB"
    juce::String factorText() const;  // "7 sources × 4 parts × 2 formats"
    juce::String folderText() const;  // the folder from the song's folder
    void resized() override;
    void paint(juce::Graphics &) override;
    // The sheet's measures (export-2), from the page's top left: the columns' top, height and places.
    static constexpr int kTop = 58, kHeight = 560, kGap = 16;
    static constexpr int kColumn1 = 16, kWidth1 = 420, kColumn2 = 452, kWidth2 = 380, kColumn3 = 848, kWidth3 = 400,
                         kColumn4 = 1264;
    // Column 1.
    juce::TextEditor filter;
    ExportTickList sourceList;
    juce::Viewport sourceView;
    juce::ToggleButton throughMix{"Each track as it reaches the mix (with its sends, group and Main processing)"},
        dry{"Each track dry, before the fader"}, returnsPrinted{"Returns printed into the tracks that feed them"},
        frozenAsTheyAre{"Frozen tracks as they are"};
    juce::TextButton all{"All"}, none{"None"}, groupsOnly{"Groups only"}, selectedTracks{"Selected tracks"};
    // Column 2.
    ExportTickList partList;
    juce::Viewport partView;
    juce::ToggleButton tail{"Include the tail of reverbs and delays"},
        renderAsLoop{"Render as Loop (the tail folded into the start)"}, countIn{"Count-in bar of silence before each part"};
    // Column 3: the cards, or one card being edited in their place.
    ExportFormatCards cards;
    juce::Viewport cardView;
    juce::TextButton addFormat{"+  Add a format"};
    juce::ToggleButton monoBeside{"A mono file beside each"},
        listFile{"A text file listing what was exported, from which state of the song"};
    juce::TextEditor cardName, cardPeak;
    OneOfChoice cardType{{"WAV", "AIFF", "FLAC", "MP3"}}, cardDepth{{"16", "24", "32 float"}};
    juce::ComboBox cardRate, cardDither, cardLoudness;
    juce::TextButton cardDone{"Done"}, cardRemove{"Remove"};
    int editing() const noexcept { return editing_; } // the card being edited, or -1
    void edit(int card);
    // Column 4.
    juce::TextButton chooseFolder{"Choose..."};
    ExportNameChips name;
    juce::ComboBox ifExists;

  private:
    void layoutColumn1();
    void readCard();
    void changed();
    // Column 4 runs to 16 from the page's right; the component starts at column 1, 16 from the page's left.
    int columnWidth4() const { return getWidth() - (kColumn4 - kColumn1) - kGap; }
    ExportBatch *batch_ = nullptr;
    std::vector<ExportTrack> tracks_;
    std::vector<textproj::Meter> meters_;
    ExportSurroundings around_;
    std::vector<std::string> refusals_, notes_;
    std::vector<std::size_t> shownSources_; // the source lines' tracks, as filtered
    int editing_ = -1;
    juce::String cardShownPeak_; // the ceiling's text as the editor filled it: the card's exact value while unchanged
    double cardExactPeak_ = -1;
    int partsHeight() const;     // the parts' list, as tall as its lines up to 13 of them
};
} // namespace adi::ui
