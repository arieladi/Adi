// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_browser.hpp"
#include "adi/library_transfer.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <future>
#include "adi/groove.hpp"
#include "ui_groove_file.hpp"
#include "ui_browser_tag_groups.hpp"
#include "adi/engine/scala_import.hpp"
#include "adi/row_ids.hpp"
#include "adi/tuning_ops.hpp"
#include <fstream>
#include "adi/ui/midi_tracks.hpp"
#include "ui_controls.hpp"
#include "ui_look.hpp"
#include "ui_shell.hpp"
#include "adi/drum_pad.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <unordered_set>
namespace adi::ui {
namespace {
constexpr int kSearchClearSlot = 21;
constexpr int kFolderIndent = 12, kFolderDisclosureWidth = 20;
enum Glyph { None, Favorite, Sounds, Drums, Instruments, AudioFx, MidiFx, Pd, PlugIns, Clips,
             Samples, Grooves, Templates, Packs, User, Project, AddFolder, All, Tunings };
constexpr int kEditLabelWidth = 36;
constexpr auto kLastLabel = "browser.lastLabel";
constexpr auto kAllLabel = "label:All";
constexpr auto kFirstLabel = "label:Instruments";
constexpr auto kSamplesLabel = "label:Samples";
constexpr auto kCurrentProjectLabel = "label:Current Project";
constexpr std::string_view kSampleMarkPrefix = "sample:";
constexpr auto kFavoriteSlot = 0u;
constexpr auto kFavoriteMarkSize = 5, kFavoriteMarkPitch = 7, kFavoriteMarkInset = 5;
struct CollectionColour {
    const char *name;
    std::int64_t palette;
};
// Use ADI's existing palette until the Collections sheet is checked.
constexpr std::array<CollectionColour, 7> kCollectionColours{{
    CollectionColour{"Red", 2}, {"Orange", 4}, {"Yellow", 5}, {"Green", 7},
    {"Blue", 11}, {"Purple", 13}, {"Gray", -1},
}};
juce::Colour collectionColour(std::size_t i) {
    const auto palette = kCollectionColours[i].palette;
    return palette >= 0 ? look::paletteColour(palette) : look::textDim;
}
// SC-138: the list's columns, in BrowserPanel::Column's order: the word kept in the settings, the
// header's title and the width.
struct BrowserColumnName {
    std::string_view key;
    const char *title;
    int width;
};
constexpr std::array<BrowserColumnName, BrowserPanel::kColumnCount> kColumnNames{{
    BrowserColumnName{"name", "Name", 0},
    {"date", "Date Modified", BrowserPanel::kDateColumnWidth},
    {"size", "Size", BrowserPanel::kSizeColumnWidth},
    {"kind", "Kind", BrowserPanel::kKindColumnWidth},
}};
// What the Kind column says. A guess until Live's words are read.
constexpr auto kKindFolder = "Folder", kKindMidi = "MIDI", kKindProject = "Project";
constexpr auto kDateFormat = "%Y-%m-%d %H:%M";
constexpr int kColumnTextInset = 4;
int favoriteMarkWidth(unsigned marks) { return std::min(3, std::popcount(marks)) * kFavoriteMarkPitch; }
void paintFavoriteMarks(juce::Graphics &g, unsigned marks, int width, int height) {
    if (marks == 0)
        return;
    // Live shows the first three in collection order, left to right at the row's end.
    const int right = width - kFavoriteMarkInset;
    int x = right - favoriteMarkWidth(marks);
    const int y = (height - kFavoriteMarkSize) / 2;
    if ((marks & (1u << kFavoriteSlot)) != 0) {
        g.setColour(look::favourite);
        g.drawRect(x, y, kFavoriteMarkSize, kFavoriteMarkSize);
        x += kFavoriteMarkPitch;
    }
    for (std::size_t i = 0; i < kCollectionColours.size() && x < right; ++i) {
        if ((marks & (2u << i)) != 0) {
            g.setColour(collectionColour(i));
            g.fillRect(x, y, kFavoriteMarkSize, kFavoriteMarkSize);
            x += kFavoriteMarkPitch;
        }
    }
}

juce::String nativeFilePath(const std::filesystem::path &path) {
    const auto native = std::filesystem::path(path).make_preferred().u8string();
    return juce::String::fromUTF8(reinterpret_cast<const char *>(native.data()), static_cast<int>(native.size()));
}
bool presetNameLess(const preset::Entry &a, const preset::Entry &b) {
    const int order = juce::String::fromUTF8(a.name.c_str()).compareIgnoreCase(juce::String::fromUTF8(b.name.c_str()));
    return order != 0 ? order < 0 : a.path < b.path;
}
juce::String rowName(const BrowserPanel::Row &row) {
    if (row.sourceTrack)
        return row.trackName;
    if (row.folder)
        return juce::String::fromUTF8(row.folder->name.c_str());
    if (row.device)
        return juce::String::fromUTF8(row.device->name.data(), static_cast<int>(row.device->name.size()));
    if (row.plugin)
        return juce::String::fromUTF8(row.plugin->name.c_str());
    if (row.savedPreset)
        return juce::String::fromUTF8(row.savedPreset->name.c_str());
    return row.file ? juce::String::fromUTF8(row.file->name.c_str()) : row.heading;
}
void icon(juce::Graphics &g, int kind, juce::Rectangle<float> r) {
    g.setColour(look::text);
    const float x = r.getX(), y = r.getY(), w = r.getWidth(), h = r.getHeight();
    juce::Path p;
    switch (kind) {
    case All:
        g.drawEllipse(r.reduced(3.f).translated(-1.f, -1.f), 1.f);
        g.drawLine(x + w - 5.f, y + h - 5.f, x + w - 2.f, y + h - 2.f, 1.f);
        break;
    case Favorite:
        g.setColour(look::favourite);
        g.fillRect(r.reduced(3));
        break;
    case Sounds:
        g.fillEllipse(x + 1, y + h - 5, 4, 4);
        g.fillEllipse(x + w - 6, y + h - 6, 4, 4);
        g.fillRect(x + 4, y + 2, 1.2f, h - 5);
        g.fillRect(x + w - 3, y + 1, 1.2f, h - 5);
        g.fillRect(x + 4, y + 1, w - 6, 1.6f);
        break;
    case Drums:
        for (int i = 0; i < 4; ++i)
            g.drawRect(x + 1 + static_cast<float>(i % 2) * 6, y + 1 + static_cast<float>(i / 2) * 6,
                       4.5f, 4.5f, 1.f);
        break;
    case Instruments:
        g.drawEllipse(r.reduced(1.5f), 1.2f);
        g.fillRect(r.getCentreX() - 0.6f, y + 2, 1.2f, h / 2 - 1);
        break;
    case AudioFx:
        for (int i = 0; i < 6; ++i)
            g.fillRect(x + 1.f + static_cast<float>(i) * 2.2f, y + 2.f + static_cast<float>(i % 3) * 2,
                       1.2f, h - 4 - static_cast<float>(i % 3) * 4);
        break;
    case MidiFx:
        for (int i = 0; i < 3; ++i)
            g.fillRect(x + 1, y + 3.f + static_cast<float>(i) * 4, w - 2 - static_cast<float>(i) * 3, 1.3f);
        break;
    case Pd:
    case PlugIns:
        g.drawRect(x + 4, y + 3, w - 6, h - 6, 1.2f);
        g.fillRect(x, r.getCentreY() - 0.6f, 4.f, 1.2f);
        if (kind == PlugIns) {
            g.fillRect(x + w - 2, y + 5, 2.f, 1.2f);
            g.fillRect(x + w - 2, y + h - 6, 2.f, 1.2f);
        }
        break;
    case Clips:
        g.drawRect(r.reduced(1), 1.2f);
        p.addTriangle(x + 5, y + 4, x + w - 4, r.getCentreY(), x + 5, y + h - 4);
        g.fillPath(p);
        break;
    case Samples:
        g.drawRect(r.reduced(1), 1.2f);
        for (int i = 0; i < 5; ++i)
            g.fillRect(x + 3.f + static_cast<float>(i) * 2.f, y + 4.f + static_cast<float>(i % 2) * 2,
                       1.f, h - 8 - static_cast<float>(i % 2) * 4);
        break;
    case Tunings:
        p.startNewSubPath(x + 3, y + 1);
        p.lineTo(x + 3, y + 6);
        p.quadraticTo(x + w / 2, y + 10, x + w - 3, y + 6);
        p.lineTo(x + w - 3, y + 1);
        g.strokePath(p, juce::PathStrokeType(1.4f));
        g.drawLine(x + w / 2, y + 8, x + w / 2, y + h, 1.4f);
        break;
    case Grooves:
        for (int i = 0; i < 2; ++i) {
            juce::Path wave;
            wave.startNewSubPath(x + 1, y + 5.f + static_cast<float>(i) * 4);
            wave.quadraticTo(x + w / 4, y + 2.f + static_cast<float>(i) * 4, x + w / 2,
                             y + 5.f + static_cast<float>(i) * 4);
            wave.quadraticTo(x + 3 * w / 4, y + 8.f + static_cast<float>(i) * 4, x + w - 1,
                             y + 5.f + static_cast<float>(i) * 4);
            g.strokePath(wave, juce::PathStrokeType(1.2f));
        }
        break;
    case Templates:
        g.drawRect(r.reduced(1), 1.2f);
        g.fillRect(x + 1, y + 5, w - 2, 1.2f);
        g.fillRect(x + w / 2, y + 5, 1.2f, h - 6);
        break;
    case Packs:
        g.drawRect(x + 1, y + 4, w - 5, h - 5, 1.2f);
        g.drawRect(x + 4, y + 1, w - 5, h - 5, 1.2f);
        break;
    case User:
        g.drawEllipse(r.getCentreX() - 3, y + 1, 6, 6, 1.2f);
        p.addCentredArc(r.getCentreX(), y + h, w / 2 - 1, h / 2 - 1, 0,
                        -juce::MathConstants<float>::halfPi, juce::MathConstants<float>::halfPi, true);
        g.strokePath(p, juce::PathStrokeType(1.2f));
        break;
    case Project:
        g.drawRect(r.reduced(1), 1.2f);
        for (int i = 0; i < 2; ++i)
            g.fillRect(x + 4, y + 5.f + static_cast<float>(i) * 3, w - 7, 1.f);
        break;
    case AddFolder:
        g.drawRect(r.reduced(1), 1.2f);
        g.fillRect(r.getCentreX() - 3, r.getCentreY() - 0.6f, 6.f, 1.2f);
        g.fillRect(r.getCentreX() - 0.6f, r.getCentreY() - 3, 1.2f, 6.f);
        break;
    default:
        break;
    }
}
} // namespace
BrowserPanel::BrowserPanel(AdiRootComponent &root) : root_(root) {
    // Live's sidebar, its names and order (manual 3.3). "Max for Live" is ADI's Pd tier
    // (Master Reference 9.3), Live's place for the same thing.
    sidebar_ = {{"Collections", None, true}, {"Favorites", Favorite}, {{}, None, true},
                {"Categories", None, true}, {"All", All}, {"Sounds", Sounds},
                {"Drums", Drums},
                {"Instruments", Instruments}, {"Audio Effects", AudioFx}, {"MIDI Effects", MidiFx},
                {"Pd Devices", Pd}, {"Plug-Ins", PlugIns}, {"Clips", Clips}, {"Samples", Samples, false, true},
                {"Templates", Templates},
                {"Tunings", Tunings},
                {{}, None, true}, {"Places", None, true}, {"User Library", User},
                {"Add Folder...", AddFolder}};
    setTitle("Browser");
    setFocusContainerType(FocusContainerType::focusContainer);
    tuningSection_.setTitle("Tuning");
    tuningSection_.setWantsKeyboardFocus(true);
    tuningSection_.setMouseClickGrabsKeyboardFocus(true);
    tuningSection_.setInterceptsMouseClicks(true, false);
    tuningSection_.setJustificationType(juce::Justification::centredLeft);
    addChildComponent(tuningSection_);
    setTooltip("Live's browser: your sounds, devices, plug-ins and files.");
    setWantsKeyboardFocus(true);
#if JUCE_MAC
    search.setTextToShowWhenEmpty("Search (Cmd + F)", look::textFaint);
#else
    search.setTextToShowWhenEmpty("Search (Ctrl + F)", look::textFaint);
#endif
    search.setTitle("Search");
    search.setFont(look::font(look::fontHeading));
    search.setIndents(8, 4);
    search.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    search.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(search);
    libraryName_.setFont(look::font(look::fontHeading));
    libraryName_.onReturnKey = [this] { confirmLibrarySave(); };
    libraryName_.onEscapeKey = libraryName_.onFocusLost = [this] {
        if (libraryName_.isVisible()) {
            libraryName_.setVisible(false);
            libraryJob_.reset();
        }
    };
    addChildComponent(libraryName_);
    addChildComponent(searchClear_);
    searchClear_.onClick = [this] { clearSearch(); };
    baseEntries_ = sidebar_.size();
    int section = -1;
    for (int i = 0; i < static_cast<int>(baseEntries_); ++i) {
        auto &entry = sidebar_[static_cast<std::size_t>(i)];
        if (entry.heading)
            section = entry.name == "Collections" || entry.name == "Categories" ? i : -1;
        entry.section = section;
        if (section >= 0 && !entry.heading)
            entry.factoryName = entry.name;
    }
    labelEditor_.setTitle("Rename");
    labelEditor_.setFont(look::font(look::fontHeading));
    labelEditor_.onReturnKey = labelEditor_.onFocusLost = [this] { endLabelRename(true); };
    labelEditor_.onEscapeKey = [this] { endLabelRename(false); };
    addChildComponent(labelEditor_);
    initialiseTags();
    // The search narrows the list as it is typed; Enter or the down arrow goes into it (§41.4.1.6).
    search.onTextChange = [this] { searchEdited(); };
    search.onReturnKey = [this] { enterList(); };
    search.addKeyListener(&searchKeys_);
    list.setTitle("Browser content");
    list.setModel(this);
    list.setRowHeight(kRowHeight);
    list.setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    list.setMultipleSelectionEnabled(true);
    list.onFolderArrow = [this](int row, bool right) { return folderArrow(row, right); };
    list.onLeft = [this] { focusIfShowing(*this); };
    list.onEscape = [this] { return cancelHotSwap(); };
    list.onDrumSwap = [this] {
        return hotSwap_ && hotSwap_->subtype == "drum" && !root_.transport.keyboard.getToggleState() &&
               root_.devices.toggleDrumSwap(hotSwap_->device, hotSwap_->samples);
    };
    list.onPreviewKey = [this](const juce::KeyPress &k) { return previewKey(k); };
    list.onFavoriteKey = [this](const juce::KeyPress &key) {
        const auto command = root_.commands().manager.getKeyMappings()->findCommandForKeyPress(key);
        return command >= AppCommands::ToggleFavorite && command <= AppCommands::ToggleCollectionGray &&
               root_.command(command);
    };

    addAndMakeVisible(list);
    appendFavoritesToMenu = [this](juce::PopupMenu &menu, const Row &row) { appendContextFavorites(menu, row); };
    previewToggle.onClick = [this] { root_.command(AppCommands::ToggleBrowserPreview); };
    addChildComponent(previewToggle);
    selected_ = findLabel(kFirstLabel);
    refill();
}
BrowserPanel::SearchClearButton::SearchClearButton() : juce::Button("Clear Search") {
    setTitle("Clear Search");
    setTooltip("Clear the Browser search.");
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}
void BrowserPanel::SearchClearButton::paintButton(juce::Graphics &g, bool over, bool down) {
    const auto centre = getLocalBounds().toFloat().getCentre();
    constexpr float radius = 3.5f;
    g.setColour(down ? look::textBright : over ? look::text : look::textDim);
    g.drawLine(centre.x - radius, centre.y - radius, centre.x + radius, centre.y + radius, 1.2f);
    g.drawLine(centre.x + radius, centre.y - radius, centre.x - radius, centre.y + radius, 1.2f);
}
void BrowserPanel::syncSearchClearButton() {
    auto field = search.getBounds();
    const bool shown = !search.isEmpty() && field.getWidth() >= 2 * kSearchClearSlot;
    searchClear_.setBounds(shown ? field.removeFromRight(kSearchClearSlot).reduced(1) : juce::Rectangle<int>{});
    searchClear_.setVisible(shown);
    auto border = searchBorder_;
    if (shown)
        border.setRight(border.getRight() + kSearchClearSlot);
    if (search.getBorder() != border)
        search.setBorder(border);
}
void BrowserPanel::searchEdited() {
    clearRevealedSample();
    syncSearchClearButton();
    refill();
    startSearchPluginScan();
}
bool BrowserPanel::clearSearch() {
    if (search.isEmpty())
        return false;
    search.setText({}, false);
    searchEdited();
    return true;
}
BrowserPanel::PreviewToggle::PreviewToggle() : juce::Button("Browser Preview") {
    setTitle("Browser Preview");
    setTooltip("Automatically preview selected audio files through Cue Out.");
}
void BrowserPanel::PreviewToggle::paintButton(juce::Graphics &g, bool over, bool down) {
    const auto ring = juce::Rectangle<float>(11, 11).withCentre(getLocalBounds().getCentre().toFloat());
    const auto state = controls::stateOf(getToggleState(), over, down, isEnabled());
    controls::roundButton(g, ring, state);
    g.setColour(getToggleState() ? look::ink : look::focus);
    g.drawEllipse(ring, 2.f);
    if (hasKeyboardFocus(false)) {
        g.setColour(look::accent);
        g.drawRect(getLocalBounds().reduced(1), 1);
    }
}
const LibraryFile *BrowserPanel::selectedSample() const noexcept {
    const int row = list.getLastRowSelected();
    if (row < 0 || static_cast<std::size_t>(row) >= rows_.size())
        return nullptr;
    const auto *file = rows_[static_cast<std::size_t>(row)].file;
    return file && file->isSample() ? file : nullptr;
}
void BrowserPanel::TuningSection::paintOverChildren(juce::Graphics &g) {
    if (hasKeyboardFocus(false)) {
        g.setColour(look::focus);
        g.drawRect(getLocalBounds(), 2);
    }
}

// SC-241, ADR-0178 d3: the active key at the insertion point owns this tuning.
// Re-read after Undo, a change in another view, or a move to another key.
void BrowserPanel::syncTuning() {
    const auto position = std::pair{root_.projectViewGeneration(),
                                    std::max<std::int64_t>(0, root_.arrangement.geometry.selection.insert)};
    if (tuningPosition_ == position) return;
    juce::String text;
    std::optional<LoadedTuning> loaded;
    try {
        SQLite::Statement key(root_.editStore().db(),
            "SELECT t.name,k.id,t.id,k.root,k.scale_mask,k.scale_id "
            "FROM key_map k LEFT JOIN key_map_tunings a ON a.key_map_id=k.id "
            "LEFT JOIN tuning_systems t ON t.id=a.tuning_id "
            "WHERE k.pos_ticks<=? ORDER BY k.pos_ticks DESC LIMIT 1");
        key.bind(1, position.second);
        if (key.executeStep() && !key.isColumnNull(0)) {
            const auto name = key.getColumn(0).getString();
            loaded = LoadedTuning{key.getColumn(1).getInt64(), key.getColumn(2).getInt64(),
                                  key.getColumn(3).getInt64(), key.getColumn(4).getInt64(), key.getColumn(5).getString()};
            text = "Tuning    " + juce::String::fromUTF8(name.c_str()) +
                   "\nRef. Pitch    A3 = 440 Hz (12-TET)\nRange    MIDI keys 0 to 127";
        }
        tuningPosition_ = position;
    } catch (const std::exception &) {
        return; // Retry a busy project on the next timer tick.
    }
    // A different key can have the same tuning name. Never carry selection across a change.
    if (tuningSection_.hasKeyboardFocus(false) &&
        (!loaded || !loadedTuning_ || loaded->key != loadedTuning_->key || loaded->tuning != loadedTuning_->tuning))
        grabKeyboardFocus();
    loadedTuning_ = std::move(loaded);
    if (tuningSection_.getText() == text) return;
    tuningSection_.setText(text, juce::dontSendNotification);
    tuningSection_.setDescription(text);
    tuningSection_.setVisible(text.isNotEmpty());
    resized();
    repaint();
}

bool AdiRootComponent::loadBrowserTuning(std::filesystem::path path) {
    // Live 12 manual 15.1. Keep the reader's explicit limits on shifted
    // references and keyboard maps until TU-02. Never substitute another scale.
    auto &store = editStore();
    struct Prepared {
        std::vector<OpRequest> requests;
        CommitOptions options;
    } prepared;
    try {
        if (!std::filesystem::is_regular_file(path))
            return fail("The tuning file is not available.");
        const auto size = std::filesystem::file_size(path);
        if (size > 8u * 1024u * 1024u)
            return fail("The tuning file exceeds 8 MiB.");
        std::string bytes(static_cast<std::size_t>(size), '\0');
        std::ifstream stream(path, std::ios::binary);
        if (!stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
            stream.peek() != std::char_traits<char>::eof())
            return fail("The tuning file could not be read completely.");
        // Parse before opening the project read transaction. Allocate the real
        // row identities from one snapshot, protected by its journal head.
        auto parsed = engine::parseScala(bytes, 1, media::pathUtf8(path.stem()));
        if (!parsed.definition) {
            const auto at = parsed.line ? " at line " + std::to_string(parsed.line) : std::string{};
            return fail("Cannot load tuning" + at + ": " + parsed.error);
        }
        SQLite::Transaction read(store.db(), SQLite::TransactionBehavior::DEFERRED);
        prepared.options.expectHead.emplace(OpJournal(store).headSeq());
        RowIds ids(store.db());
        auto &definition = *parsed.definition;
        definition.id = ids.next("tuning_systems");
        OpRequest create;
        create.opType = "tuning.create";
        create.label = "Load Tuning";
        create.payload = {{"id", definition.id}, {"definition", tunings::definitionPayload(definition)}};
        create.selBefore = session_.advisory();
        prepared.requests.push_back(std::move(create));

        SQLite::Statement key(store.db(),
            "SELECT id,root,scale_id,scale_mask FROM key_map WHERE pos_ticks<=? ORDER BY pos_ticks DESC LIMIT 1");
        key.bind(1, std::max<std::int64_t>(0, arrangement.geometry.selection.insert));
        engine::ClipScale scale;
        OpRequest assign;
        assign.label = "Load Tuning";
        if (key.executeStep()) {
            assign.opType = "project.setKeyScale";
            assign.payload = {{"id", key.getColumn(0).getInt64()}};
            scale.root = key.getColumn(1).getInt64();
            scale.id = key.getColumn(2).getString();
            scale.mask = key.getColumn(3).getInt64();
        } else {
            assign.opType = "project.insertKeyEvent";
            assign.payload = {{"id", ids.next("key_map")}, {"pos", 0}};
        }
        scale.tuningId = definition.id;
        for (const auto &degree : definition.degrees)
            scale.degrees.push_back(degree.id);
        assign.payload["scale"] = tunings::scalePayload(scale);
        prepared.requests.push_back(std::move(assign));
        read.commit();
    } catch (const std::exception &error) {
        return fail(error.what());
    }
    const bool loaded = edited(submitter_.commitPrepared(std::move(prepared), [](Store &target, Prepared &edit, Actor) {
        return OpJournal(target).commit(edit.requests, edit.options);
    }));
    if (loaded) browser.syncTuning();
    return loaded;
}

void BrowserPanel::syncPreviewToggle() {
    const bool enabled = root_.commands().browserPreviewEnabled();
    if (previewToggle.getToggleState() != enabled)
        previewToggle.setToggleState(enabled, juce::dontSendNotification);
}
bool BrowserPanel::previewKey(const juce::KeyPress &key) {
    const auto &commands = root_.commands();
    if (commands.browserPreviewEnabled() || !selectedSample() || !root_.playSamplePreview ||
        commands.manager.getKeyMappings()->findCommandForKeyPress(key) != AppCommands::PreviewSelected)
        return false;
    root_.command(AppCommands::PreviewSelected);
    return true;
}
bool BrowserPanel::previewSelected(double fraction) {
    if (const auto *file = selectedSample(); file && root_.playSamplePreview) {
        canRepeatPreview_ = false;
        root_.playSamplePreview(file->path, fraction);
        return true;
    }
    return false;
}
void BrowserPanel::updatePreviewSelection() {
    const auto *file = selectedSample();
    if (file && root_.playSamplePreview)
        setPreviewRowShown(true);
    const auto path = file ? file->path : std::filesystem::path{};
    if (path == previewSelection_)
        return;
    previewSelection_ = path;
    setPreviewDisplay({}, {}, false);
    if (root_.selectSamplePreview)
        root_.selectSamplePreview(path);
    if (file && root_.commands().browserPreviewEnabled())
        root_.command(AppCommands::PreviewSelected);
    root_.commands().manager.commandStatusChanged();
}
void BrowserPanel::setPreviewRowShown(bool show) {
    if (std::exchange(previewRowShown_, show) != show) {
        resized();
        repaint();
    }
}
void BrowserPanel::setPreviewDisplay(std::shared_ptr<const PreviewPeaks> peaks, std::optional<double> position,
                                     bool canRepeat) {
    canRepeatPreview_ = canRepeat;
    if (peaks != previewPeaks_ || position != previewPosition_) {
        previewPeaks_ = std::move(peaks);
        previewPosition_ = position;
        repaint(previewWaveformArea());
    }
}
void BrowserPanel::enterList() {
    recordVisit(); // SC-139: a search taken into the list is a visit
    if (firstItem() >= 0) {
        if (list.getSelectedRows().isEmpty())
            list.selectRow(firstItem());
        focusIfShowing(list);
    }
}
int BrowserPanel::firstItem() const {
    for (std::size_t i = 0; i < rows_.size(); ++i)
        if (rows_[i].selectable())
            return static_cast<int>(i);
    return -1;
}
void BrowserPanel::selectedRowsChanged(int row) {
    if (restoringListSelection_)
        return;
    if (row < 0 || row >= static_cast<int>(rows_.size()) || rows_[static_cast<std::size_t>(row)].selectable()) {
        lastSelected_ = row;
        if (row >= 0 && row < static_cast<int>(rows_.size()) && root_.grooves.swapping())
            if (const auto key = rows_[static_cast<std::size_t>(row)].grooveId)
                root_.grooves.audition(key);
        updatePreviewSelection();
        updateTags();
        if (labelSettings_)
            root_.commands().manager.commandStatusChanged();
        return;
    }
    // Past the heading, the way the selection moved; at the list's top, down to the first entry.
    const int step = row < lastSelected_ ? -1 : 1;
    for (int r = row + step; r >= 0 && r < static_cast<int>(rows_.size()); r += step)
        if (rows_[static_cast<std::size_t>(r)].selectable()) {
            list.selectRow(r);
            return;
        }
    for (int r = row - step; r >= 0 && r < static_cast<int>(rows_.size()); r -= step)
        if (rows_[static_cast<std::size_t>(r)].selectable()) {
            list.selectRow(r);
            return;
        }
    list.deselectAllRows();
}
bool BrowserPanel::SearchKeys::keyPressed(const juce::KeyPress &k, juce::Component *) {
    if (k == juce::KeyPress::escapeKey)
        return panel.cancelHotSwap() || panel.clearSearch();
    if (k != juce::KeyPress::downKey)
        return false;
    panel.enterList();
    return true;
}
namespace {
bool isLibraryClip(const LibraryFile &file) {
    return file.kind == LibraryFile::Kind::Project && nativeFilePath(file.path).endsWithIgnoreCase(".clip.adi");
}
} // namespace
juce::String BrowserPanel::dragDescription(const std::vector<const LibraryFile *> &files) {
    if (files.size() == 1 && isLibraryClip(*files.front()))
        return "adi-clip:" + nativeFilePath(files.front()->path);
    juce::StringArray paths;
    // The native spelling, as a file dragged from the desktop arrives: JUCE names a file by its last
    // native separator, so a generic path on Windows would name the clip after the whole path.
    for (const auto *file : files)
        if (file->isSample())
            paths.add(nativeFilePath(file->path));
    return paths.isEmpty() ? juce::String{} : "adi-sample:" + paths.joinIntoString("\n");
}
juce::StringArray BrowserPanel::droppedFiles(const juce::var &description) {
    if (!description.isString())
        return {};
    const auto text = description.toString();
    if (text.startsWith("adi-clip:"))
        return {text.substring(9)};
    if (!text.startsWith("adi-sample:"))
        return {};
    return juce::StringArray::fromLines(text.fromFirstOccurrenceOf("adi-sample:", false, false));
}
void BrowserPanel::setListing(LibraryListing listing, bool ready) {
    setLibrarySnapshot(std::make_shared<const BrowserLibrarySnapshot>(std::move(listing)), ready);
}
const LibraryListing &BrowserPanel::listing() const noexcept {
    static const LibraryListing empty;
    return library_ ? library_->listing() : empty;
}
std::string BrowserPanel::labelKey(int index) const {
    if (index < 0 || index >= static_cast<int>(sidebar_.size()))
        return {};
    const auto i = static_cast<std::size_t>(index);
    const auto &entry = sidebar_[i];
    if (entry.heading || entry.glyph == AddFolder)
        return {};
    if (!entry.userLabel.empty())
        return entry.userLabel;
    const auto &key = entry.section >= 0 ? entry.factoryName : entry.name;
    return i < baseEntries_ - 1 ? "label:" + key.toStdString() : "place:" + entry.place;
}
int BrowserPanel::findLabel(std::string_view key) const {
    if (!key.empty())
        for (int i = 0; i < static_cast<int>(sidebar_.size()); ++i)
            if (labelKey(i) == key)
                return i;
    return -1;
}
void BrowserPanel::saveLabel(int index) {
    if (!labelSettings_)
        return;
    const auto &entry = sidebar_[static_cast<std::size_t>(index)];
    auto labels = labelSettings_->get(settings::kBrowserLabelsKey);
    const auto key = labelKey(index);
    if (!entry.userLabel.empty())
        labels[key] = {{"name", entry.name.toStdString()}, {"hidden", entry.hidden}, {"members", entry.members}};
    else if (!entry.hidden && entry.name == entry.factoryName)
        labels.erase(key);
    else
        labels[key] = {{"name", entry.name.toStdString()}, {"hidden", entry.hidden}};
    std::string error;
    if (!labelSettings_->set(settings::kBrowserLabelsKey, labels, {}, error) || !labelSettings_->save(error))
        root_.say(std::move(error));
}
void BrowserPanel::beginLabelRename(int index) {
    if (hotSwap_ || index < 0 || collapsed(index))
        return;
    const auto &entry = sidebar_[static_cast<std::size_t>(index)];
    if (entry.factoryName.isEmpty())
        return;
    renaming_ = index;
    labelEditor_.setText(entry.name, false);
    labelEditor_.setBounds(sidebarRowBounds(index).withTrimmedLeft(22).getIntersection(sidebarArea_));
    labelEditor_.setVisible(true);
    if (labelEditor_.isShowing())
        labelEditor_.grabKeyboardFocus();
    labelEditor_.selectAll();
}
void BrowserPanel::endLabelRename(bool accept) {
    const int index = std::exchange(renaming_, -1);
    if (index < 0)
        return;
    const auto title = labelEditor_.getText().trim();
    labelEditor_.setVisible(false);
    auto &entry = sidebar_[static_cast<std::size_t>(index)];
    if (accept && title.isNotEmpty() && title != entry.name) {
        entry.name = title;
        saveLabel(index);
        layoutLabels();
        if (index == selected_)
            refill(-1, true);
        repaint(sidebarArea_);
    }
}
void BrowserPanel::editSection(int index) {
    editingSection_ = editingSection_ == index ? -1 : index;
    setSidebarScroll(sidebarScroll_);
    repaint(sidebarArea_);
    if (selected_ >= 0 && collapsed(selected_)) {
        int fallback = findLabel(kAllLabel);
        if (collapsed(fallback))
            fallback = findLabel("label:User Library");
        choose(fallback);
    }
}
int BrowserPanel::insertUserLabel(std::string key, juce::String title, std::set<std::string> members) {
    const int samples = findLabel(kSamplesLabel);
    int at = samples + 1;
    while (at < static_cast<int>(sidebar_.size()) && !sidebar_[static_cast<std::size_t>(at)].userLabel.empty())
        ++at;
    Entry entry(title, Clips);
    entry.factoryName = title;
    entry.userLabel = std::move(key);
    entry.members = std::move(members);
    entry.section = sidebar_[static_cast<std::size_t>(samples)].section;
    sidebar_.insert(sidebar_.begin() + at, std::move(entry));
    ++baseEntries_;
    if (selected_ >= at)
        ++selected_;
    return at;
}
void BrowserPanel::restoreLabel(settings::AppSettings &settings) {
    labelSettings_ = &settings;
    loadFavoriteMarks();
    const auto labels = settings.get(settings::kBrowserLabelsKey);
    baseEntries_ -= std::erase_if(sidebar_, [](const Entry &entry) { return !entry.userLabel.empty(); });
    for (const auto &[key, label] : labels.items()) {
        if (!key.starts_with("label:user:") || !label.contains("members") || !label.at("members").is_array())
            continue;
        std::set<std::string> members;
        for (const auto &value : label.at("members"))
            if (value.is_string())
                members.insert(value.get<std::string>());
        if (!members.empty())
            insertUserLabel(key, juce::String::fromUTF8(label.at("name").get_ref<const std::string &>().c_str()), std::move(members));
    }
    for (int i = 0; i < static_cast<int>(baseEntries_); ++i) {
        auto &entry = sidebar_[static_cast<std::size_t>(i)];
        if (entry.factoryName.isEmpty())
            continue;
        const auto savedLabel = labels.find(labelKey(i));
        entry.name = entry.factoryName;
        entry.hidden = savedLabel != labels.end() && savedLabel->at("hidden").get<bool>();
        if (savedLabel != labels.end()) {
            const auto title = juce::String::fromUTF8(savedLabel->at("name").get_ref<const std::string &>().c_str()).trim();
            if (title.isNotEmpty())
                entry.name = title;
        }
    }
    // The kept width; the layout narrows what it shows when the Browser is narrower, not the kept value.
    if (const auto width = labelSettings_->get(settings::kBrowserSidebarWidthKey); width.is_number_integer()) {
        sidebarWidth_ = std::clamp(width.get<int>(), settings::kBrowserSidebarWidthMin, settings::kBrowserSidebarWidthMax);
        resized();
    }
    // SC-138: the kept columns and extensions. A word this build does not know is passed over.
    if (const auto columns = labelSettings_->get(settings::kBrowserColumnsKey); columns.is_string()) {
        const auto &text = columns.get_ref<const std::string &>();
        for (std::size_t c = 1; c < kColumnNames.size(); ++c)
            columnsShown_[c] = false;
        for (std::size_t from = 0; from <= text.size();) {
            const auto comma = std::min(text.find(',', from), text.size());
            const auto word = std::string_view(text).substr(from, comma - from);
            for (std::size_t c = 1; c < kColumnNames.size(); ++c)
                if (word == kColumnNames[c].key)
                    columnsShown_[c] = true;
            from = comma + 1;
        }
    }
    if (const auto extensions = labelSettings_->get(settings::kBrowserShowExtensionsKey); extensions.is_boolean())
        showExtensions_ = extensions.get<bool>();
    const auto saved = settings.get(kLastLabel).get<std::string>();
    selected_ = findLabel(saved.empty() ? kFirstLabel : std::string_view(saved));
    pendingLabel_.clear();
    if (selected_ < 0 || collapsed(selected_)) {
        if (selected_ < 0 && !ready_ && saved.starts_with("place:"))
            pendingLabel_ = saved;
        selected_ = findLabel(kAllLabel);
        if (collapsed(selected_))
            selected_ = findLabel("label:User Library");
    }
    revealSidebarSelection();
    refill();
    repaint();
}
// SC-142: the index publishes all scanned Places together. Keep their old rows usable
// until then. A newly added folder has only its name and wheel until it has a volume id.
void BrowserPanel::showPendingPlaces(std::span<const LibraryFolder> pending) {
    std::erase_if(sidebar_, [](const Entry &e) { return e.heading && e.scanning; });
    for (auto &e : sidebar_)
        e.scanning = !ready_ && pending.empty() && !e.place.empty();
    if (!ready_) {
        for (const auto &folder : pending) {
            if (folder.starterDrums)
                continue;
            const auto &places = listing().places;
            const auto place = std::ranges::find_if(places, [&](const LibraryPlace &p) {
                return !p.starterDrums && (p.configuredRoot.empty() ? p.root : p.configuredRoot) == folder.root;
            });
            const auto label = std::ranges::find_if(sidebar_, [&](const Entry &e) {
                return folder.userLibrary ? !e.heading && e.name == "User Library"
                                          : place != places.end() && e.place == place->volumeId;
            });
            if (label != sidebar_.end())
                label->scanning = true;
            else {
                Entry waiting{juce::String::fromUTF8(folder.name.c_str()), User, true};
                waiting.scanning = true;
                sidebar_.insert(sidebar_.end() - 1, std::move(waiting));
            }
        }
    }
    if (std::ranges::any_of(sidebar_, &Entry::scanning))
        startTimerHz(10);
    else
        stopTimer();
    setSidebarScroll(sidebarScroll_);
    repaint(sidebarArea_);
}
void BrowserPanel::setLibrarySnapshot(std::shared_ptr<const BrowserLibrarySnapshot> library, bool ready,
                                      std::span<const LibraryFolder> pending) {
    ready_ = ready;
    if (library_ == library) {
        showPendingPlaces(pending);
        if (ready_) pendingLabel_.clear();
        return;
    }
    const auto priorLabel = labelKey(selected_);
    const auto keep = pendingLabel_.empty() ? labelKey(selected_) : pendingLabel_;
    const bool keepInView = selected_ >= 0 && sidebarArea_.intersects(sidebarRowBounds(selected_));
    // The old rows still borrow these sample and folder identities until the refill finishes.
    const auto priorLibrary = std::exchange(library_, std::move(library));
    updateMarkedSamples();
    // Live's added folders stand among the Places, after Current Project and before Add Folder; the
    // User Library's own label is Live's.
    auto addFolder = std::move(sidebar_.back());
    sidebar_.resize(baseEntries_ - 1);
    for (auto &e : sidebar_)
        if (e.glyph == User && e.name == "User Library") {
            e.place.clear();
            e.missing = false;
        }
    for (const auto &place : listing().places) {
        if (place.starterDrums)
            continue;
        if (place.userLibrary) {
            for (auto &e : sidebar_)
                if (e.glyph == User && e.name == "User Library") {
                    e.place = place.volumeId;
                    e.missing = !place.problem.empty();
                }
            continue;
        }
        sidebar_.push_back({juce::String::fromUTF8(place.name.c_str()), User, false, false, place.volumeId});
        sidebar_.back().missing = !place.problem.empty();
    }
    sidebar_.push_back(addFolder);
    showPendingPlaces(pending);
    selected_ = findLabel(keep);
    if (ready_ || selected_ >= 0)
        pendingLabel_.clear();
    if (selected_ < 0)
        selected_ = findLabel(kAllLabel);
    setSidebarScroll(sidebarScroll_);
    if (keepInView)
        revealSidebarSelection();
    if (revealedSample_ && !hotSwap_)
        selectRevealedSampleLabel();
    const bool sameLabel = labelKey(selected_) == priorLabel;
    refill(-1, hotSwap_ || sameLabel || revealedSample_.has_value());
    if (pendingExported_ && !hotSwap_ && selectExported(*pendingExported_))
        pendingExported_.reset();
    if (!hotSwap_ && !sameLabel && !revealedSample_)
        setPreviewRowShown(false);
    repaint();
}
bool BrowserPanel::setCurrentProjectLabelVisible(bool visible) {
    const int currentProject = findLabel(kCurrentProjectLabel);
    if (visible == (currentProject >= 0))
        return false;
    const auto key = labelKey(selected_);
    const bool inView = selected_ >= 0 && sidebarArea_.intersects(sidebarRowBounds(selected_));
    if (visible) {
        sidebar_.insert(sidebar_.begin() + static_cast<std::ptrdiff_t>(baseEntries_ - 1), {"Current Project", Project});
        ++baseEntries_;
    } else {
        sidebar_.erase(sidebar_.begin() + currentProject);
        --baseEntries_;
    }
    selected_ = findLabel(key);
    const bool selectionRemoved = selected_ < 0;
    if (selectionRemoved) {
        selected_ = findLabel(kAllLabel);
        setPreviewRowShown(false);
    }
    setSidebarScroll(sidebarScroll_);
    if (inView)
        revealSidebarSelection();
    repaint();
    return selectionRemoved;
}
void BrowserPanel::selectRevealedSampleLabel() {
    const auto *indexed = library_ ? library_->matchingFileAtPath(revealedSample_->path, LibraryQuery{""}) : nullptr;
    const bool inSamples = indexed && indexed->isSample();
    setCurrentProjectLabelVisible(projectLibrary_ || !inSamples);
    const int label = findLabel(inSamples ? kSamplesLabel : kCurrentProjectLabel);
    if (selected_ != label) {
        selected_ = label;
        revealSidebarSelection();
    }
}
void BrowserPanel::clearRevealedSample() {
    if (revealedSample_) {
        revealedSample_.reset();
        if (!projectLibrary_)
            setCurrentProjectLabelVisible(false);
    }
}
void BrowserPanel::revealSample(std::filesystem::path path) {
    const SafePointer<BrowserPanel> alive(this);
    cancelHotSwap();
    if (!alive || hotSwap_ || path.empty())
        return;
    const auto priorLabel = labelKey(selected_);
    revealedSample_ = LibraryFile{media::pathUtf8(path.filename()), std::move(path), {}};
    if (nativeFilePath(revealedSample_->path).endsWithIgnoreCase(".adi"))
        revealedSample_->kind = LibraryFile::Kind::Project;
    addFolderFocused_ = false;
    pendingLabel_.clear();
    selectRevealedSampleLabel();
    revealSidebarSelection();
    if (priorLabel != labelKey(selected_))
        setPreviewRowShown(false);
    search.setText({}, false);
    syncSearchClearButton();
    refill();
    const auto found = std::ranges::find_if(rows_, [this](const Row &row) {
        return row.file && row.file->path == revealedSample_->path;
    });
    if (found != rows_.end())
        list.selectRow(static_cast<int>(found - rows_.begin()));
    repaint();
}
bool BrowserPanel::selectExported(const std::filesystem::path &file) {
    const auto want = file.lexically_normal();
    const auto found = std::ranges::find_if(rows_, [&](const Row &row) {
        return row.file && row.file->path.lexically_normal() == want;
    });
    if (found == rows_.end())
        return false;
    list.selectRow(static_cast<int>(found - rows_.begin()));
    list.scrollToEnsureRowIsOnscreen(static_cast<int>(found - rows_.begin()));
    return true;
}
namespace {
constexpr const char *kSessionClipsOmitted =
    "Session clips were not brought along: only clips in the Arrangement can go with a track.";
}
// SC-143, SC-144. Only owned data crosses to the worker. The open song is read
// and the prepared import committed on its owner thread.
struct BrowserPanel::LibraryJob {
    std::filesystem::path path;
    std::int64_t track = 0, tick = 0;
    std::optional<std::int64_t> clip;
    bool insertFromList = false, omittedSessionClips = false;
    std::future<std::optional<library::Item>> work;
    std::future<TrackTree> tracks;
};
std::filesystem::path BrowserPanel::dropFolderAt(juce::Point<int> point, bool currentProject) const {
    std::filesystem::path destination;
    int label = selected_;
    const bool sidebar = sidebarArea_.contains(point);
    if (sidebar) {
        label = -1;
        for (int i = 0; i < static_cast<int>(sidebar_.size()); ++i)
            if (sidebarRowBounds(i).contains(point)) {
                label = i;
                break;
            }
    }
    if (label >= 0 && label < static_cast<int>(sidebar_.size())) {
        const auto &entry = sidebar_[static_cast<std::size_t>(label)];
        if (entry.glyph == Project) {
            if (currentProject)
                destination = media::projectFolder(root_.editStore());
        } else if (!entry.place.empty()) {
            for (const auto &place : listing().places)
                if (entry.place == place.volumeId && !place.starterDrums && place.problem.empty())
                    destination = place.root;
        }
    }
    if (!sidebar) {
        if (!list.getBounds().contains(point))
            return {};
        const auto at = point - list.getPosition();
        const int row = list.getRowContainingPosition(at.x, at.y);
        if (!destination.empty() && row >= 0 && row < static_cast<int>(rows_.size())) {
            const auto &result = rows_[static_cast<std::size_t>(row)];
            if (result.folder)
                destination /= result.folder->path;
            else if (result.file)
                destination = result.file->path.parent_path();
        }
    }
    return destination;
}
bool BrowserPanel::saveLibraryItemAt(juce::Point<int> point, std::int64_t track,
                                     std::optional<std::int64_t> clip) {
    if (!isVisible() || !getLocalBounds().contains(point))
        return false;
    if (hotSwap_ || libraryJob_)
        return true;
    try {
        if (!sidebarArea_.contains(point) && !list.getBounds().contains(point))
            return true;
        auto destination = dropFolderAt(point);
        if (destination.empty()) {
            root_.say(clip ? "Drop the clip on Current Project or a folder in Places."
                           : "Drop the track on Current Project or a folder in Places.");
            return true;
        }
        SQLite::Statement read(root_.editStore().db(), clip ? "SELECT name FROM clips WHERE track_id=? AND id=?"
                                                          : "SELECT name,kind FROM tracks WHERE id=?");
        read.bind(1, track);
        if (clip)
            read.bind(2, *clip);
        if (!read.executeStep())
            return true;
        if (!clip && (read.getColumn(1).getString() == "return" || read.getColumn(1).getString() == "master")) {
            root_.say("Return and Main tracks cannot be saved to the library.");
            return true;
        }
        auto title = juce::File::createLegalFileName(juce::String::fromUTF8(read.getColumn(0).getString().c_str()));
        auto job = std::make_shared<LibraryJob>();
        job->track = track;
        job->clip = clip;
        job->path = std::move(destination);
        libraryJob_ = std::move(job);
        libraryName_.setTitle(clip ? "Save Clip" : "Save Track");
        libraryName_.setText(title.isEmpty() ? (clip ? "Clip" : "Track") : title, false);
        const auto row = contentArea_.withHeight(kRowHeight);
        libraryName_.setBounds(row.withY(std::clamp(point.y - kRowHeight / 2, row.getY(),
                                                    std::max(row.getY(), contentArea_.getBottom() - kRowHeight))));
        libraryName_.setVisible(true);
        libraryName_.toFront(false);
        if (libraryName_.isShowing())
            libraryName_.grabKeyboardFocus();
        libraryName_.selectAll();
    } catch (const std::exception &e) {
        root_.say(e.what());
    }
    return true;
}
void BrowserPanel::confirmLibrarySave() {
    if (!libraryJob_ || !libraryName_.isVisible())
        return;
    const auto title = libraryName_.getText().trim();
    if (title.isEmpty() || title == "." || title == ".." || title != juce::File::createLegalFileName(title)) {
        root_.say(libraryJob_->clip ? "Choose a valid clip name." : "Choose a valid track name.");
        return;
    }
    if (!libraryJob_->clip && title.endsWithIgnoreCase(".clip")) {
        root_.say("The .clip ending is reserved for library clips. Choose a different track name.");
        return;
    }
    libraryName_.setVisible(false);
    try {
        auto &job = *libraryJob_;
        job.path /= media::pathFromUtf8(title.toStdString() + (job.clip ? ".clip.adi" : ".adi"));
        auto item = library::capture(root_.editStore(), job.track, job.clip);
        job.omittedSessionClips = item.omittedSessionClips;
        job.work = std::async(std::launch::async, [item = std::move(item), path = job.path]() -> std::optional<library::Item> {
            const auto result = library::save(item, path);
            if (!result.ok)
                throw std::runtime_error(result.error);
            return std::nullopt;
        });
    } catch (const std::exception &e) {
        libraryJob_.reset();
        root_.say(e.what());
    }
}
bool BrowserPanel::dropLibraryFile(const juce::StringArray &files, std::int64_t track, std::int64_t tick,
                                   bool insertFromList) {
    if (files.size() != 1 || !files[0].endsWithIgnoreCase(".clip.adi"))
        return false;
    if (libraryJob_) {
        root_.say("Finish the current Browser transfer first.");
        return true;
    }
    try {
        auto job = std::make_shared<LibraryJob>();
        job->track = track;
        job->tick = tick;
        job->insertFromList = insertFromList;
        job->path = media::pathFromUtf8(files[0].toStdString());
        job->work = std::async(std::launch::async, [path = job->path]() -> std::optional<library::Item> {
            StoreError error{};
            auto source = Store::open(path, error, true);
            if (!source)
                throw std::runtime_error(toString(error));
            SQLite::Statement read(source->db(), "SELECT id,track_id FROM clips LIMIT 2");
            if (!read.executeStep())
                throw std::runtime_error("The library file has no clip.");
            const auto clip = read.getColumn(0).getInt64(), from = read.getColumn(1).getInt64();
            if (read.executeStep())
                throw std::runtime_error("The library file contains more than one clip.");
            return library::capture(*source, from, clip);
        });
        libraryJob_ = std::move(job);
    } catch (const std::exception &e) {
        root_.say(e.what());
    }
    return true;
}
// SC-403, manual 5.4.3. Inspect a project only when it is unfolded. Read its actual
// contents on drop, using a separate read-only store and no second audio engine.
void BrowserPanel::openBrowserProject(std::filesystem::path path, std::optional<std::int64_t> sourceTrack) {
    if (libraryJob_) {
        root_.say("Finish the current Browser transfer first.");
        return;
    }
    try {
        auto job = std::make_shared<LibraryJob>();
        job->path = path;
        auto open = [path = std::move(path)] {
            StoreError error{};
            auto source = Store::open(path, error, true);
            if (!source)
                throw std::runtime_error(toString(error));
            return source;
        };
        if (sourceTrack) {
            job->work = std::async(std::launch::async, [open, id = *sourceTrack]() -> std::optional<library::Item> {
                auto source = open();
                return library::capture(*source, id, std::nullopt);
            });
        } else {
            job->tracks = std::async(std::launch::async, [open] {
                auto source = open();
                TrackTree tracks;
                SQLite::Statement read(source->db(), "SELECT id,coalesce(parent_id,0),name FROM tracks "
                    "WHERE kind NOT IN ('master','return') ORDER BY index_in_parent,id");
                while (read.executeStep())
                    tracks[read.getColumn(1).getInt64()].emplace_back(
                        read.getColumn(0).getInt64(), juce::String::fromUTF8(read.getColumn(2).getString().c_str()));
                return tracks;
            });
        }
        libraryJob_ = std::move(job);
    } catch (const std::exception &e) {
        root_.say(e.what());
    }
}
bool BrowserPanel::projectDrag(const juce::var &description) {
    const auto *fields = description.getArray();
    return fields && fields->size() == 3 && (*fields)[0].toString() == "adi-project" &&
           (*fields)[1].isString() && (*fields)[2].isInt64();
}
bool BrowserPanel::dropProject(const juce::var &description) {
    if (!projectDrag(description))
        return false;
    const auto &fields = *description.getArray();
    openBrowserProject(media::pathFromUtf8(fields[1].toString().toStdString()), static_cast<juce::int64>(fields[2]));
    return true;
}
void BrowserPanel::expandProjects() {
    if (hotSwap_)
        return;
    if ((!library_ || !library_->hasProjects()) && (!projectLibrary_ || !projectLibrary_->hasProjects()) &&
        !revealedSample_)
        return;
    // Insert the tracks after the files have been sorted. A group's children
    // stay in song order even when the folder is sorted by file size or date.
    for (std::size_t i = rows_.size(); i-- > 0;) {
        auto &entry = rows_[i];
        const auto *file = entry.file;
        if (!file || file->kind != LibraryFile::Kind::Project || isLibraryClip(*file))
            continue;
        entry.project = true;
        const auto found = unfolded_.find(file->path);
        if (found == unfolded_.end())
            continue;
        entry.folderOpen = true;
        const auto &tree = found->second;
        std::vector<Row> children;
        const auto append = [&](auto &self, std::int64_t parent, int depth) -> void {
            const auto group = tree.find(parent);
            if (group == tree.end())
                return;
            for (const auto &[id, name] : group->second) {
                if (id <= 0)
                    continue;
                Row child{file, nullptr, {}, nullptr, depth};
                child.sourceTrack = id;
                child.trackName = name;
                if (tree.contains(id)) {
                    child.group = "track:" + std::to_string(id) + ":" + media::pathUtf8(file->path);
                    child.folderOpen = openGroups_.contains(child.group);
                }
                children.push_back(child);
                if (child.folderOpen)
                    self(self, id, depth + 1);
            }
        };
        append(append, 0, entry.depth + 1);
        rows_.insert(rows_.begin() + static_cast<std::ptrdiff_t>(i + 1), children.begin(), children.end());
    }
}
void BrowserPanel::pollLibraryTransfer() {
    if (libraryJob_ && libraryJob_->tracks.valid()) {
        if (libraryJob_->tracks.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        auto job = std::move(libraryJob_);
        try {
            auto tracks = job->tracks.get();
            if (tracks.empty())
                root_.say("This project contains no tracks to import.");
            else {
                unfolded_[job->path] = std::move(tracks);
                refill(list.getLastRowSelected());
            }
        } catch (const std::exception &e) {
            root_.say(e.what());
        }
        return;
    }
    if (!libraryJob_ || !libraryJob_->work.valid() ||
        libraryJob_->work.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    auto job = std::move(libraryJob_);
    try {
        if (auto item = job->work.get()) {
            // A list activation can make a new track. A drag has an explicit destination.
            if (job->insertFromList && job->track && item->clip) {
                SQLite::Statement destination(root_.editStore().db(),
                    "SELECT kind FROM tracks WHERE id=? AND locked=0 AND frozen=0");
                destination.bind(1, job->track);
                const auto kind = destination.executeStep() ? destination.getColumn(0).getString() : std::string{};
                for (const auto &entry : item->tracks.front().at("rows")) {
                    if (entry.at("table") != "clips")
                        continue;
                    const bool midi = entry.at("before").at("kind") == "midi";
                    if (midi ? kind != "midi" && kind != "instrument" : kind != "audio")
                        job->track = 0;
                    break;
                }
            }
            // A project track has no selected clip. Its edit commands belong to the headers.
            if (root_.placeLibraryItem(*item, job->track, job->tick) && list.hasKeyboardFocus(true)) {
                if (item->clip)
                    focusIfShowing(root_.arrangement.canvas);
                else
                    focusIfShowing(root_.arrangement.headers);
            }
        } else {
            const SafePointer<BrowserPanel> alive(this);
            revealExported(job->path);
            if (alive && job->omittedSessionClips)
                root_.say(kSessionClipsOmitted);
        }
    } catch (const std::exception &e) {
        root_.say(e.what());
    }
}
bool AdiRootComponent::placeLibraryItem(const library::Item &item, std::int64_t track, std::int64_t tick) {
    try {
        auto transfer = library::prepare(editStore(), item, track, tick, retainedDeviceId ? retainedDeviceId() : 0,
                                         editRate(), importChoicesFrom(commands_.settings()).copyIn);
        transfer.requests.front().selBefore = session_.advisory();
        const auto placed = transfer.track, clip = transfer.clip;
        const bool omittedVariations = transfer.omittedVariations;
        if (!edited(submitter_.commitPrepared(std::move(transfer), library::commit)))
            return false;
        arrangement.revealTrack = placed;
        if (clip)
            selectClip(clip);
        else {
            auto &selection = arrangement.geometry.selection;
            selection.track = placed;
            selection.toTrack = 0;
            selection.picked.clear();
            selection.clearMaterial();
            publishSelection();
        }
        std::string notice = item.omittedSessionClips ? kSessionClipsOmitted : "";
        if (omittedVariations)
            notice += std::string(notice.empty() ? "" : " ") + "Imported without clip settings this project's format cannot hold.";
        if (!notice.empty())
            say(std::move(notice));
        return true;
    } catch (const std::exception &e) {
        return fail(e.what());
    }
}
void BrowserPanel::revealExported(std::filesystem::path file) {
    const SafePointer<BrowserPanel> alive(this);
    cancelHotSwap();
    if (!alive || hotSwap_ || file.empty())
        return;
    pendingExported_.reset();
    file = file.lexically_normal();
    if (library_)
        for (const auto &place : listing().places) {
            if (place.starterDrums || place.root.empty())
                continue;
            const auto inside = file.lexically_relative(place.root.lexically_normal());
            if (inside.empty() || inside.is_absolute() || *inside.begin() == "..")
                continue;
            int label = -1;
            for (int i = 0; i < static_cast<int>(sidebar_.size()) && label < 0; ++i)
                if (!sidebar_[static_cast<std::size_t>(i)].heading && sidebar_[static_cast<std::size_t>(i)].place == place.volumeId)
                    label = i;
            if (label < 0)
                continue;
            // The folders down to the file, open; then the Place chosen as a click on it chooses it.
            auto &open = openFolders_[place.volumeId];
            for (auto folder = inside.parent_path(); !folder.empty(); folder = folder.parent_path())
                open.insert(folder);
            search.setText({}, false);
            syncSearchClearButton();
            choose(label);
            refill();
            if (selectExported(file))
                return repaint();
            // Not indexed yet: its folder selected, and the file when the rescan comes in.
            const auto folder = std::ranges::find_if(rows_, [&](const Row &row) {
                return row.folder && row.folder->path == inside.parent_path();
            });
            if (folder != rows_.end())
                list.selectRow(static_cast<int>(folder - rows_.begin()));
            pendingExported_ = file;
            if (requestLibraryRescan)
                requestLibraryRescan();
            return repaint();
        }
    revealSample(std::move(file));
}
void BrowserPanel::setCurrentProjectSnapshot(std::shared_ptr<const BrowserLibrarySnapshot> library) {
    if (projectLibrary_ == library)
        return;
    // Keep the previous publication alive until the rows that borrowed it have been cleared.
    const auto previous = std::exchange(projectLibrary_, std::move(library));
    updateMarkedSamples();
    bool keepListPosition = true;
    if (revealedSample_ && !hotSwap_)
        selectRevealedSampleLabel();
    else if (!revealedSample_ && static_cast<bool>(previous) != static_cast<bool>(projectLibrary_))
        keepListPosition = !setCurrentProjectLabelVisible(static_cast<bool>(projectLibrary_));
    if (hotSwap_ && hotSwap_->samples) {
        refill(-1, keepListPosition);
    } else if (!hotSwap_ && selected_ >= 0) {
        const auto glyph = sidebar_[static_cast<std::size_t>(selected_)].glyph;
        if (glyph == Project || glyph == All || glyph == Favorite)
            refill(-1, keepListPosition);
    }
}
void BrowserPanel::setDevicePresets(std::vector<preset::Entry> entries) {
    devicePresets_.clear();
    for (auto &entry : entries)
        devicePresets_[entry.deviceKey].push_back(std::move(entry));
    for (auto &[key, children] : devicePresets_) {
        (void)key;
        std::sort(children.begin(), children.end(), presetNameLess);
    }
    refill();
}
void BrowserPanel::setHotSwap(std::optional<HotSwapFilter> filter) {
    if (!hotSwap_ && !filter)
        return;
    if (!hotSwap_) {
        idleSearch_ = search.getText();
        search.setText(swapSearch_, false);
    } else if (!filter) {
        swapSearch_ = search.getText();
        search.setText(std::exchange(idleSearch_, {}), false);
    }
    hotSwap_ = std::move(filter);
    locateSwap_ = hotSwap_ && (!hotSwap_->deviceKey.empty() || !hotSwap_->sample.path.empty());
    if (locateSwap_ || (hotSwap_ && hotSwap_->subtype == "drum")) {
        search.setText({}, false);
        closedDevices_.erase("device:" + hotSwap_->deviceKey);
        openGroups_.insert("swap:sample");
    }
    root_.devices.repaint();
    layoutLabels();
    syncSearchClearButton();
    list.setMultipleSelectionEnabled(!hotSwap_);
    refill();
    setPreviewRowShown(false);
    repaint();
    if (hotSwap_ && !hotSwap_->samples && hotSwap_->subtype != "drum" && scanPlugins && pluginScan_.phase == PluginScan::Phase::NotStarted)
        scanPlugins();
}
bool BrowserPanel::cancelHotSwap() {
    if (!hotSwap_)
        return false;
    if (leaveHotSwap)
        leaveHotSwap();
    else
        setHotSwap(std::nullopt);
    return true;
}
void BrowserPanel::appendPlaceRows(std::span<const BrowserLibrarySnapshot::Folder> folders, std::size_t folder, int depth,
                                   const std::set<std::filesystem::path> &open) {
    const auto &parent = folders[folder];
    for (const auto child : parent.children) {
        const auto &directory = folders[child];
        const auto expanded = open.contains(directory.path);
        rows_.push_back({nullptr, nullptr, {}, nullptr, depth, nullptr, {}, &directory, expanded});
        if (expanded)
            appendPlaceRows(folders, child, depth + 1, open);
    }
    for (const auto index : parent.files) {
        const auto *file = &listing().files[index];
        shown_.push_back(file);
        rows_.push_back({file, nullptr, {}, nullptr, depth});
    }
}
bool BrowserPanel::favoritesShown() const noexcept {
    return !hotSwap_ && selected_ >= 0 && sidebar_[static_cast<std::size_t>(selected_)].glyph == Favorite;
}
const BrowserPanel::Row *BrowserPanel::favoriteSelection() const noexcept {
    const int index = list.getLastRowSelected();
    if (!labelSettings_ || index < 0 || static_cast<std::size_t>(index) >= rows_.size())
        return nullptr;
    const auto &row = rows_[static_cast<std::size_t>(index)];
    return (row.file && row.file->isSample()) || row.device || row.plugin ? &row : nullptr;
}
bool BrowserPanel::canMarkSelection() const noexcept {
    return favoriteSelection() != nullptr;
}
std::string BrowserPanel::favoriteKey(const Row &row) {
    if (row.file && row.file->isSample())
        return std::string(kSampleMarkPrefix) + media::pathUtf8(row.file->path);
    if (row.device)
        return "device:" + std::string(row.device->uid);
    if (row.plugin) {
        const auto &plugin = *row.plugin;
        const auto shell = plugin.shellId ? settings::Value(*plugin.shellId) : settings::Value();
        return "plugin:" + settings::Value::array({plugin.format, plugin.uid, shell}).dump();
    }
    return {};
}
unsigned BrowserPanel::favoriteMarks(const Row &row) const {
    if (row.file && row.file->isSample()) {
        const auto found = sampleMarks_.find(row.file->path);
        return found == sampleMarks_.end() ? 0u : found->second;
    }
    if (favoriteMarks_.empty())
        return 0;
    const auto found = favoriteMarks_.find(favoriteKey(row));
    return found == favoriteMarks_.end() ? 0u : found->second;
}
void BrowserPanel::loadFavoriteMarks() {
    favoriteMarks_.clear();
    sampleMarks_.clear();
    const auto snapshot = labelSettings_->get(settings::kBrowserFavoriteMarksKey);
    for (const auto &[key, value] : snapshot.items()) {
        const auto marks = value.get<unsigned>();
        if (key.starts_with(kSampleMarkPrefix))
            sampleMarks_.emplace(media::pathFromUtf8(key.substr(kSampleMarkPrefix.size())), marks);
        else
            favoriteMarks_.emplace(key, marks);
    }
    updateMarkedSamples();
}
void BrowserPanel::updateMarkedSamples() {
    markedSamples_.clear();
    if (sampleMarks_.empty())
        return;
    std::unordered_set<std::filesystem::path, LibraryPathHash> projectMarks;
    if (projectLibrary_)
        for (const auto &sample : projectLibrary_->listing().files)
            if (sample.isSample() && sampleMarks_.contains(sample.path)) {
                markedSamples_.push_back(&sample);
                projectMarks.insert(sample.path);
            }
    for (const auto &sample : listing().files)
        if (sample.isSample() && sampleMarks_.contains(sample.path) && !projectMarks.contains(sample.path))
            markedSamples_.push_back(&sample);
}
bool BrowserPanel::toggleSelectionMark(unsigned slot) {
    const auto *row = favoriteSelection();
    return row && toggleFavoriteMark(favoriteKey(*row), slot);
}
bool BrowserPanel::toggleFavoriteMark(const std::string &identity, unsigned slot) {
    if (!labelSettings_ || identity.empty() || slot > kCollectionColours.size())
        return false;
    auto snapshot = labelSettings_->get(settings::kBrowserFavoriteMarksKey);
    const bool firstMark = snapshot.empty();
    const auto before = snapshot.value(identity, 0u);
    const auto next = before ^ (1u << slot);
    if (next == 0)
        snapshot.erase(identity);
    else
        snapshot[identity] = next;
    std::string error;
    if (!labelSettings_->set(settings::kBrowserFavoriteMarksKey, snapshot, {}, error)) {
        root_.say(std::move(error));
        return true;
    }
    loadFavoriteMarks();
    if (firstMark) {
        const int favorites = findLabel("label:Favorites");
        if (favorites >= 0 && sidebar_[static_cast<std::size_t>(favorites)].hidden) {
            sidebar_[static_cast<std::size_t>(favorites)].hidden = false;
            saveLabel(favorites);
            setSidebarScroll(sidebarScroll_);
            repaint(sidebarArea_);
        }
    }
    if (favoritesShown() && ((before == 0) != (next == 0)))
        refill(-1, true);
    else
        list.repaint();
    root_.commands().manager.commandStatusChanged();
    if (!labelSettings_->save(error))
        root_.say(std::move(error));
    return true;
}
void BrowserPanel::appendContextFavorites(juce::PopupMenu &menu, const Row &row) {
    if (!labelSettings_)
        return;
    const auto key = favoriteKey(row);
    if (key.empty())
        return;
    const auto marks = favoriteMarks(row);
    const auto toggle = [owner = SafePointer<BrowserPanel>(this), key](unsigned slot) {
        if (owner)
            owner->toggleFavoriteMark(key, slot);
    };
    const auto *keys = root_.commands().manager.getKeyMappings();
    const auto add = [&](juce::PopupMenu &to, juce::PopupMenu::Item item, unsigned slot) {
        const auto shortcuts = keys->getKeyPressesAssignedToCommand(AppCommands::ToggleFavorite + static_cast<int>(slot));
        if (!shortcuts.isEmpty())
            item.shortcutKeyDescription = shortcuts[0].getTextDescriptionWithIcons();
        to.addItem(std::move(item).setAction([toggle, slot] { toggle(slot); }));
    };
    const bool favorite = (marks & (1u << kFavoriteSlot)) != 0;
    add(menu, juce::PopupMenu::Item(favorite ? "Remove from Favorites" : "Add to Favorites"), kFavoriteSlot);
    juce::PopupMenu colours;
    for (std::size_t i = 0; i < kCollectionColours.size(); ++i) {
        add(colours, juce::PopupMenu::Item(kCollectionColours[i].name)
                         .setColour(collectionColour(i)).setTicked((marks & (2u << i)) != 0),
            static_cast<unsigned>(i) + 1u);
    }
    menu.addSubMenu("Collection Colors", colours);
}
namespace {
// SC-689: a rack that cannot play yet leaves the Browser until it plays: the MIDI Effect Rack always, and
// the empty Drum Rack in a song without the drum storage. Playback skips such a rack with its chains.
bool rackPlays(const BuiltinInfo &device, bool drumRackAvailable) {
    return device.rackKind != "midi_effect" && (device.rackKind != "drum" || drumRackAvailable);
}
} // namespace
void BrowserPanel::refillFavorites(const LibraryQuery &query) {
    rows_.clear();
    for (const auto *sample : markedSamples_)
        if (query.matches(sample->name)) {
            shown_.push_back(sample);
            rows_.push_back({sample, nullptr, {}});
        }
    if (favoriteMarks_.empty())
        return;
    if (drumRackAvailable_) {
        Row row{nullptr, &kDrumRackInfo, {}};
        if (favoriteMarks(row) && query.matches(kDrumRackInfo.name))
            rows_.push_back(row);
    }
    for (const auto &device : browserCatalog()) {
        Row row{nullptr, &device, {}};
        if (rackPlays(device, drumRackAvailable_) && favoriteMarks(row) && query.matches(device.name))
            rows_.push_back(row);
    }
    for (const auto &plugin : pluginScan_.listing.plugins) {
        Row row{nullptr, nullptr, {}, &plugin};
        if (favoriteMarks(row) && query.matches(plugin.name, plugin.vendor))
            rows_.push_back(row);
    }
}
namespace {
const std::filesystem::path *browserRowPath(const BrowserPanel::Row &row) {
    if (row.file) return &row.file->path;
    if (row.folder) return &row.folder->path;
    if (row.savedPreset) return &row.savedPreset->path;
    return nullptr;
}
const void *browserCatalogueRow(const BrowserPanel::Row &row) {
    return row.device ? static_cast<const void *>(row.device) : row.plugin;
}
struct BrowserListPosition {
    std::unordered_set<std::filesystem::path, LibraryPathHash> paths;
    std::unordered_set<const void *> catalogue;
    std::unordered_set<std::int64_t> grooves;
    const std::filesystem::path *primaryPath = nullptr;
    const void *primaryCatalogue = nullptr;
    std::int64_t primaryGroove = 0;
    juce::Point<int> scroll;
};
} // namespace
void BrowserPanel::refill(int selectRow, bool keepListPosition) {
    std::optional<BrowserListPosition> previous;
    if (keepListPosition) {
        auto &position = previous.emplace();
        position.scroll = list.getViewport()->getViewPosition();
        const int primary = list.getLastRowSelected();
        const auto selection = list.getSelectedRows();
        for (int i = 0; i < selection.getNumRanges(); ++i) {
            const auto range = selection.getRange(i);
            for (int row = range.getStart(); row < range.getEnd(); ++row) {
                const auto &item = rows_[static_cast<std::size_t>(row)];
                if (const auto *path = browserRowPath(item)) {
                    position.paths.insert(*path);
                    if (row == primary) position.primaryPath = path;
                } else if (const auto *catalogue = browserCatalogueRow(item)) {
                    position.catalogue.insert(catalogue);
                    if (row == primary) position.primaryCatalogue = catalogue;
                } else if (item.grooveId != 0) {
                    position.grooves.insert(item.grooveId);
                    if (row == primary) position.primaryGroove = item.grooveId;
                }
            }
        }
    }
    const LibraryQuery query{search.getText().toStdString()};
    const auto limitValue = !query.empty() ? root_.commandSettings().get("library.maxResults") : settings::Value{};
    const auto cap = limitValue.is_number_integer() ? limitValue.get<std::int64_t>() : 0;
    const bool hasGrooves = (library_ && library_->hasGrooves()) || (projectLibrary_ && projectLibrary_->hasGrooves());
    const bool customLabel = !hotSwap_ && selected_ >= 0 &&
                             !sidebar_[static_cast<std::size_t>(selected_)].userLabel.empty();
    const std::size_t earlyCap =
        (cap > 0 && !query.empty() && !sortAscending_ && !hasTagFilters() && !tagPanelOpen() && !customLabel &&
         (root_.grooves.available || !hasGrooves))
            ? static_cast<std::size_t>(cap)
            : 0;
    refillRows(query, earlyCap);
    if (!root_.grooves.available && hasGrooves) {
        // Places and searches share the library snapshot with songs that can import grooves.
        const auto isGroove = [](const LibraryFile *file) { return file && file->kind == LibraryFile::Kind::Groove; };
        std::erase_if(rows_, [&](const Row &row) { return isGroove(row.file); });
        std::erase_if(shown_, isGroove);
    }
    filterRows();
    sortRows(cap > 0 && !query.empty() ? static_cast<std::size_t>(cap) : 0);
    expandProjects();
    if (!query.empty()) {
        if (cap > 0) {
            const auto total = std::ranges::count_if(rows_, [](const Row &row) { return row.selectable(); });
            if (total > cap) {
                std::vector<Row> capped;
                capped.reserve(std::min<std::size_t>(rows_.size(), static_cast<std::size_t>(cap) + 16));
                std::optional<Row> pendingHeading;
                std::int64_t kept = 0;
                for (auto &row : rows_) {
                    if (!row.selectable()) {
                        pendingHeading = std::move(row);
                        continue;
                    }
                    if (kept >= cap)
                        break;
                    if (pendingHeading) {
                        capped.push_back(std::move(*pendingHeading));
                        pendingHeading.reset();
                    }
                    capped.push_back(std::move(row));
                    ++kept;
                }
                rows_.swap(capped);
                shown_.clear();
                for (const auto &row : rows_)
                    if (row.file != nullptr)
                        shown_.push_back(row.file);
            }
        }
    }
    noteEmptySearch();
    if (previous) {
        juce::SparseSet<int> selected;
        int primary = -1;
        if (!previous->paths.empty() || !previous->catalogue.empty() || !previous->grooves.empty())
            for (int row = 0; row < static_cast<int>(rows_.size()); ++row) {
                const auto &item = rows_[static_cast<std::size_t>(row)];
                const auto *path = browserRowPath(item);
                const auto *catalogue = browserCatalogueRow(item);
                if ((path && previous->paths.contains(*path)) || (catalogue && previous->catalogue.contains(catalogue)) ||
                    (item.grooveId != 0 && previous->grooves.contains(item.grooveId))) {
                    selected.addRange({row, row + 1});
                    if ((path && previous->primaryPath && *path == *previous->primaryPath) ||
                        (catalogue && catalogue == previous->primaryCatalogue) ||
                        (item.grooveId != 0 && item.grooveId == previous->primaryGroove))
                        primary = row;
                }
            }
        {
            const juce::ScopedValueSetter restoring(restoringListSelection_, true);
            list.updateContent();
            if (primary >= 0) list.selectRow(primary, true);
            list.setSelectedRows(selected, juce::dontSendNotification);
            lastSelected_ = list.getLastRowSelected();
        }
        updatePreviewSelection();
        list.getViewport()->setViewPosition(previous->scroll);
    } else {
        list.updateContent();
        list.deselectAllRows();
        lastSelected_ = -1;
        if (locateSwap_ && hotSwap_ && search.getText().isEmpty() && selectRow < 0) {
            const auto &target = *hotSwap_;
            for (std::size_t i = 0; i < rows_.size(); ++i) {
                const auto &item = rows_[i];
                if (target.samples) {
                    if (!item.file || item.file->path != target.sample.path) continue;
                } else if (item.device) {
                    if (preset::deviceKey({"internal", std::string(item.device->uid), {}}) != target.deviceKey) continue;
                } else if (item.plugin) {
                    const auto &plugin = *item.plugin;
                    if (preset::deviceKey({plugin.format, plugin.uid, plugin.shellId}) != target.deviceKey) continue;
                } else if (!item.savedPreset || item.savedPreset->deviceKey != target.deviceKey ||
                           item.savedPreset->name != target.targetName) {
                    continue;
                }
                selectRow = static_cast<int>(i);
                if (target.samples || item.savedPreset) break;
            }
            if (selectRow >= 0) locateSwap_ = false;
        }
        if (selectRow >= 0)
            list.selectRow(selectRow);
    }
    updateTags();
    list.repaint();
}
void BrowserPanel::enableGrooves() {
    const auto after = std::ranges::find(sidebar_, Samples, &Entry::glyph);
    if (after == sidebar_.end() || std::ranges::find(sidebar_, Grooves, &Entry::glyph) != sidebar_.end())
        return;
    // SC-762: Grooves belongs to Categories. Library scans replace only the Places below it.
    Entry entry{"Grooves", Grooves};
    entry.section = after->section;
    entry.factoryName = entry.name;
    const auto at = sidebar_.insert(after + 1, std::move(entry));
    ++baseEntries_;
    if (selected_ >= at - sidebar_.begin())
        ++selected_;
}
void BrowserPanel::showGrooves() {
    const SafePointer<BrowserPanel> alive(this);
    cancelHotSwap();
    if (!alive || hotSwap_)
        return;
    const auto found = std::ranges::find(sidebar_, Grooves, &Entry::glyph);
    if (found == sidebar_.end())
        return;
    const int index = static_cast<int>(found - sidebar_.begin());
    if (found->hidden) {
        found->hidden = false;
        saveLabel(index);
        setSidebarScroll(sidebarScroll_);
        repaint(sidebarArea_);
    }
    search.setText({}, false);
    syncSearchClearButton();
    choose(index);
}
void BrowserPanel::refreshGrooves() {
    if (selected_ < 0)
        return;
    if (hotSwap_ || selected_ >= static_cast<int>(sidebar_.size()))
        return;
    const auto glyph = sidebar_[static_cast<std::size_t>(selected_)].glyph;
    if (glyph == Grooves || glyph == All)
        refill(-1, true);
}
juce::var BrowserPanel::grooveDescription(std::int64_t id) {
    juce::Array<juce::var> data;
    data.add("adi-groove");
    data.add(juce::var(static_cast<juce::int64>(id)));
    return juce::var(std::move(data));
}
std::int64_t BrowserPanel::droppedGroove(const juce::var& description) {
    const auto* data = description.getArray();
    if (!data || data->size() != 2 || (*data)[0].toString() != "adi-groove" || !(*data)[1].isInt64()) return 0;
    return static_cast<juce::int64>((*data)[1]);
}
juce::String BrowserPanel::droppedGrooveFile(const juce::var& description) {
    const auto* data = description.getArray();
    if (!data || data->size() != 2 || (*data)[0].toString() != "adi-groove-file" || !(*data)[1].isString()) return {};
    return (*data)[1].toString();
}
void BrowserPanel::refillRows(const LibraryQuery &query, std::size_t earlyCap) {
    shown_.clear();
    const Entry none{};
    const auto &chosen = !hotSwap_ && selected_ >= 0 ? sidebar_[static_cast<std::size_t>(selected_)] : none;
    const bool all = chosen.glyph == All || !chosen.userLabel.empty();
    const bool sounds = chosen.glyph == Sounds;
    const auto appendGrooves = [&] {
        const auto append = [&](const auto &patterns) {
            for (const auto &[key, pattern] : patterns) {
                if (!query.matches(pattern.name))
                    continue;
                Row row;
                row.grooveId = key;
                row.heading = juce::String::fromUTF8(pattern.name.c_str());
                rows_.push_back(std::move(row));
            }
        };
        append(groove::swings());
        try { append(groove::read(root_.editStore().db()).patterns); }
        catch (const std::exception &ex) { root_.say(ex.what()); }
    };
    if (chosen.glyph == Grooves) {
        rows_.clear();
        appendGrooves();
        if (library_ && !root_.grooves.swapping()) {
            std::vector<const LibraryFile *> files;
            library_->appendFiles(query, nullptr, files);
            for (const auto *file : files) {
                if (file->kind != LibraryFile::Kind::Groove) continue;
                Row row;
                row.file = file;
                rows_.push_back(std::move(row));
                shown_.push_back(file);
            }
        }
        return;
    }
    // Drum mappings cannot be represented by a single-device or chain preset.
    if (hotSwap_ && hotSwap_->subtype == "drum" && !hotSwap_->samples) {
        rows_.clear();
        rows_.push_back({nullptr, nullptr, "No matching devices or presets"});
        return;
    }
    const bool swappingDevices = hotSwap_ && !hotSwap_->samples;
    const bool showPlugins = swappingDevices || all || chosen.glyph == PlugIns;
    using Role = ::adi::detail::DeviceRole;
    const auto swapRole = swappingDevices ? ::adi::detail::deviceRole(hotSwap_->subtype) : Role::AudioEffect;
    if (favoritesShown()) {
        refillFavorites(query);
        return;
    }
    // Keep the typed results separate from how a panel groups them for display.
    const bool samples = hotSwap_ ? hotSwap_->samples : chosen.samples;
    const bool browsePlace = !samples && query.empty() && !chosen.place.empty() && !hasTagFilters();
    LibraryQueryResults hits;
    if (all) {
        hits.files.swap(shown_);
        queryLibrary(query, {library_.get(), browserCatalog(), pluginScan_.listing.plugins, &devicePresets_,
                             projectLibrary_.get()}, hits, earlyCap);
        hits.files.swap(shown_);
    } else if (chosen.glyph == Project) {
        if (projectLibrary_)
            projectLibrary_->appendSamples(query, nullptr, shown_, earlyCap);
        if (revealedSample_ && std::ranges::none_of(shown_, [this](const LibraryFile *file) {
                return file->path == revealedSample_->path;
            }))
            shown_.push_back(&*revealedSample_);
    } else if (sounds) {
        queryLibrary(query, {nullptr, {}, {}, &devicePresets_}, hits);
        // SC-763: only a known instrument can supply a sound. All still finds every preset.
        if (!hits.presets.empty()) {
            std::unordered_set<std::string> instruments;
            for (const auto &device : browserCatalog())
                if (device.instrument)
                    instruments.insert(preset::deviceKey({"internal", std::string(device.uid), {}}));
            for (const auto &plugin : pluginScan_.listing.plugins)
                if (plugin.kind == PluginEntry::Kind::Instrument)
                    instruments.insert(preset::deviceKey({plugin.format, plugin.uid, plugin.shellId}));
            std::erase_if(hits.presets, [&](const auto *entry) { return !instruments.contains(entry->deviceKey); });
        }
        std::ranges::sort(hits.presets, presetNameLess, [](const preset::Entry *entry) -> const preset::Entry & {
            return *entry;
        });
    } else if (library_ && chosen.glyph == Clips) {
        // Filter before the search limit, so ordinary projects cannot crowd out saved clips.
        library_->appendFiles(query, nullptr, shown_);
        std::erase_if(shown_, [](const auto *file) { return !isLibraryClip(*file); });
    } else if (library_ && chosen.glyph == Templates) {
        library_->appendFiles(query, nullptr, shown_, BrowserLibrarySnapshot::FileFilter::Templates, earlyCap);
    } else if (library_ && chosen.glyph == Tunings) {
        library_->appendFiles(query, nullptr, shown_, BrowserLibrarySnapshot::FileFilter::Tunings, earlyCap);
    } else if (library_ && samples) {
        library_->appendSamples(query, nullptr, shown_, earlyCap);
    } else if (library_ && !browsePlace && !chosen.place.empty()) {
        library_->appendFiles(query, &chosen.place, shown_, BrowserLibrarySnapshot::FileFilter::All, earlyCap);
    }
    if (hotSwap_ && samples && projectLibrary_) {
        // A recorded take and its neighbours may be known only to Current Project.
        std::vector<const LibraryFile *> takes;
        projectLibrary_->appendSamples(query, nullptr, takes, earlyCap);
        std::unordered_set<std::filesystem::path, LibraryPathHash> extra;
        for (const auto *take : takes) extra.insert(take->path);
        for (const auto *file : shown_) {
            if (extra.empty()) break;
            extra.erase(file->path);
        }
        for (const auto *take : takes)
            if (extra.erase(take->path) != 0) shown_.push_back(take);
    }
    if (library_ && (sounds || chosen.glyph == Drums)) {
        std::vector<const LibraryFile *> files;
        library_->appendSamples(query, nullptr, files);
        for (const auto *file : files) {
            const auto matches = [sounds](const std::string &tag) {
                return sounds ? browser_tags::soundTags.contains(tag) : tag == "Drums";
            };
            if (file->volumeId != kStarterDrumsVolumeId && std::ranges::any_of(file->tags, matches))
                shown_.push_back(file);
        }
    }
    if (library_ && chosen.glyph == Drums) {
        static const std::string drumVolume{kStarterDrumsVolumeId};
        library_->appendSamples(query, &drumVolume, shown_);
    }
    std::unordered_set<const preset::Entry *> unusedPresets(hits.presets.begin(), hits.presets.end());
    rows_.clear();
    rows_.reserve(shown_.size());
    if (showPlugins && pluginScan_.phase == PluginScan::Phase::Scanning)
        rows_.push_back({nullptr, nullptr, juce::String::fromUTF8(pluginScanStatus(pluginScan_).c_str())});
    const auto appendFiles = [&] {
        const auto base = rows_.size();
        rows_.resize(base + shown_.size());
        for (std::size_t i = 0; i < shown_.size(); ++i)
            rows_[base + i].file = shown_[i];
    };
    if (browsePlace && library_) {
        const auto folders = library_->folders(chosen.place);
        if (!folders.empty())
            appendPlaceRows(folders, 0, 0, openFolders_[chosen.place]);
    } else if (hotSwap_ && samples && !hotSwap_->sample.path.empty() && query.empty()) {
        const auto &current = hotSwap_->sample;
        const auto folder = current.path.parent_path();
        if (std::ranges::none_of(shown_, [&](const auto *file) { return file->path == current.path; }))
            shown_.push_back(&current);
        const auto rest = std::stable_partition(shown_.begin(), shown_.end(), [&](const auto *file) {
            return file->path.parent_path() == folder;
        });
        Row group{nullptr, nullptr, nativeFilePath(folder.filename())};
        group.group = "swap:sample";
        group.folderOpen = openGroups_.contains(group.group);
        rows_.push_back(group);
        if (group.folderOpen)
            for (auto it = shown_.begin(); it != rest; ++it)
                rows_.push_back({*it, nullptr, {}, nullptr, 1});
        for (auto it = rest; it != shown_.end(); ++it) rows_.push_back({*it, nullptr, {}});
        if (!group.folderOpen) shown_.erase(shown_.begin(), rest);
    } else if (chosen.glyph != All) {
        appendFiles();
    }
    // Audio Effects in Live's folders (manual 4.10), Pd Devices ADI's own, from the catalogue.
    const auto visiblePresets = [&](std::string_view format, std::string_view uid,
                                    std::optional<std::int64_t> shellId, bool entireDevice) {
        std::vector<const preset::Entry *> out;
        if (!devicePresets_.empty()) {
            const auto found = devicePresets_.find(preset::deviceKey({std::string(format), std::string(uid), shellId}));
            if (found != devicePresets_.end())
                for (const auto &entry : found->second)
                    if (entireDevice || (all ? unusedPresets.contains(&entry) : query.matches(entry.name)))
                        out.push_back(&entry);
        }
        return out;
    };
    const auto addPresets = [&](const std::vector<const preset::Entry *> &presets, int depth) {
        if (presets.empty()) return;
        auto &parent = rows_.back();
        const auto key = "device:" + presets.front()->deviceKey;
        parent.group = key;
        parent.folderOpen = !closedDevices_.contains(key);
        const bool expanded = parent.folderOpen;
        for (const auto *entry : presets) {
            unusedPresets.erase(entry);
            if (expanded) rows_.push_back({nullptr, nullptr, {}, nullptr, depth, entry});
        }
    };
    const auto addBuiltin = [&](const BuiltinInfo &d, int depth, const char *heading = nullptr) {
        const auto role = d.instrument ? Role::Instrument : d.category == "MIDI Effects" ? Role::MidiEffect : Role::AudioEffect;
        if ((swappingDevices && (!d.rackKind.empty() || !d.available || swapRole != role)) ||
            !rackPlays(d, drumRackAvailable_))
            return false;
        const bool ownMatch = all ? std::ranges::binary_search(hits.builtins, &d) : query.matches(d.name);
        const auto presets = visiblePresets("internal", d.uid, std::nullopt, ownMatch);
        if (!ownMatch && presets.empty())
            return false;
        if (heading != nullptr)
            rows_.push_back({nullptr, nullptr, heading});
        rows_.push_back({nullptr, &d, {}, nullptr, depth});
        addPresets(presets, depth + 1);
        return true;
    };
    // SC-147: with no search, Audio Effects' and Plug-Ins' headings are folders that open and close,
    // closed until opened, as Live's. A typed search shows what it finds under fixed headings, as a
    // Place's search is flat (SC-126); All and Hot-Swap keep their fixed headings.
    const bool foldGroups = !hotSwap_ && query.empty() && (chosen.glyph == AudioFx || chosen.glyph == PlugIns);
    const auto addGroup = [&](juce::String name, std::string key, int depth) {
        if (!foldGroups) {
            rows_.push_back({nullptr, nullptr, std::move(name), nullptr, depth});
            return true;
        }
        const bool open = openGroups_.contains(key);
        Row row{nullptr, nullptr, std::move(name), nullptr, depth};
        row.folderOpen = open;
        row.group = std::move(key);
        rows_.push_back(std::move(row));
        return open;
    };
    if (swappingDevices || all || chosen.glyph == AudioFx) {
        for (const char *folder : {"EQ & Filters", "Delay & Loop", "Dynamics", "Drive & Color", "Pitch & Modulation",
                                   "Reverb & Resonance", "Utilities"}) {
            std::vector<const BuiltinInfo *> in;
            for (const auto &d : browserCatalog())
                if (d.category == "Audio Effects" && d.group == folder)
                    in.push_back(&d);
            std::sort(in.begin(), in.end(), [](const BuiltinInfo *a, const BuiltinInfo *b) { return a->name < b->name; });
            if (foldGroups) {
                if (!in.empty() && addGroup(folder, std::string("effects:") + folder, 0))
                    for (const auto *d : in)
                        addBuiltin(*d, 1);
                continue;
            }
            const char *heading = folder;
            for (const auto *d : in)
                if (addBuiltin(*d, 1, heading))
                    heading = nullptr;
        }
    }
    for (const auto &[glyph, category] : {std::pair{Instruments, "Instruments"}, std::pair{MidiFx, "MIDI Effects"}}) {
        if (!swappingDevices && !all && chosen.glyph != glyph) continue;
        std::vector<const BuiltinInfo *> in;
        for (const auto &d : browserCatalog())
            if (d.category == category)
                in.push_back(&d);
        std::sort(in.begin(), in.end(), [](const BuiltinInfo *a, const BuiltinInfo *b) { return a->name < b->name; });
        for (const auto *d : in)
            addBuiltin(*d, 0);
    }
    if (!hotSwap_ && chosen.glyph == Drums)
        for (const auto &d : browserCatalog())
            if (d.rackKind == "drum")
                addBuiltin(d, 0);
    if (swappingDevices || all || chosen.glyph == Pd) {
        for (const auto &d : browserCatalog())
            if (d.category == "ADI")
                addBuiltin(d, 0);
    }
    if (showPlugins) {
        // Live's Plug-Ins: a folder per format, in it a folder per vendor, in that its plug-ins by name.
        std::string format;
        bool formatOpen = true, vendorOpen = true;
        for (const auto &group : pluginGroups(pluginScan_.listing, {})) {
            bool showVendor = true;
            for (const auto *p : group.entries) {
                if (swappingDevices) {
                    using K = PluginEntry::Kind;
                    if (!((p->kind == K::Instrument && swapRole == Role::Instrument) ||
                          (p->kind == K::MidiEffect && swapRole == Role::MidiEffect) ||
                          (p->kind == K::Effect && swapRole == Role::AudioEffect)))
                        continue;
                }
                const bool ownMatch = all ? std::ranges::binary_search(hits.plugins, p)
                                          : query.matches(p->name, p->vendor);
                const auto presets = visiblePresets(p->format, p->uid, p->shellId, ownMatch);
                if (!ownMatch && presets.empty())
                    continue;
                if (showVendor) {
                    if (group.format != format) {
                        format = group.format;
                        formatOpen = addGroup(juce::String(formatFolder(format)), "format:" + format, 0);
                    }
                    vendorOpen = formatOpen && addGroup(juce::String::fromUTF8(group.vendor.c_str()),
                                                        "vendor:" + format + '\n' + group.vendor, 1);
                    showVendor = false;
                }
                if (!vendorOpen)
                    continue;
                rows_.push_back({nullptr, nullptr, {}, p, 2});
                addPresets(presets, 3);
            }
        }
        for (const auto &failure : pluginScan_.listing.scanFailures) {
            const auto path = juce::String::fromUTF8(failure.path.c_str());
            const auto name = path.substring(path.lastIndexOfAnyOf("/\\") + 1);
            if (!query.matches(name.toStdString()))
                continue;
            const auto heading = (failure.state == scan::State::Quarantined ? "Blocked: "
                                 : failure.state == scan::State::UnreadablePath ? "Skipped: " : "Scan failed: ") + name;
            const auto reason = juce::String::fromUTF8(failure.error.c_str());
            const auto tooltip = reason.isEmpty() ? path : path + "\n" + reason;
            rows_.push_back({nullptr, nullptr, heading, nullptr, 0, nullptr, tooltip});
        }
    }
    for (const auto *entry : hits.presets)
        if (unusedPresets.contains(entry))
            rows_.push_back({nullptr, nullptr, {}, nullptr, 0, entry});
    if (chosen.glyph == All) {
        if (root_.grooves.available)
            appendGrooves();
        appendFiles();
    }
    if (hotSwap_ && rows_.empty())
        rows_.push_back({nullptr, nullptr, samples ? "No matching samples" : "No matching devices or presets"});
}
void BrowserPanel::noteEmptySearch() {
    // SC-146: a typed search that finds nothing says so in the list, as Hot-Swap's does. An empty
    // label with no search keeps its Status Bar line, said when the label is chosen.
    if (hotSwap_ || !rows_.empty() || selected_ < 0 || LibraryQuery{search.getText().toStdString()}.empty())
        return;
    const auto &chosen = sidebar_[static_cast<std::size_t>(selected_)];
    const bool library = chosen.samples || chosen.glyph == Templates || chosen.glyph == All || chosen.glyph == User ||
                         chosen.glyph == Drums || chosen.glyph == Clips || !chosen.place.empty();
    rows_.push_back({nullptr, nullptr, !ready_ && library ? juce::String(kNoMatchesWhileIndexing)
                                                          : kNoMatchesIn + chosen.name});
}
namespace {
int compareUtf8NamesIgnoreCase(std::string_view a, std::string_view b) {
    const auto n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const auto ca = static_cast<unsigned char>(a[i]);
        const auto cb = static_cast<unsigned char>(b[i]);
        if (ca >= 0x80U || cb >= 0x80U) {
            return juce::String::fromUTF8(a.data(), static_cast<int>(a.size()))
                .compareIgnoreCase(juce::String::fromUTF8(b.data(), static_cast<int>(b.size())));
        }
        const auto la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + ('a' - 'A')) : ca;
        const auto lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + ('a' - 'A')) : cb;
        if (la != lb)
            return la < lb ? -1 : 1;
    }
    return a.size() < b.size() ? -1 : (a.size() > b.size() ? 1 : 0);
}
} // namespace
void BrowserPanel::sortRows(std::size_t flatCap) {
    if (!sortAscending_ || hotSwap_ || rows_.size() < 2)
        return;
    const auto count = rows_.size();
    const bool scanNotice = !favoritesShown() && pluginsShown() && pluginScan_.phase == PluginScan::Phase::Scanning;
    const std::size_t start = scanNotice ? 1U : 0U;
    bool flatFilesOnly = count > start;
    for (std::size_t i = start; i < count; ++i) {
        const auto &row = rows_[i];
        if (row.depth != 0 || row.file == nullptr || row.folder != nullptr || row.sourceTrack != 0 ||
            !row.heading.isEmpty() || row.savedPreset != nullptr || row.device != nullptr ||
            row.plugin != nullptr || row.grooveId != 0) {
            flatFilesOnly = false;
            break;
        }
    }
    if (flatFilesOnly && sortColumn_ != Column::Kind) {
        const bool up = *sortAscending_;
        const std::size_t flatCount = count - start;
        const auto byNameAsc = [&](const LibraryFile *a, const LibraryFile *b) {
            return compareUtf8NamesIgnoreCase(a->name, b->name);
        };
        if (sortColumn_ == Column::Name && library_ && library_->hasFastNameRanks()) {
            const std::uint32_t maxRank = library_->maxNameRank();
            std::vector<std::pair<std::uint32_t, const LibraryFile *>> keyed;
            keyed.reserve(flatCount);
            bool allRanked = true;
            for (std::size_t i = 0; i < flatCount; ++i) {
                const auto *file = rows_[start + i].file;
                const auto rank = library_->nameRankOf(file);
                if (rank == UINT32_MAX) {
                    allRanked = false;
                    break;
                }
                keyed.emplace_back(up ? rank : (maxRank - rank), file);
            }
            if (allRanked) {
                // Stable 2-pass 16-bit radix sort on dense rank keys: O(N) regardless of input order.
                const std::size_t highBuckets = static_cast<std::size_t>(maxRank >> 16U) + 1U;
                std::vector<std::pair<std::uint32_t, const LibraryFile *>> scratch(flatCount);
                std::vector<std::uint32_t> counts(65536U, 0);
                for (const auto &[k, f] : keyed) {
                    (void)f;
                    ++counts[k & 0xFFFFU];
                }
                std::uint32_t sum = 0;
                for (auto &c : counts) {
                    const auto prev = c;
                    c = sum;
                    sum += prev;
                }
                for (const auto &entry : keyed)
                    scratch[counts[entry.first & 0xFFFFU]++] = entry;
                if (highBuckets > 1U) {
                    std::vector<std::uint32_t> hiCounts(highBuckets, 0);
                    for (const auto &[k, f] : scratch) {
                        (void)f;
                        ++hiCounts[k >> 16U];
                    }
                    std::uint32_t hiSum = 0;
                    for (auto &c : hiCounts) {
                        const auto prev = c;
                        c = hiSum;
                        hiSum += prev;
                    }
                    for (const auto &entry : scratch)
                        keyed[hiCounts[entry.first >> 16U]++] = entry;
                } else {
                    keyed.swap(scratch);
                }
                const std::size_t keep = (flatCap > 0 && flatCount > flatCap) ? flatCap : flatCount;
                rows_.resize(start + keep);
                shown_.resize(keep);
                for (std::size_t i = 0; i < keep; ++i) {
                    const auto *file = keyed[i].second;
                    rows_[start + i].file = file;
                    shown_[i] = file;
                }
                return;
            }
        }
        std::vector<const LibraryFile *> files(flatCount);
        std::vector<std::uint32_t> order(flatCount);
        for (std::size_t i = 0; i < flatCount; ++i) {
            files[i] = rows_[start + i].file;
            order[i] = static_cast<std::uint32_t>(i);
        }
        const auto beforeFlat = [&](std::uint32_t a, std::uint32_t b) {
            const auto *fa = files[a];
            const auto *fb = files[b];
            const auto tieName = [&] {
                const int cmp = byNameAsc(fa, fb);
                if (cmp != 0)
                    return sortColumn_ == Column::Name && !up ? cmp > 0 : cmp < 0;
                return a < b;
            };
            if (sortColumn_ == Column::DateModified) {
                const bool ha = fa->modifiedNs != 0, hb = fb->modifiedNs != 0;
                if (ha != hb)
                    return !ha;
                if (!ha || fa->modifiedNs == fb->modifiedNs)
                    return tieName();
                return up ? fa->modifiedNs < fb->modifiedNs : fa->modifiedNs > fb->modifiedNs;
            }
            if (sortColumn_ == Column::Size) {
                const bool ha = fa->size != 0, hb = fb->size != 0;
                if (ha != hb)
                    return !ha;
                if (!ha || fa->size == fb->size)
                    return tieName();
                return up ? fa->size < fb->size : fa->size > fb->size;
            }
            return tieName();
        };
        const std::size_t keep = (flatCap > 0 && flatCount > flatCap) ? flatCap : flatCount;
        if (keep < flatCount) {
            std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(keep), order.end(), beforeFlat);
            order.resize(keep);
        } else {
            std::sort(order.begin(), order.end(), beforeFlat);
        }
        rows_.resize(start + keep);
        shown_.resize(keep);
        for (std::size_t i = 0; i < keep; ++i) {
            const auto *file = files[order[i]];
            rows_[start + i].file = file;
            shown_[i] = file;
        }
        return;
    }
    std::vector<std::size_t> ends(count);
    std::vector<juce::String> names, kinds;
    names.reserve(rows_.size());
    for (const auto &row : rows_)
        names.push_back(rowName(row));
    std::vector<std::optional<std::int64_t>> dates;
    std::vector<std::optional<std::uintmax_t>> sizes;
    for (const auto &row : rows_) {
        if (sortColumn_ == Column::Kind)
            kinds.push_back(columnText(row, Column::Kind));
        else if (sortColumn_ == Column::DateModified)
            dates.push_back(row.file && row.file->modifiedNs != 0 ? std::optional<std::int64_t>(row.file->modifiedNs)
                                                                  : std::nullopt);
        else if (sortColumn_ == Column::Size)
            sizes.push_back(row.file && row.file->size != 0 ? std::optional<std::uintmax_t>(row.file->size)
                                                            : std::nullopt);
    }
    // SC-138: by the chosen column, then by name. A row with nothing in that column (a folder's size,
    // a device's date) comes first in name order, whichever way the column runs.
    const auto before = [&](std::size_t a, std::size_t b) {
        const bool up = *sortAscending_;
        const auto byName = [&] {
            const auto order = names[a].compareIgnoreCase(names[b]);
            return sortColumn_ == Column::Name && !up ? order > 0 : order < 0;
        };
        const auto byValue = [&](const auto &values) {
            const auto &x = values[a];
            const auto &y = values[b];
            if (x.has_value() != y.has_value())
                return !x.has_value();
            if (!x || *x == *y)
                return byName();
            return up ? *x < *y : *x > *y;
        };
        switch (sortColumn_) {
        case Column::DateModified:
            return byValue(dates);
        case Column::Size:
            return byValue(sizes);
        case Column::Kind:
            if (kinds[a].isEmpty() != kinds[b].isEmpty())
                return kinds[a].isEmpty();
            if (const auto order = kinds[a].compareIgnoreCase(kinds[b]); order != 0)
                return up ? order < 0 : order > 0;
            return byName();
        case Column::Name:
            break;
        }
        return byName();
    };
    // Each contiguous branch includes its more deeply indented descendants.
    for (auto index = count; index > 0;) {
        --index;
        auto end = index + 1;
        while (end < count && rows_[end].depth > rows_[index].depth)
            end = ends[end];
        ends[index] = end;
    }
    auto original = std::move(rows_);
    rows_.clear();
    rows_.reserve(original.size());
    shown_.clear();
    const auto append = [&](std::size_t index) {
        if (const auto *file = original[index].file)
            shown_.push_back(file);
        rows_.push_back(std::move(original[index]));
    };
    const auto appendSorted = [&](auto &&self, std::size_t first, std::size_t end) -> void {
        std::vector<std::size_t> siblings;
        for (auto index = first; index < end; index = ends[index])
            siblings.push_back(index);
        std::stable_sort(siblings.begin(), siblings.end(), before);
        for (const auto index : siblings) {
            append(index);
            if (index + 1 < ends[index])
                self(self, index + 1, ends[index]);
        }
    };
    // Favorites has no scan progress row, even when it includes plug-ins.
    if (scanNotice)
        append(0);
    appendSorted(appendSorted, scanNotice ? 1u : 0u, count);
}
bool BrowserPanel::columnShown(Column column) const noexcept {
    return columnsShown_[static_cast<std::size_t>(column)];
}
void BrowserPanel::showColumn(Column column, bool shown) {
    if (column == Column::Name || columnShown(column) == shown)
        return;
    columnsShown_[static_cast<std::size_t>(column)] = shown;
    // A hidden column sorts nothing: the list returns to its order by name.
    if (!shown && sortColumn_ == column) {
        sortColumn_ = Column::Name;
        sortAscending_.reset();
        refill(-1, true);
    }
    keepColumns();
    list.repaint();
    repaint(nameHeaderArea());
}
void BrowserPanel::setShowExtensions(bool shown) {
    if (std::exchange(showExtensions_, shown) == shown)
        return;
    keepColumns();
    list.repaint();
}
void BrowserPanel::keepColumns() {
    if (!labelSettings_)
        return;
    std::string columns;
    for (std::size_t c = 1; c < kColumnNames.size(); ++c)
        if (columnsShown_[c])
            columns += (columns.empty() ? "" : ",") + std::string(kColumnNames[c].key);
    std::string why;
    const auto keptColumns = labelSettings_->get(settings::kBrowserColumnsKey);
    const auto keptExtensions = labelSettings_->get(settings::kBrowserShowExtensionsKey);
    const bool same = keptColumns.is_string() && keptColumns.get_ref<const std::string &>() == columns &&
                      keptExtensions.is_boolean() && keptExtensions.get<bool>() == showExtensions_;
    if (!same && (!labelSettings_->set(settings::kBrowserColumnsKey, columns, {}, why) ||
                  !labelSettings_->set(settings::kBrowserShowExtensionsKey, showExtensions_, {}, why) ||
                  !labelSettings_->save(why)))
        root_.say(std::move(why));
}
std::array<juce::Range<int>, BrowserPanel::kColumnCount> BrowserPanel::columnSpans(int width) const {
    std::array<juce::Range<int>, kColumnCount> spans{};
    auto drawn = columnsShown_;
    int extra = 0;
    for (std::size_t c = 1; c < kColumnNames.size(); ++c)
        if (drawn[c])
            extra += kColumnNames[c].width;
    // The last columns give way first, so Name keeps its least width.
    for (std::size_t c = kColumnNames.size() - 1; c >= 1 && width - extra < kNameColumnMinWidth; --c)
        if (drawn[c]) {
            drawn[c] = false;
            extra -= kColumnNames[c].width;
        }
    int x = std::max(0, width - extra);
    spans[0] = {0, x};
    for (std::size_t c = 1; c < kColumnNames.size(); ++c)
        if (drawn[c]) {
            spans[c] = {x, x + kColumnNames[c].width};
            x += kColumnNames[c].width;
        }
    return spans;
}
juce::Rectangle<int> BrowserPanel::columnHeaderArea(Column column) const {
    const auto header = nameHeaderArea();
    // The rows' width, so the header's columns stand over the rows' when the list has a scroll bar.
    const int rowWidth = list.getWidth() > 0 ? std::min(header.getWidth(), list.getVisibleRowWidth()) : header.getWidth();
    auto spans = columnSpans(rowWidth);
    // The last column drawn takes the header to its end.
    for (auto c = spans.size(); c-- > 0;)
        if (!spans[c].isEmpty()) {
            spans[c].setEnd(header.getWidth());
            break;
        }
    const auto span = spans[static_cast<std::size_t>(column)];
    if (span.isEmpty())
        return {};
    return {header.getX() + span.getStart(), header.getY(), span.getLength(), header.getHeight()};
}
juce::String BrowserPanel::columnText(const Row &row, Column column) const {
    const auto *file = row.file;
    if (row.sourceTrack)
        return column == Column::Name ? row.trackName : column == Column::Kind ? "Track" : juce::String{};
    switch (column) {
    case Column::Name: {
        if (!file)
            return rowName(row);
        auto name = juce::String::fromUTF8(file->name.c_str());
        // A name that is all extension (".wav") keeps it.
        if (const int dot = name.lastIndexOfChar('.'); !showExtensions_ && dot > 0)
            name = isLibraryClip(*file) && dot > 5 ? name.substring(0, dot - 5) : name.substring(0, dot);
        return name;
    }
    case Column::DateModified:
        if (!file || file->modifiedNs == 0)
            return {};
        return juce::Time(static_cast<juce::int64>(file->modifiedNs / 1000000)).formatted(kDateFormat);
    case Column::Size:
        if (!file || file->size == 0)
            return {};
        return juce::File::descriptionOfSizeInBytes(static_cast<juce::int64>(file->size));
    case Column::Kind:
        if (row.folder)
            return kKindFolder;
        if (!file)
            return {};
        if (file->kind == LibraryFile::Kind::Tuning)
            return "Tuning";
        if (file->kind == LibraryFile::Kind::Groove)
            return "Groove";
        if (file->kind == LibraryFile::Kind::Midi)
            return kKindMidi;
        if (file->kind == LibraryFile::Kind::Project)
            return isLibraryClip(*file) ? "Clip" : kKindProject;
        return juce::String::fromUTF8(media::pathUtf8(file->path.extension()).c_str()).substring(1).toUpperCase();
    }
    return {};
}
void BrowserPanel::headerClick(const juce::MouseEvent &e) {
    if (e.mods.isPopupMenu()) {
        // Live's header menu: the columns to show beside Name, and the file extensions.
        juce::PopupMenu menu;
        const SafePointer<BrowserPanel> safe(this);
        menu.addItem(kColumnNames[0].title, false, true, [] {});
        for (std::size_t c = 1; c < kColumnNames.size(); ++c) {
            const auto column = static_cast<Column>(c);
            menu.addItem(kColumnNames[c].title, true, columnShown(column), [safe, column] {
                if (safe)
                    safe->showColumn(column, !safe->columnShown(column));
            });
        }
        menu.addSeparator();
        menu.addItem("Show File Extensions", true, showExtensions_, [safe] {
            if (safe)
                safe->setShowExtensions(!safe->showExtensions());
        });
        presentContextMenu(std::move(menu), e.getScreenPosition());
        return;
    }
    for (std::size_t c = 0; c < kColumnNames.size(); ++c) {
        const auto column = static_cast<Column>(c);
        if (!columnHeaderArea(column).contains(e.getPosition()))
            continue;
        // The same column turns round; another starts from its lowest (Name's first click turns the
        // order by name round, as before).
        sortAscending_ = column == sortColumn_ ? !sortAscending_.value_or(true) : true;
        sortColumn_ = column;
        refill(-1, true);
        repaint(nameHeaderArea());
        return;
    }
}
int BrowserPanel::getNumRows() { return static_cast<int>(rows_.size()); }
juce::String BrowserPanel::getNameForRow(int row) {
    if (row >= 0 && row < getNumRows()) {
        const auto &item = rows_[static_cast<std::size_t>(row)];
        if (item.folds() && !item.project && !item.sourceTrack)
            return rowName(item) + (item.folderOpen ? ", expanded" : ", collapsed");
        return rowName(item);
    }
    return juce::ListBoxModel::getNameForRow(row);
}
juce::String BrowserPanel::getTooltipForRow(int row) {
    if (row < 0 || row >= getNumRows())
        return {};
    const auto &item = rows_[static_cast<std::size_t>(row)];
    if (item.file != nullptr)
        return juce::String::fromUTF8(media::pathUtf8(item.file->path).c_str());
    return item.tooltip;
}
void BrowserPanel::paintListBoxItem(int row, juce::Graphics &g, int rowWidth, int height, bool selected) {
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return;
    const auto &r = rows_[static_cast<std::size_t>(row)];
    if (selected && r.selectable())
        g.fillAll(look::selection);
    // A heading or a notice keeps the whole row; an entry keeps its name inside the Name column and
    // shows the other columns beside it (SC-138).
    if (r.grooveId) {
        icon(g, Grooves, {6.f, (static_cast<float>(height) - 13.f) / 2.f, 13.f, 13.f});
        g.setColour(look::text);
        g.setFont(look::font(look::fontHeading));
        g.drawText(r.heading, 24, 0, rowWidth - 28, height, juce::Justification::centredLeft, true);
        return;
    }
    if (r.heading.isNotEmpty() && !r.folds()) {
        g.setColour(r.tooltip.isEmpty() ? look::textDim : look::error);
        g.setFont(look::font(look::fontField, true));
        const int in = 6 + 12 * r.depth;
        g.drawText(r.heading, in, 0, rowWidth - in - 4, height, juce::Justification::centredLeft, true);
        return;
    }
    const auto spans = columnSpans(rowWidth);
    const int width = spans[0].getEnd();
    g.setFont(look::font(look::fontField));
    for (std::size_t c = 1; c < spans.size(); ++c) {
        if (spans[c].isEmpty())
            continue;
        g.setColour(look::textDim);
        g.drawText(columnText(r, static_cast<Column>(c)), spans[c].getStart() + kColumnTextInset, 0,
                   spans[c].getLength() - 2 * kColumnTextInset, height,
                   c == static_cast<std::size_t>(Column::Size) ? juce::Justification::centredRight
                                                               : juce::Justification::centredLeft,
                   true);
    }
    if (r.folds()) {
        const int in = kFolderIndent * r.depth;
        const float x = 8.f + static_cast<float>(in), y = static_cast<float>(height) / 2.f;
        juce::Path chevron;
        if (r.folderOpen)
            chevron.addTriangle(x, y - 2.f, x + 8.f, y - 2.f, x + 4.f, y + 3.f);
        else
            chevron.addTriangle(x + 2.f, y - 4.f, x + 2.f, y + 4.f, x + 7.f, y);
        g.setColour(look::text);
        g.fillPath(chevron);
        g.setFont(look::font(look::fontHeading));
        g.drawText(columnText(r, Column::Name), 24 + in, 0, width - 28 - in, height, juce::Justification::centredLeft, true);
        return;
    }
    if (r.savedPreset != nullptr) {
        const int in = 12 * r.depth;
        icon(g, Templates, {6.f + static_cast<float>(in), (static_cast<float>(height) - 13.f) / 2.f, 13.f, 13.f});
        const bool canLoad = hotSwap_ ? bool(swapChoice) : bool(loadDevicePreset);
        g.setColour(canLoad ? look::text : look::textDim);
        g.setFont(look::font(look::fontHeading));
        g.drawText(juce::String::fromUTF8(r.savedPreset->name.c_str()), 24 + in, 0, width - 28 - in, height,
                   juce::Justification::centredLeft, true);
        return;
    }
    if (r.plugin != nullptr) {
        // A plug-in, under its vendor: its kind's icon (a VST3's is not known yet: the plug-in icon), its
        // name dimmed where nothing can load it (outside the application).
        const int in = 12 * r.depth;
        using K = PluginEntry::Kind;
        const auto kind = r.plugin->kind;
        icon(g, kind == K::Instrument ? Instruments : kind == K::Effect ? AudioFx : kind == K::MidiEffect ? MidiFx : PlugIns,
             juce::Rectangle<float>(6.f + static_cast<float>(in), (static_cast<float>(height) - 13.f) / 2.f, 13.f, 13.f));
        const bool canLoad = hotSwap_ ? bool(swapChoice) : bool(root_.loadPlugin);
        g.setColour(canLoad ? look::text : look::textDim);
        g.setFont(look::font(look::fontHeading));
        const auto marks = favoriteMarks(r);
        g.drawText(juce::String::fromUTF8(r.plugin->name.c_str()), 24 + in, 0,
                   std::max(0, width - 28 - in - favoriteMarkWidth(marks)), height,
                   juce::Justification::centredLeft, true);
        paintFavoriteMarks(g, marks, width, height);
        return;
    }
    const bool device = r.device != nullptr;
    const int indent = kFolderIndent * r.depth;
    int glyph = Samples;
    if (device)
        glyph = r.device->category == "Instruments" ? Instruments :
                r.device->category == "MIDI Effects" ? MidiFx : AudioFx;
    else if (r.file->kind == LibraryFile::Kind::Project)
        glyph = isLibraryClip(*r.file) ? Clips : Project;
    else if (r.file->kind == LibraryFile::Kind::Tuning)
        glyph = Tunings;
    else if (r.file->kind == LibraryFile::Kind::Midi)
        glyph = Sounds;
    else if (r.file->kind == LibraryFile::Kind::Groove)
        glyph = Grooves;
    icon(g, glyph,
         juce::Rectangle<float>(6.f + static_cast<float>(indent), (static_cast<float>(height) - 13.f) / 2.f, 13.f, 13.f));
    // An entry this build cannot load is dimmed (its reason is said when it is chosen).
    g.setColour(device && !unavailable(*r.device).empty() ? look::textDim : look::text);
    g.setFont(look::font(look::fontHeading));
    const auto name = device ? juce::String(std::string(r.device->name)) : columnText(r, Column::Name);
    const auto marks = favoriteMarks(r);
    g.drawText(name, 24 + indent, 0, std::max(0, width - 28 - indent - favoriteMarkWidth(marks)), height,
               juce::Justification::centredLeft, true);
    paintFavoriteMarks(g, marks, width, height);
}
juce::var BrowserPanel::getDragSourceDescription(const juce::SparseSet<int> &rows) {
    if (hotSwap_)
        return {};
    std::vector<const LibraryFile *> files;
    for (int i = 0; i < rows.size(); ++i)
        if (const int r = rows[i]; r >= 0 && r < static_cast<int>(rows_.size())) {
            const auto &row = rows_[static_cast<std::size_t>(r)];
            if (row.grooveId) return grooveDescription(row.grooveId);
            if (rows.size() == 1 && root_.grooves.available && row.file && row.file->kind == LibraryFile::Kind::Groove) {
                juce::Array<juce::var> payload;
                payload.add("adi-groove-file");
                payload.add(nativeFilePath(row.file->path));
                return juce::var(std::move(payload));
            }
            if (rows.size() == 1 && (row.project || row.sourceTrack))
                return juce::var(juce::Array<juce::var>{"adi-project", nativeFilePath(row.file->path),
                                                       static_cast<juce::int64>(row.sourceTrack)});
            if (row.savedPreset != nullptr)
                return {};
            // Carry the catalogue identity. A scan may replace the rows while the drag is running.
            if (row.plugin != nullptr) {
                if (!root_.loadPlugin)
                    return {};
                return juce::var(juce::Array<juce::var>{"adi-plugin", juce::String(row.plugin->format),
                                                       juce::String(row.plugin->uid)});
            }
            // A device drags alone, the first one chosen; one this build cannot load drags nothing.
            if (row.device != nullptr)
                return unavailable(*row.device).empty() ? juce::var(deviceDescription(*row.device)) : juce::var();
            if (row.file != nullptr)
                files.push_back(row.file);
        }
    const auto description = dragDescription(files);
    return description.isEmpty() ? juce::var{} : juce::var(description);
}
std::string BrowserPanel::unavailable(const BuiltinInfo &d) {
    if (d.available)
        return {};
    return std::string(d.name) + " runs on ADI's Pd devices, which this build leaves out.";
}
juce::String BrowserPanel::deviceDescription(const BuiltinInfo &d) {
    return "adi-device:" + juce::String(std::string(d.uid));
}
std::string BrowserPanel::droppedDevice(const juce::var &description) {
    if (!description.isString())
        return {};
    const auto text = description.toString();
    if (!text.startsWith("adi-device:"))
        return {};
    const auto uid = text.fromFirstOccurrenceOf("adi-device:", false, false).toStdString();
    return uid == kDrumRackUid || findBrowserDevice(uid) != nullptr ? uid : std::string();
}
const PluginEntry *BrowserPanel::draggedPlugin(const juce::DragAndDropTarget::SourceDetails &details) const {
    const auto *parts = details.description.getArray();
    if (details.sourceComponent.get() != &list || parts == nullptr || parts->size() != 3 ||
        !(*parts)[0].isString() || (*parts)[0].toString() != "adi-plugin" ||
        !(*parts)[1].isString() || !(*parts)[2].isString())
        return nullptr;
    const auto format = (*parts)[1].toString().toStdString();
    const auto uid = (*parts)[2].toString().toStdString();
    const auto &entries = pluginScan_.listing.plugins;
    const auto found = std::find_if(entries.begin(), entries.end(), [&](const PluginEntry &entry) {
        return entry.format == format && entry.uid == uid;
    });
    return found != entries.end() ? &*found : nullptr;
}
bool BrowserPanel::acceptsDeviceDrop(const juce::DragAndDropTarget::SourceDetails &details) const {
    return !droppedDevice(details.description).empty() || (root_.loadPlugin && draggedPlugin(details) != nullptr);
}
bool BrowserPanel::dropOnDrum(const juce::DragAndDropTarget::SourceDetails &details, const DrumTarget &target) {
    if (!root_.loadDrumDevice) return false;
    rows::PluginRef ref;
    if (const auto *builtin = findBuiltin(droppedDevice(details.description))) {
        ref.format = "internal";
        ref.uid = builtin->uid;
        ref.name = builtin->name;
    } else if (const auto *plugin = draggedPlugin(details)) {
        ref = pluginReference(*plugin, !target.returnChain);
    } else {
        return false;
    }
    return root_.loadDeviceWithStatus(ref.name, [&] { return root_.loadDrumDevice(target,ref); });
}
bool BrowserPanel::loadDroppedDevice(const juce::DragAndDropTarget::SourceDetails &details, std::int64_t track,
                                    std::optional<std::int64_t> before) {
    if (const auto uid = droppedDevice(details.description); !uid.empty())
        return root_.insertDevice(uid, track, before);
    if (const auto *plugin = draggedPlugin(details))
        return loadPluginEntry(*plugin, {track, before});
    return false;
}
std::string BrowserPanel::pluginWaits(const PluginEntry &p) {
    return "Loading " + p.name + " needs the application's plug-in host.";
}
bool BrowserPanel::pluginsShown() const {
    if (selected_ < 0 || selected_ >= static_cast<int>(sidebar_.size()))
        return false;
    const auto glyph = sidebar_[static_cast<std::size_t>(selected_)].glyph;
    const auto firstPlugin = favoriteMarks_.lower_bound("plugin:");
    return glyph == PlugIns || glyph == All ||
           (glyph == Favorite && firstPlugin != favoriteMarks_.end() && firstPlugin->first.starts_with("plugin:"));
}
void BrowserPanel::startSearchPluginScan() {
    const bool sounds = selected_ >= 0 && sidebar_[static_cast<std::size_t>(selected_)].glyph == Sounds;
    if (!hotSwap_ && scanPlugins && pluginScan_.phase == PluginScan::Phase::NotStarted &&
        (pluginsShown() || (sounds && !devicePresets_.empty())))
        scanPlugins();
}
void BrowserPanel::setPluginScan(const PluginScan &scan) {
    const bool began = scan.phase == PluginScan::Phase::Scanning && pluginScan_.phase != PluginScan::Phase::Scanning;
    const bool ended = scan.phase == PluginScan::Phase::Done && pluginScan_.phase == PluginScan::Phase::Scanning;
    // A count during a job, with the same list: only the list's first line changes, so the rows, the
    // selection and the scroll stay as they are.
    const bool countOnly = !began && !ended && scan.phase == PluginScan::Phase::Scanning &&
                           pluginScan_.phase == PluginScan::Phase::Scanning && scan.listed == pluginScan_.listed;
    if (countOnly) {
        pluginScan_.candidates = scan.candidates;
        pluginScan_.completed = scan.completed;
        pluginScan_.format = scan.format;
        pluginScan_.current = scan.current;
    } else {
        pluginScan_ = scan;
    }
    if (!hotSwap_ && selected_ >= 0 && sidebar_[static_cast<std::size_t>(selected_)].glyph == Sounds) {
        if (!countOnly)
            refill(-1, true);
        return;
    }
    if (!(hotSwap_ ? !hotSwap_->samples : pluginsShown()))
        return;
    if (countOnly) {
        if (!favoritesShown() && !rows_.empty() && rows_.front().plugin == nullptr && rows_.front().device == nullptr) {
            rows_.front().heading = juce::String::fromUTF8(pluginScanStatus(pluginScan_).c_str());
            list.repaint();
        }
        return;
    }
    refill();
    // The Status Bar says the scan's start and its end while Plug-Ins shows; a count arriving between
    // them only redraws the list's line.
    if (!hotSwap_ && (began || ended))
        root_.say(pluginScanStatusLine(pluginScan_));
}
bool BrowserPanel::loadPluginEntry(const PluginEntry &p, DeviceLoadTarget destination) {
    const auto track = destination.track;
    if (!root_.loadPlugin) {
        root_.say(pluginWaits(p));
        return false;
    }
    const auto current = root_.current();
    const auto *target = current ? current->findTrack(track) : nullptr;
    if (track != 0 && target == nullptr) {
        root_.say("Select a track to load " + p.name + " onto.");
        return false;
    }
    // N58: with the kind unknown, a MIDI track takes an instrument and an audio track takes an effect.
    // Copy the reference first: the load can refill the list this row points into.
    const bool midi = target && (target->kind == "midi" || target->kind == "instrument");
    const auto ref = pluginReference(p, midi);
    const bool guessed = p.kind == PluginEntry::Kind::Unknown;
    return root_.loadDeviceWithStatus(p.name, [&] { return root_.loadPlugin(ref, destination, guessed); });
}
bool BrowserPanel::loadHotSwap(const Row &row) {
    if (!row.heading.isEmpty())
        return false;
    if (!swapChoice) {
        root_.say("Hot-Swap needs the application.");
        return false;
    }
    // Replacing the device can refill the Browser. Pass an owning choice into the callback.
    using Kind = HotSwapChoice::Kind;
    if (row.device)
        return swapChoice({Kind::Builtin, std::string(row.device->uid), {}, {}});
    if (row.plugin)
        return swapChoice({Kind::Plugin, {}, *row.plugin, {}});
    if (row.savedPreset)
        return swapChoice({Kind::Preset, {}, {}, row.savedPreset->path});
    if (row.file && row.file->isSample())
        return swapChoice({Kind::Sample, {}, {}, row.file->path});
    return false;
}
void BrowserPanel::focusInsertedClip() {
    // SC-105: an import can finish after the user has moved on to another control.
    if (list.hasKeyboardFocus(true))
        focusIfShowing(root_.arrangement.canvas);
}
bool BrowserPanel::load(int row) {
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return false;
    const auto &entry = rows_[static_cast<std::size_t>(row)];
    if (entry.group == "swap:sample") return toggleFolder(row);
    if (hotSwap_)
        return loadHotSwap(entry);
    if (entry.grooveId) {
        if (root_.grooves.swapping()) return root_.grooves.swap(0,0);
        return root_.clipView.pickGroove(0, entry.grooveId);
    }
    if (entry.folds() && !entry.project && !entry.device && !entry.plugin)
        return toggleFolder(row);
    if (entry.sourceTrack) {
        openBrowserProject(entry.file->path, entry.sourceTrack);
        return true;
    }
    if (const auto *saved = entry.savedPreset) {
        if (!loadDevicePreset) {
            root_.say("Loading a device preset needs the application.");
            return false;
        }
        const auto path = saved->path;
        return loadDevicePreset(path);
    }
    auto track = root_.arrangement.geometry.selection.track;
    if (entry.file) {
        if (isLibraryClip(*entry.file))
            return dropLibraryFile({nativeFilePath(entry.file->path)}, track, root_.arrangement.geometry.selection.insert, true);
        if (entry.file->kind == LibraryFile::Kind::Tuning)
            return root_.loadBrowserTuning(entry.file->path);
        if (entry.file->kind == LibraryFile::Kind::Project) {
            // The application can replace the root while opening the file.
            auto open = entry.file->projectTemplate ? openTemplate : root_.openProjectFile;
            if (!open)
                return false;
            const juce::File file(nativeFilePath(entry.file->path));
            open(file);
            return true;
        }
        if (entry.file->kind == LibraryFile::Kind::Groove) {
            if (!root_.grooves.available) {
                root_.say("This project version cannot store grooves.");
                return false;
            }
            try {
                const auto pattern = readGrooveFile(entry.file->path);
                const auto key = groove::read(root_.editStore().db()).nextId();
                return root_.submitEdit("groove.set", groove::edit(key, pattern), "Import Groove");
            } catch (const std::exception &error) {
                root_.say(error.what());
                return false;
            }
        }
        if (entry.file->kind == LibraryFile::Kind::Midi) {
            const auto path = media::pathUtf8(entry.file->path);
            const auto name = media::pathUtf8(entry.file->path.stem());
            const auto current = root_.current();
            const auto *target = current ? current->findTrack(track) : nullptr;
            return root_.dropMidiFiles({{path, name}}, target && isMidiTrack(*target) ? track : 0,
                                       root_.arrangement.geometry.selection.insert, false);
        }
        if (!entry.file->isSample())
            return false;
        const auto &selection = root_.arrangement.geometry.selection;
        if (track == 0) {
            root_.say("Select a track to load " + entry.file->name + " onto.");
            return false;
        }
        return root_.dropAudio(media::pathUtf8(entry.file->path), track, selection.insert,
                               media::pathUtf8(entry.file->path.stem()));
    }
    const bool instrument = entry.plugin ? entry.plugin->kind == PluginEntry::Kind::Instrument
                                         : entry.device && entry.device->instrument;
    // SC-287: a known instrument activated with audio selected goes after the last regular track.
    const auto *selected = root_.reader().findTrack(track);
    const bool newInstrumentTrack = instrument && selected && selected->kind == "audio";
    if (newInstrumentTrack)
        track = 0;
    const auto before = track != 0 ? root_.devices.insertPoint() : std::nullopt;
    const auto finish = [safe = juce::Component::SafePointer<AdiRootComponent>(&root_), newInstrumentTrack](bool ok) {
        if (ok && newInstrumentTrack && safe)
            safe->showDeviceView();
        return ok;
    };
    if (const auto *p = entry.plugin) {
        if (track == 0 && !instrument && root_.loadPlugin) {
            root_.say("Select a track to load " + p->name + " onto.");
            return false;
        }
        return finish(loadPluginEntry(*p, {track, before, newInstrumentTrack}));
    }
    if (entry.device == nullptr)
        return false;
    const auto &d = *entry.device;
    if (const auto why = unavailable(d); !why.empty()) {
        root_.say(why);
        return false;
    }
    // Onto the selected track, in front of the device chosen in the strip (manual 4.10, 41.4).
    if (track == 0 && !instrument) {
        root_.say("Select a track to load " + std::string(d.name) + " onto.");
        return false;
    }
    return finish(root_.insertDevice(std::string(d.uid), track, before, newInstrumentTrack));
}
bool BrowserPanel::toggleFolder(int row) {
    const auto &entry = rows_[static_cast<std::size_t>(row)];
    if (entry.project) {
        if (entry.folderOpen) {
            unfolded_.erase(entry.file->path);
            refill(row);
        } else {
            openBrowserProject(entry.file->path, std::nullopt);
        }
        return true;
    }
    if (!entry.group.empty()) {
        if (entry.group.starts_with("device:")) {
            if (entry.folderOpen) closedDevices_.insert(entry.group);
            else closedDevices_.erase(entry.group);
        } else if (entry.folderOpen)
            openGroups_.erase(entry.group);
        else
            openGroups_.insert(entry.group);
        refill(row);
        return true;
    }
    auto &open = openFolders_[sidebar_[static_cast<std::size_t>(selected_)].place];
    if (entry.folderOpen)
        open.erase(entry.folder->path);
    else
        open.insert(entry.folder->path);
    refill(row);
    return true;
}
bool BrowserPanel::folderArrow(int row, bool right) {
    if (row < 0 || row >= getNumRows())
        return false;
    const auto &entry = rows_[static_cast<std::size_t>(row)];
    if (entry.folds() && entry.folderOpen != right)
        return toggleFolder(row);
    if (right) {
        if (!entry.folds())
            return false;
        if (row + 1 < getNumRows() && rows_[static_cast<std::size_t>(row + 1)].depth > entry.depth)
            list.selectRow(row + 1);
        return true;
    }
    if (entry.depth > 0) {
        for (int parent = row - 1; parent >= 0; --parent) {
            const auto &candidate = rows_[static_cast<std::size_t>(parent)];
            if (candidate.depth < entry.depth) {
                if (!candidate.folds())
                    return false;
                list.selectRow(parent);
                return true;
            }
        }
    }
    return false;
}
bool BrowserPanel::hitFolderDisclosure(int row, int x) const {
    if (row < 0 || row >= static_cast<int>(rows_.size()))
        return false;
    const auto &entry = rows_[static_cast<std::size_t>(row)];
    const int indent = kFolderIndent * entry.depth;
    return entry.folds() && x >= indent && x < indent + kFolderDisclosureWidth;
}
bool BrowserPanel::keyboardMenu() {
    if (list.hasKeyboardFocus(true)) {
        const int row = list.getSelectedRow();
        if (row < 0 || row >= getNumRows()) return false;
        listMenu(row, list.localPointToGlobal(list.getRowPosition(row, true).getCentre()));
        return true;
    }
    const auto row = sidebarCursor();
    if (!hasKeyboardFocus(false) || hotSwap_ || addFolderFocused_ || row < 0 || row >= static_cast<int>(sidebar_.size()))
        return false;
    sidebarMenu(row, localPointToGlobal(sidebarRowBounds(row).getCentre()));
    return true;
}
void BrowserPanel::listMenu(int row, juce::Point<int> where) {
    if (row < 0 || row >= getNumRows())
        return;
    const auto &entry = rows_[static_cast<std::size_t>(row)];
    if (!entry.file && !entry.folder && !entry.savedPreset && !entry.plugin && !entry.device)
        return;
    juce::PopupMenu menu;
    std::filesystem::path path;
    if (entry.file)
        path = entry.file->path;
    else if (entry.folder && selected_ >= 0) {
        const auto &places = listing().places;
        const auto &volume = sidebar_[static_cast<std::size_t>(selected_)].place;
        const auto place = std::ranges::find(places, volume, &LibraryPlace::volumeId);
        if (place != places.end())
            path = place->root / entry.folder->path;
    } else if (entry.savedPreset)
        path = entry.savedPreset->path;
    else if (entry.plugin)
        path = media::pathFromUtf8(entry.plugin->path);
    addRevealItem(menu, path, entry.device != nullptr);
    if (entry.file || entry.folder)
        addRescanItem(menu);
    if (appendFavoritesToMenu && !entry.folder)
        appendFavoritesToMenu(menu, entry);
    presentContextMenu(std::move(menu), where);
}
void BrowserPanel::listBoxItemClicked(int row, const juce::MouseEvent &event) {
    if (event.getNumberOfClicks() != 1)
        return;
    if (event.mods.isPopupMenu()) {
        listMenu(row, event.getScreenPosition());
        return;
    }
    if (hitFolderDisclosure(row, event.x)) {
        toggleFolder(row);
        return;
    }
    // Selection already starts the first audition. Replaying the same row
    // waits until that audition has finished.
    if (row == list.getLastRowSelected() && canRepeatPreview_ && root_.commands().browserPreviewEnabled())
        root_.command(AppCommands::PreviewSelected);
}
void BrowserPanel::listBoxItemDoubleClicked(int row, const juce::MouseEvent &event) {
    if (!event.mods.isPopupMenu() && !hitFolderDisclosure(row, event.x))
        load(row);
}
void BrowserPanel::resized() {
    // Live's shape: the search row and the preview row start right of the round
    // buttons; the panes run the panel's width between them, one dark-edged block.
    const auto r = getLocalBounds();
    const int edge = look::border;
    search.setBounds(kStripWidth + edge, edge, std::max(0, r.getWidth() - kStripWidth - 2 * edge - 38), 21);
    syncSearchClearButton();
    const int top = kBarHeight;
    const int available = r.getHeight() - (previewRowShown_ ? kBarHeight : 0) - edge;
    const int tuningHeight = tuningSection_.isVisible() ? std::clamp(available - top - kRowHeight, 0, 3 * kRowHeight) : 0;
    const int bottom = available - tuningHeight;
    tuningSection_.setBounds(edge, bottom, std::max(0, r.getWidth() - 2 * edge), tuningHeight);
    const bool keepInView = selected_ >= 0 &&
        (sidebarArea_.isEmpty() || sidebarArea_.intersects(sidebarRowBounds(selected_)));
    // SC-145: the left list keeps its dragged width while the content pane keeps its least width.
    const int widest = std::max(settings::kBrowserSidebarWidthMin, r.getWidth() - 2 * edge - 2 - kContentMinWidth);
    sidebarArea_ = {edge, top, std::clamp(sidebarWidth_, settings::kBrowserSidebarWidthMin, widest),
                    std::max(0, bottom - top)};
    setSidebarScroll(sidebarScroll_);
    if (keepInView)
        revealSidebarSelection();
    contentArea_ = {sidebarArea_.getRight() + 2, top,
                    std::max(0, r.getWidth() - sidebarArea_.getRight() - 2 - edge), sidebarArea_.getHeight()};
    contentArea_ = contentArea_.withTrimmedTop(filterHeight(contentArea_.getWidth(), contentArea_.getHeight()));
    // The list fills the content pane below its header.
    list.setBounds(contentArea_.withTrimmedTop(19));
    previewToggle.setVisible(previewRowShown_);
    previewToggle.setBounds(previewRowShown_ ? previewArea().withWidth(26) : juce::Rectangle<int>{});
}
juce::Rectangle<int> BrowserPanel::previewArea() const noexcept {
    if (!previewRowShown_)
        return {};
    return {kStripWidth + look::border, getHeight() - kBarHeight + 2,
            std::max(0, getWidth() - kStripWidth - 2 * look::border), 21};
}
juce::Rectangle<int> BrowserPanel::previewWaveformArea() const noexcept {
    return previewArea().withTrimmedLeft(26).reduced(look::border, 3);
}
void BrowserPanel::paint(juce::Graphics &g) {
    g.fillAll(look::frame);
    const float w = static_cast<float>(getWidth()), h = static_cast<float>(getHeight());
    const float strip = kStripWidth, bar = kBarHeight;
    // The dark edge: the search row, the panes, the preview row, as one block.
    g.setColour(look::browserEdge);
    g.fillRoundedRectangle(strip, 0, w - strip, bar + 4, look::radiusControl);
    const float footer = previewRowShown_ ? bar : 0.f;
    g.fillRoundedRectangle(0, bar - 4, w, h - bar - footer + 8, look::radiusControl);
    if (previewRowShown_)
        g.fillRoundedRectangle(strip, h - bar - 4, w - strip, bar + 4, look::radiusControl);
    // The upper button hides the Browser. The lower one opens the Groove Pool.
    controls::roundButton(g, {0, 0.5f, 19, 19}, controls::ButtonState::Rest);
    look::triangle(g, {7, 5.5f, 7, 9}, 0, controls::labelColour(controls::ButtonState::Rest));
    // The search field.
    g.setColour(look::panel);
    g.fillRect(search.getBounds());
    for (auto area : {sidebarArea_, contentArea_}) {
        g.setColour(look::panel);
        g.fillRect(area);
    }
    if (root_.grooves.available) {
        controls::roundButton(g, {0, h-19.5f, 19, 19}, controls::ButtonState::Rest);
        icon(g, Grooves, {3.f,h-16.f,13.f,13.f});
    }
    // Draw only the rows that meet the sidebar pane.
    {
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(sidebarArea_);
        const int first = std::max(0, juce::roundToInt(sidebarScroll_) - 1) / kRowHeight;
        const int highlighted = sidebarCursor();
        for (int i = first; i < static_cast<int>(sidebar_.size()); ++i) {
            const auto row = sidebarRowBounds(i);
            if (row.isEmpty())
                continue;
            if (row.getY() >= sidebarArea_.getBottom())
                break;
            const auto &e = sidebar_[static_cast<std::size_t>(i)];
            if (!hotSwap_ && i == highlighted) {
                g.setColour(look::selection);
                g.fillRect(row);
            }
            if (e.heading && !e.scanning) {
                g.setColour(look::textDim);
                g.setFont(look::font(look::fontField));
                auto textArea = row.withTrimmedLeft(5);
                if (!hotSwap_ && e.section >= 0 && (hoverHeading_ == i || editingSection_ == i)) {
                    const auto action = textArea.removeFromRight(kEditLabelWidth);
                    g.setColour(look::text);
                    g.drawText(editingSection_ == i ? "Done" : "Edit", action, juce::Justification::centred);
                    g.setColour(look::textDim);
                }
                g.drawText(e.name, textArea, juce::Justification::centredLeft);
            } else {
                const auto mark = row.withTrimmedLeft(8).withWidth(13).toFloat().withSizeKeepingCentre(13, 13);
                if (!hotSwap_ && editingSection_ >= 0 && e.section == editingSection_) {
                    g.setColour(look::textDim);
                    g.drawRect(mark, 1.f);
                    if (!e.hidden) {
                        g.setColour(look::text);
                        g.fillPath(getLookAndFeel().getTickShape(11.f),
                                   juce::AffineTransform::translation(mark.getX() + 1.f, mark.getY() + 1.f));
                    }
                } else {
                    icon(g, e.glyph, mark);
                }
                g.setColour(hotSwap_ || e.missing ? look::textDim : look::text);
                g.setFont(look::font(look::fontHeading));
                auto name = row.withTrimmedLeft(25);
                if (e.scanning) {
                    const auto wheel = name.removeFromRight(18).withSizeKeepingCentre(16, 16);
                    getLookAndFeel().drawSpinningWaitAnimation(g, look::text, wheel.getX(), wheel.getY(), 16, 16);
                }
                g.drawText(e.name, name, juce::Justification::centredLeft);
            }
        }
    }
    if (ring_) {
        g.setColour(look::accent);
        g.drawRect(sidebarArea_, 1);
    }
    // The content pane's header, as Live's list.
    const auto header = nameHeaderArea();
    g.setColour(look::columnHead);
    g.fillRect(header);
    g.setFont(look::font(look::fontField, true));
    if (hotSwap_) {
        const auto target = juce::String::fromUTF8(hotSwap_->targetName.c_str());
        g.setColour(look::accent);
        g.drawFittedText(target.isEmpty() ? juce::String("Hot-Swap") : "Hot-Swap  " + target,
                         header.withTrimmedRight(kRowHeight).reduced(4, 0), juce::Justification::centredLeft, 1);
        g.drawFittedText("X", swapClose(), juce::Justification::centred, 1);
    } else {
        // SC-138: a title over each column drawn, a line between them, the order's triangle on the
        // column the list is sorted by.
        for (std::size_t c = 0; c < kColumnNames.size(); ++c) {
            const auto column = static_cast<Column>(c);
            const auto area = columnHeaderArea(column);
            if (area.isEmpty())
                continue;
            const bool sorted = column == sortColumn_;
            if (c > 0) {
                g.setColour(look::browserEdge);
                g.fillRect(area.withWidth(1));
            }
            g.setColour(look::text);
            g.drawText(kColumnNames[c].title, area.withTrimmedLeft(4).withTrimmedRight(sorted ? 14 : 0),
                       juce::Justification::centredLeft);
            if (!sorted)
                continue;
            const auto angle = sortAscending_.value_or(true) ? juce::MathConstants<float>::halfPi
                                                             : -juce::MathConstants<float>::halfPi;
            look::triangle(g, {static_cast<float>(area.getRight()) - 13, static_cast<float>(area.getY()) + 6, 8, 7},
                           angle, look::textDim);
        }
    }
    // The preview row: Live's headphones switch at its left.
    const auto preview = previewArea();
    if (preview.isEmpty())
        return;
    g.setColour(look::panel);
    g.fillRect(preview);
    const auto wave = previewWaveformArea();
    if (previewPeaks_ && !previewPeaks_->empty() && !wave.isEmpty()) {
        const auto width = static_cast<std::size_t>(wave.getWidth());
        const auto count = previewPeaks_->size();
        const float middle = static_cast<float>(wave.getY()) + static_cast<float>(wave.getHeight()) / 2.f;
        const float reach = static_cast<float>(wave.getHeight()) / 2.f - 1.f;
        g.setColour(look::textDim);
        for (std::size_t i = 0; i < width; ++i) {
            const auto from = i * count / width;
            const auto to = std::max(from + 1, (i + 1) * count / width);
            auto [low, high] = (*previewPeaks_)[from];
            for (std::size_t b = from + 1; b < to; ++b) {
                low = std::min(low, (*previewPeaks_)[b].minimum);
                high = std::max(high, (*previewPeaks_)[b].maximum);
            }
            const auto top = middle - reach * std::clamp(high, -1.f, 1.f);
            const auto bottom = middle - reach * std::clamp(low, -1.f, 1.f);
            g.fillRect(static_cast<float>(wave.getX()) + static_cast<float>(i), top, 1.f,
                       std::max(1.f, bottom - top));
        }
        if (previewPosition_) {
            const auto x = wave.getX() + juce::roundToInt(std::clamp(*previewPosition_, 0., 1.) * (wave.getWidth() - 1));
            g.setColour(look::accent);
            g.fillRect(x, wave.getY(), 1, wave.getHeight());
        }
    }
}
// Keep logical indices stable for visits, places and selection. Only the displayed rows close up.
bool BrowserPanel::collapsed(int index) const noexcept {
    if (index < 0 || index >= static_cast<int>(baseEntries_))
        return false;
    const auto &entry = sidebar_[static_cast<std::size_t>(index)];
    return entry.hidden && entry.section != editingSection_;
}
int BrowserPanel::visibleBefore(int index) const noexcept {
    int count = index;
    for (int i = 0; i < std::min(index, static_cast<int>(baseEntries_)); ++i)
        if (collapsed(i))
            --count;
    return count;
}
int BrowserPanel::sidebarRowAt(juce::Point<int> point) const noexcept {
    if (!sidebarArea_.contains(point))
        return -1;
    const int y = point.y - sidebarRowBounds(0).getY();
    if (y < 0)
        return -1;
    int row = y / kRowHeight;
    for (int i = 0; i <= row && i < static_cast<int>(baseEntries_); ++i)
        if (collapsed(i))
            ++row;
    return row < static_cast<int>(sidebar_.size()) ? row : -1;
}
juce::Rectangle<int> BrowserPanel::sidebarRowBounds(int row) const noexcept {
    if (collapsed(row))
        return {};
    return {sidebarArea_.getX(), sidebarArea_.getY() + 1 + visibleBefore(row) * kRowHeight - juce::roundToInt(sidebarScroll_),
            sidebarArea_.getWidth(), kRowHeight};
}
std::unique_ptr<juce::AccessibilityHandler> BrowserPanel::createAccessibilityHandler() {
    return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::group);
}
std::unique_ptr<juce::AccessibilityHandler> BrowserPanel::SidebarItem::createAccessibilityHandler() {
    struct Handler final : juce::AccessibilityHandler {
        explicit Handler(SidebarItem &item)
            : AccessibilityHandler(item, juce::AccessibilityRole::listItem,
                  juce::AccessibilityActions().addAction(juce::AccessibilityActionType::press, [&item] {
                      if (item.isShowing() && item.row >= 0)
                          item.browser.choose(item.row);
                  })), label(item) {}
        juce::AccessibleState getCurrentState() const override {
            auto state = AccessibilityHandler::getCurrentState().withSelectable();
            return label.row >= 0 && label.row == label.browser.sidebarCursor() ? state.withSelected() : state;
        }
        SidebarItem &label;
    };
    return std::make_unique<Handler>(*this);
}
// Only the visible painted labels need children. They follow the same viewport
// and hit rectangles as the sidebar, and never take keyboard or mouse input.
void BrowserPanel::layoutLabels() {
    std::size_t used = 0;
    if (!sidebarArea_.isEmpty() && !hotSwap_) {
        const int start = std::max(0, (juce::roundToInt(sidebarScroll_) - 1) / kRowHeight);
        for (int i = start; i < static_cast<int>(sidebar_.size()); ++i) {
            // A row inside a folded section is not drawn, so it gets no item.
            if (collapsed(i)) continue;
            const auto box = sidebarRowBounds(i);
            if (box.getY() >= sidebarArea_.getBottom()) break;
            const auto &entry = sidebar_[static_cast<std::size_t>(i)];
            if (entry.heading || !box.intersects(sidebarArea_)) continue;
            if (used == labels_.size()) {
                labels_.push_back(std::make_unique<SidebarItem>(*this));
                addChildComponent(*labels_.back());
            }
            auto &item = *labels_[used++];
            item.row = i;
            item.setTitle(entry.name);
            item.setBounds(box.getIntersection(sidebarArea_));
            item.setVisible(true);
        }
    }
    for (; used < labels_.size(); ++used) {
        labels_[used]->row = -1;
        labels_[used]->setVisible(false);
    }
}
void BrowserPanel::announceLabel() {
    const auto labelIndex = static_cast<std::size_t>(sidebarCursor());
    if (!hotSwap_ && labelIndex < sidebar_.size() && !sidebar_[labelIndex].heading)
        root_.announce(sidebar_[labelIndex].name);
}
void BrowserPanel::setSidebarScroll(double requested) {
    if (sidebarArea_.isEmpty()) {
        layoutLabels();
        return;
    }
    const int extent = 1 + visibleBefore(static_cast<int>(sidebar_.size())) * kRowHeight;
    const double maximum = std::max(0, extent - sidebarArea_.getHeight());
    const double next = std::clamp(requested, 0., maximum);
    if (juce::roundToInt(next) != juce::roundToInt(sidebarScroll_))
        repaint(sidebarArea_);
    sidebarScroll_ = next;
    if (renaming_ >= 0)
        labelEditor_.setBounds(sidebarRowBounds(renaming_).withTrimmedLeft(22).getIntersection(sidebarArea_));
    layoutLabels();
}
int BrowserPanel::sidebarCursor() const noexcept {
    return addFolderFocused_ ? static_cast<int>(sidebar_.size()) - 1 : selected_;
}
void BrowserPanel::revealSidebarSelection() {
    const int row = sidebarCursor();
    if (row < 0 || collapsed(row) || sidebarArea_.isEmpty())
        return;
    const int top = 1 + visibleBefore(row) * kRowHeight;
    const int height = sidebarArea_.getHeight();
    const double minimumScroll = top + std::min(height, kRowHeight) - height;
    setSidebarScroll(std::clamp(sidebarScroll_, minimumScroll, static_cast<double>(top)));
}
juce::Rectangle<int> BrowserPanel::sidebarDividerArea() const noexcept {
    if (sidebarArea_.isEmpty())
        return {};
    return {sidebarArea_.getRight() - kDividerGrip, sidebarArea_.getY(), kDividerGrip + 2, sidebarArea_.getHeight()};
}
void BrowserPanel::setSidebarWidth(int width, bool keep) {
    const int widest = std::max(settings::kBrowserSidebarWidthMin,
                                getWidth() - 2 * look::border - 2 - kContentMinWidth);
    const int next = std::clamp(width, settings::kBrowserSidebarWidthMin,
                                std::min(widest, settings::kBrowserSidebarWidthMax));
    if (std::exchange(sidebarWidth_, next) != next) {
        resized();
        repaint();
    }
    if (!keep || !labelSettings_ || labelSettings_->get(settings::kBrowserSidebarWidthKey) == next)
        return;
    std::string why;
    if (!labelSettings_->set(settings::kBrowserSidebarWidthKey, next, {}, why) || !labelSettings_->save(why))
        root_.say(std::move(why));
}
void BrowserPanel::mouseExit(const juce::MouseEvent &) {
    if (std::exchange(hoverHeading_, -1) >= 0)
        repaint(sidebarArea_);
}
void BrowserPanel::mouseMove(const juce::MouseEvent &e) {
    const int row = sidebarRowAt(e.getPosition());
    const int heading = row >= 0 && sidebar_[static_cast<std::size_t>(row)].section == row ? row : -1;
    if (std::exchange(hoverHeading_, heading) != heading)
        repaint(sidebarArea_);
    setMouseCursor(sidebarDividerArea().contains(e.getPosition()) ? juce::MouseCursor::LeftRightResizeCursor
                                                                  : juce::MouseCursor::NormalCursor);
}
void BrowserPanel::mouseDrag(const juce::MouseEvent &e) {
    if (dividerDragFrom_)
        setSidebarWidth(*dividerDragFrom_ + e.getDistanceFromDragStartX());
}
void BrowserPanel::mouseUp(const juce::MouseEvent &e) {
    if (const auto from = std::exchange(dividerDragFrom_, std::nullopt))
        setSidebarWidth(*from + e.getDistanceFromDragStartX(), true);
}
void BrowserPanel::mouseDown(const juce::MouseEvent &e) {
    dividerDragFrom_.reset();
    if (e.mods.isLeftButtonDown() && !e.mods.isPopupMenu() && sidebarDividerArea().contains(e.getPosition())) {
        dividerDragFrom_ = sidebarArea_.getWidth();
        return;
    }
    if (e.mods.isLeftButtonDown() && !e.mods.isPopupMenu()) {
        if (hotSwap_ && swapClose().contains(e.getPosition())) {
            cancelHotSwap();
            return;
        }
        if (root_.grooves.available && hideButtonArea().translated(0,getHeight()-20).contains(e.getPosition())) {
            root_.command(AppCommands::ToggleGroovePool);
            return;
        }
        if (hideButtonArea().contains(e.getPosition())) {
            root_.command(AppCommands::ToggleBrowser);
            return;
        }
    }
    if (!hotSwap_ && nameHeaderArea().contains(e.getPosition()) && (e.mods.isLeftButtonDown() || e.mods.isPopupMenu())) {
        headerClick(e);
        return;
    }
    const auto wave = previewWaveformArea();
    if (!e.mods.isPopupMenu() && previewPeaks_ && wave.contains(e.getPosition()) && selectedSample()) {
        previewSelected(static_cast<double>(e.x - wave.getX()) / std::max(1, wave.getWidth() - 1));
        return;
    }
    sidebarClick(sidebarRowAt(e.getPosition()), e);
}
bool BrowserPanel::hasInfoAt(juce::Point<int> point) const {
    if (sidebarArea_.contains(point)) {
        const int row = sidebarRowAt(point);
        return row >= 0 && sidebar_[static_cast<std::size_t>(row)].name.isNotEmpty();
    }
    if (list.getBounds().contains(point)) {
        const auto position = point - list.getPosition();
        return list.getRowContainingPosition(position.x, position.y) >= 0;
    }
    return hideButtonArea().contains(point) || (!hotSwap_ && nameHeaderArea().contains(point)) ||
           (previewPeaks_ && selectedSample() && previewWaveformArea().contains(point));
}
void BrowserPanel::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &wheel) {
    if (sidebarArea_.contains(e.getPosition()) && wheel.deltaY != 0) {
        constexpr double pixelsPerUnit = 300.;
        setSidebarScroll(sidebarScroll_ - pixelsPerUnit * wheel.deltaY);
        return;
    }
    juce::Component::mouseWheelMove(e, wheel);
}
void BrowserPanel::sidebarClick(int row, const juce::MouseEvent &e) {
    if (row < 0 || row >= static_cast<int>(sidebar_.size())) return;
    if (hotSwap_) {
        if (e.mods.isPopupMenu() || sidebar_[static_cast<std::size_t>(row)].heading) return;
        const SafePointer<BrowserPanel> alive(this);
        cancelHotSwap();
        if (!alive || hotSwap_ || row >= static_cast<int>(sidebar_.size())) return;
    }
    auto &entry = sidebar_[static_cast<std::size_t>(row)];
    if (!e.mods.isPopupMenu()) {
        if (entry.heading) {
            if (entry.section >= 0 && e.x >= sidebarArea_.getRight() - kEditLabelWidth)
                editSection(row);
        } else if (editingSection_ >= 0 && entry.section == editingSection_) {
            entry.hidden = !entry.hidden;
            saveLabel(row);
            repaint(sidebarArea_);
        } else {
            choose(row);
        }
        return;
    }
    sidebarMenu(row, e.getScreenPosition());
}
void BrowserPanel::sidebarMenu(int row, juce::Point<int> where) {
    const auto &entry = sidebar_[static_cast<std::size_t>(row)];
    if (entry.heading)
        return;
    const auto &places = listing().places;
    const auto place = entry.place.empty() ? places.end()
                                          : std::ranges::find(places, entry.place, &LibraryPlace::volumeId);
    juce::PopupMenu menu;
    if (entry.section >= 0) {
        menu.addItem("Rename", [safe = SafePointer<BrowserPanel>(this), row] {
            if (safe)
                safe->beginLabelRename(row);
        });
    }
    if (!entry.userLabel.empty())
        menu.addItem("Remove from Sidebar", [safe = SafePointer<BrowserPanel>(this), key = entry.userLabel] {
            if (safe)
                safe->removeUserLabel(key);
        });
    if (place != places.end()) {
        addRevealItem(menu, place->root);
        // SC-142: a Place whose folder has gone is located again in its place.
        if (!place->problem.empty() && !place->userLibrary && !place->starterDrums && locateFolder) {
            const SafePointer<BrowserPanel> safe(this);
            menu.addItem("Locate Folder...", [safe, path = place->root] {
                if (safe && safe->locateFolder)
                    safe->locateFolder(path);
            });
        }
        if (!place->userLibrary && !place->starterDrums && removeFolder) {
            const SafePointer<BrowserPanel> safe(this);
            menu.addItem("Remove from Places", [safe, path = place->root] {
                if (safe && safe->removeFolder)
                    safe->removeFolder(path);
            });
        }
    }
    if (place != places.end() || entry.glyph == All || entry.samples || entry.glyph == User)
        addRescanItem(menu);
    presentContextMenu(std::move(menu), where);
}
void BrowserPanel::presentContextMenu(juce::PopupMenu menu, juce::Point<int> where) {
    if (menu.getNumItems() == 0)
        return;
    if (onContextMenu) {
        onContextMenu(std::move(menu), where);
        return;
    }
    menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetScreenArea({where.x, where.y, 1, 1}));
}
void BrowserPanel::addRevealItem(juce::PopupMenu &menu, const std::filesystem::path &path, bool builtin) {
    if (!path.is_absolute()) {
        menu.addItem(juce::PopupMenu::Item(builtin ? "Show in File Manager (built-in)"
                                                 : "Show in File Manager (file unavailable)").setEnabled(false));
        return;
    }
    const SafePointer<BrowserPanel> safe(this);
    menu.addItem("Show in File Manager", [safe, path] {
        if (!safe)
            return;
        if (safe->revealInFileManager) {
            safe->revealInFileManager(path);
            return;
        }
        juce::MessageManager::callAsync([safe, path] {
            if (!safe)
                return;
            const juce::File file(juce::String::fromUTF8(media::pathUtf8(path).c_str()));
            if (file.exists())
                file.revealToUser();
            else
                safe->root_.say("The Browser item is no longer on disk.");
        });
    });
}
void BrowserPanel::addRescanItem(juce::PopupMenu &menu) {
    if (!requestLibraryRescan)
        return;
    const SafePointer<BrowserPanel> safe(this);
    menu.addItem("Rescan Library", [safe] {
        if (safe && safe->requestLibraryRescan)
            safe->requestLibraryRescan();
    });
}
namespace {
bool droppedDirectory(const juce::String &file) {
    return juce::File::isAbsolutePath(file) && juce::File(file).isDirectory();
}
} // namespace
// Only accept a device over one of the User Library's two default folders.
// A similarly named folder in an added Place is not a preset destination.
std::optional<bool> BrowserPanel::sampleDropFolder(const SourceDetails &details) const {
    if (!root_.devices.saveSampleDropDefault || !root_.devices.isMovingDevice(details) || selected_ < 0)
        return {};
    const auto &place = sidebar_[static_cast<std::size_t>(selected_)];
    if (place.glyph != User || place.missing || place.place.empty()) return {};
    const auto &places = listing().places;
    const auto volume = std::ranges::find(places, place.place, &LibraryPlace::volumeId);
    if (volume == places.end() || !volume->userLibrary) return {};
    const auto pos = list.getLocalPoint(this, details.localPosition);
    const auto row = list.getRowContainingPosition(pos.x, pos.y);
    if (row < 0 || static_cast<std::size_t>(row) >= rows_.size()) return {};
    const auto *folder = rows_[static_cast<std::size_t>(row)].folder;
    if (!folder || folder->path.parent_path() != std::filesystem::path("Defaults") / "Dropping Samples") return {};
    if (folder->name == "On Device View") return false;
    if (folder->name == "On Drum Rack") return true;
    return {};
}
bool BrowserPanel::isInterestedInDragSource(const SourceDetails &details) {
    return sampleDropFolder(details).has_value() ||
           (!hotSwap_ && root_.grooves.available && droppedGroove(details.description) != 0);
}
void BrowserPanel::itemDropped(const SourceDetails &details) {
    if (const auto drumRack = sampleDropFolder(details)) {
        root_.devices.saveSampleDrop(details, *drumRack);
        return;
    }
    const auto grooveKey = droppedGroove(details.description);
    if (!grooveKey || hotSwap_ || !root_.grooves.available)
        return;
    const auto pattern = root_.grooves.patternFor(grooveKey);
    if (!pattern)
        return;
    // Current Project lists only the song's samples: a groove saved there would be out of sight.
    const auto folder = dropFolderAt(details.localPosition, false);
    if (folder.empty()) {
        root_.say("Drop the groove on a folder in Places.");
        return;
    }
    try {
        const auto saved = saveGrooveFile(folder, *pattern);
        if (requestLibraryRescan)
            requestLibraryRescan();
        root_.say("Saved groove \"" + media::pathUtf8(saved.filename()) + "\".");
    } catch (const std::exception &e) {
        root_.say(e.what());
    }
}
bool BrowserPanel::isInterestedInFileDrag(const juce::StringArray &files) {
    if (files.size() == 1 && libraryFileKind(media::pathFromUtf8(files[0].toStdString())) == LibraryFile::Kind::Tuning &&
        !droppedDirectory(files[0]))
        return true;
    return addFolders && std::ranges::any_of(files, droppedDirectory);
}
void BrowserPanel::filesDropped(const juce::StringArray &files, int, int) {
    if (files.size() == 1) {
        const auto path = media::pathFromUtf8(files[0].toStdString());
        if (libraryFileKind(path) == LibraryFile::Kind::Tuning && !droppedDirectory(files[0])) {
            root_.loadBrowserTuning(path);
            return;
        }
    }
    if (!addFolders) return;
    std::vector<std::filesystem::path> folders;
    for (const auto &file : files)
        if (droppedDirectory(file)) folders.push_back(media::pathFromUtf8(file.toStdString()));
    if (!folders.empty()) addFolders(folders);
}
void BrowserPanel::searchAll() {
    const SafePointer<BrowserPanel> alive(this);
    cancelHotSwap();
    if (!alive)
        return;
    const int all = findLabel(kAllLabel);
    if (selected_ != all)
        choose(all);
    else
        startSearchPluginScan();
}
BrowserPanel::Visit BrowserPanel::currentVisit() const {
    return {labelKey(selected_), search.getText()};
}
void BrowserPanel::recordVisit() {
    if (walkingHistory_ || hotSwap_)
        return;
    auto here = currentVisit();
    if (here.label.empty() || (!history_.empty() && history_[historyAt_] == here))
        return;
    // A new visit after going back drops the visits ahead of it, as a web browser's history does.
    if (!history_.empty())
        history_.resize(historyAt_ + 1);
    history_.push_back(std::move(here));
    if (history_.size() > kHistoryLimit)
        history_.erase(history_.begin());
    historyAt_ = history_.size() - 1;
    root_.commands().manager.commandStatusChanged();
}
bool BrowserPanel::canGoBack() const {
    if (hotSwap_ || history_.empty())
        return false;
    return historyAt_ > 0 || !(currentVisit() == history_[historyAt_]);
}
bool BrowserPanel::canGoForward() const {
    return !hotSwap_ && historyAt_ + 1 < history_.size() && currentVisit() == history_[historyAt_];
}
bool BrowserPanel::goBack() {
    if (!canGoBack())
        return false;
    // A search typed and not yet taken into the list is a visit too, so Forward comes back to it.
    recordVisit();
    return historyAt_ > 0 && revisit(historyAt_ - 1);
}
bool BrowserPanel::goForward() {
    return canGoForward() && revisit(historyAt_ + 1);
}
bool BrowserPanel::revisit(std::size_t at) {
    if (at >= history_.size())
        return false;
    historyAt_ = at;
    const auto visit = history_[at];
    const juce::ScopedValueSetter walking(walkingHistory_, true);
    clearRevealedSample();
    search.setText(visit.search, false);
    syncSearchClearButton();
    int label = findLabel(visit.label);
    if (label < 0)
        label = findLabel(kAllLabel);
    choose(label);
    // The visit is now what it showed: All, where its label has gone.
    history_[at] = currentVisit();
    root_.commands().manager.commandStatusChanged();
    return true;
}
void BrowserPanel::choose(int i) {
    if (hotSwap_)
        return;
    // SC-139: the visit being left, with any search typed in it, before the new one.
    recordVisit();
    if (i >= 0 && i < static_cast<int>(sidebar_.size()) && !sidebar_[static_cast<std::size_t>(i)].heading) {
        if (sidebar_[static_cast<std::size_t>(i)].glyph == AddFolder) {
            if (requestAddFolder) requestAddFolder();
            else root_.say("Choose a sample folder in the application.");
            return;
        }
        if (revealedSample_) {
            const auto key = labelKey(i);
            clearRevealedSample();
            i = findLabel(key);
            if (i < 0)
                i = findLabel(kAllLabel);
        }
        const auto &entry = sidebar_[static_cast<std::size_t>(i)];
        addFolderFocused_ = false;
        const bool differentList = selected_ != i;
        selected_ = i;
        pendingLabel_.clear();
        recordVisit();
        revealSidebarSelection();
        // Plug-Ins lists what the app's scan found; the first time, it asks the app to scan, which runs on
        // a worker and fills the list when it ends (DF-W9, DF-W34): choosing never waits on a scan.
        const bool plugIns = entry.glyph == PlugIns;
        repaint();
        refill();
        if (differentList)
            setPreviewRowShown(false);
        startSearchPluginScan();
        const auto key = labelKey(i);
        if (labelSettings_ && !key.empty() && labelSettings_->get(kLastLabel) != key) {
            std::string why;
            if (!labelSettings_->set(kLastLabel, key, {}, why) || !labelSettings_->save(why)) {
                root_.say(std::move(why));
                return;
            }
        }
        if (entry.glyph == Project && projectLibrary_ && !projectLibrary_->listing().error.empty())
            root_.say(projectLibrary_->listing().error);
        if (entry.glyph == All || entry.glyph == Sounds || entry.glyph == Templates || entry.glyph == Project || entry.glyph == Favorite)
            return;
        const bool library = entry.samples || entry.glyph == User || entry.glyph == Drums;
        if (!entry.place.empty()) {
            const auto &places = listing().places;
            const auto place = std::ranges::find(places, entry.place, &LibraryPlace::volumeId);
            if (place != places.end() && !place->problem.empty()) {
                root_.say(place->problem);
                return;
            }
        }
        if (entry.glyph == Instruments || entry.glyph == AudioFx || entry.glyph == Pd) {
#if !ADI_WITH_PD
            // Closed folders can hide all the available devices. Only a build without Pd can give this warning.
            if (!rows_.empty() && std::none_of(rows_.begin(), rows_.end(), [](const Row &r) {
                    return r.device != nullptr && unavailable(*r.device).empty();
                }))
                root_.say("ADI's built-in devices run on its Pd devices, which this build leaves out.");
#endif
        } else if (plugIns) {
            if (!scanPlugins)
                root_.say("Plug-ins list in the application, from its plug-in scan.");
            else // the Status Bar's own line (SC-651), so the scan's line goes on naming the plug-in
                root_.say(pluginScanStatusLine(pluginScan_));
        } else if (library && !ready_)
            root_.say("The library is still being indexed; its samples list when it is done.");
        else if (library && rows_.empty()) {
            const bool audioOnly = entry.samples || entry.glyph == Drums;
            root_.say(entry.glyph != Drums && (listing().places.empty() || (!entry.samples && entry.place.empty()))
                          ? "Choose Add Folder in the Browser to list samples."
                          : (entry.name + (audioOnly ? " holds no audio files." : " holds no supported files.")).toStdString());
        }
    }
}
bool BrowserPanel::tuningSelected() const {
    return loadedTuning_ && tuningSection_.hasKeyboardFocus(false);
}
bool BrowserPanel::removeSelectedTuning() {
    if (!tuningSelected())
        return false;
    syncTuning();
    const auto position = std::max<std::int64_t>(0, root_.arrangement.geometry.selection.insert);
    if (!tuningSelected() || tuningPosition_ != std::pair{root_.projectViewGeneration(), position})
        return false;
    // Live 12 chapter 15. Drop only this key's assignment, keeping the ordinary scale.
    const auto &entry = *loadedTuning_;
    Payload changes{{"id", entry.key},
                    {"scale", {{"root", entry.root}, {"scale", entry.scale}, {"mask", entry.mask}}}};
    grabKeyboardFocus();
    if (!root_.submitEdit("project.setKeyScale", std::move(changes), "Remove Tuning"))
        return false;
    syncTuning();
    return true;
}
bool BrowserPanel::keyPressed(const juce::KeyPress &k) {
    const auto command = root_.commands().manager.getKeyMappings()->findCommandForKeyPress(k);
    if (!hotSwap_ && selected_ >= 0 && !addFolderFocused_ && !collapsed(selected_) &&
        sidebar_[static_cast<std::size_t>(selected_)].factoryName.isNotEmpty() && command == AppCommands::RenameTrack) {
        beginLabelRename(selected_);
        return true;
    }
    // SC-681: the Browser consumes Delete before it reaches the selected track or clip.
    if (command == AppCommands::DeleteTrack) {
        removeSelectedTuning();
        return true;
    }
    if (k == juce::KeyPress::escapeKey && cancelHotSwap())
        return true;
    if (k == juce::KeyPress::returnKey && addFolderFocused_ && !hotSwap_) {
        choose(static_cast<int>(sidebar_.size()) - 1);
        return true;
    }
    // Right goes from the sidebar into the list (§41.22), its first row selected.
    if (k == juce::KeyPress::rightKey) {
        enterList();
        return true;
    }
    if (k != juce::KeyPress::upKey && k != juce::KeyPress::downKey)
        return false;
    if (hotSwap_) {
        enterList();
        return true;
    }
    // The next label up or down, past the headings; at either end the selection stays.
    const int step = k == juce::KeyPress::downKey ? 1 : -1;
    for (int i = sidebarCursor() + step; i >= 0 && i < static_cast<int>(sidebar_.size()); i += step)
        if (!sidebar_[static_cast<std::size_t>(i)].heading && !collapsed(i)) {
            if (sidebar_[static_cast<std::size_t>(i)].glyph == AddFolder) {
                addFolderFocused_ = true;
                revealSidebarSelection();
                repaint();
            } else {
                choose(i);
            }
            announceLabel();
            break;
        }
    return true;
}
void BrowserPanel::focusGained(FocusChangeType cause) {
    ring_ = cause != focusChangedByMouseClick;
    if (ring_) announceLabel();
    repaint();
}
void BrowserPanel::focusLost(FocusChangeType) {
    ring_ = false;
    addFolderFocused_ = false;
    repaint();
}
} // namespace adi::ui
