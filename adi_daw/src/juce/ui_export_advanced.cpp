// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_export_advanced.hpp"
#include "adi/media/media_ops.hpp"
#include "ui_controls.hpp"
#include "ui_look.hpp"
#include "ui_value_entry.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
namespace adi::ui {
namespace {
juce::String utf8(const std::string &text) { return juce::String::fromUTF8(text.c_str()); }
const juce::String dot = juce::String::fromUTF8("  \xc2\xb7  ");
constexpr int kOwnTarget = 100;    // the card editor's item for a target the list lacks
constexpr double kNoCeiling = -99; // a ceiling field with no number in it: out of range, so refused
// The columns' ground, between the panel and the frame (the sheet's #232326).
juce::Colour columnFill() { return look::panel.interpolatedWith(look::frame, 0.55f); }
// A token chip in the name (the sheet's #3f5866): the value colour over the panel.
juce::Colour chipFill() { return look::panel.interpolatedWith(look::value, 0.25f); }
juce::Colour labelColour() { return look::text.interpolatedWith(look::textDim, 0.35f); }
void tick(juce::Graphics &g, juce::Rectangle<float> r, bool on, bool enabled) {
    // The sheet's tick: a lit box with its mark when on, an outlined dark one when off.
    if (on) {
        g.setColour(enabled ? look::accent : look::accent.withMultipliedAlpha(0.45f));
        g.fillRoundedRectangle(r, 3.f);
        juce::Path mark;
        mark.startNewSubPath(r.getX() + 3, r.getY() + 7);
        mark.lineTo(r.getX() + 6, r.getY() + 10);
        mark.lineTo(r.getX() + 11, r.getY() + 4);
        g.setColour(look::ink);
        g.strokePath(mark, juce::PathStrokeType(2.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        return;
    }
    g.setColour(look::boxFill);
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(enabled ? look::boxEdge.brighter(0.2f) : look::boxEdge);
    g.drawRoundedRectangle(r.reduced(0.5f), 3.f, 1.f);
}
void head(juce::Graphics &g, int x, int y, int w, const juce::String &title, const juce::String &sub) {
    auto font = look::font(look::fontLabel, true);
    font.setExtraKerningFactor(0.05f);
    g.setFont(font);
    g.setColour(look::text);
    g.drawText(title, x, y - 11, w, 14, juce::Justification::bottomLeft, false);
    if (sub.isNotEmpty()) {
        g.setFont(look::font(look::fontCaption));
        g.setColour(look::textFaint);
        g.drawText(sub, x, y + 5, w, 14, juce::Justification::bottomLeft, false);
    }
}
juce::String kindLabel(const ExportTrack &t) {
    if (t.id == 0 || t.kind == "master")
        return "the mix";
    if (t.kind == "midi" || t.kind == "instrument")
        return "MIDI";
    return utf8(t.kind);
}
juce::String sizeText(double bytes) {
    const double mb = bytes / 1e6;
    if (mb >= 1000)
        return juce::String(mb / 1000, 1) + " GB";
    if (mb >= 10)
        return juce::String(static_cast<long long>(std::llround(mb))) + " MB";
    return juce::String(mb, 1) + " MB";
}
juce::String durationText(double seconds) {
    const auto total = static_cast<long long>(std::llround(std::max(0.0, seconds)));
    return juce::String(total / 60) + ":" + juce::String(total % 60).paddedLeft('0', 2);
}
juce::String position(std::int64_t tick, const std::vector<textproj::Meter> &meters) {
    const auto at = barPosition(tick, meters);
    return juce::String(at.bar) + ". " + juce::String(at.beat) + ". " + juce::String(at.sixteenth);
}
// The bytes one file of `seconds` takes in `format` (FLAC about 60 % of PCM, MP3 at 320 kbps: READING).
double fileBytes(const ExportFormat &format, double seconds, int projectRate) {
    if (format.container == "MP3")
        return seconds * 320000 / 8;
    const double rate = format.sampleRate > 0 ? format.sampleRate : projectRate;
    const int width = format.bitDepth == 16 ? 2 : format.bitDepth == 32 ? 4 : 3;
    return seconds * rate * 2 * width * (format.container == "FLAC" ? 0.6 : 1.0);
}
} // namespace
// --- ExportTickList ----------------------------------------------------------------------------------------
void ExportTickList::setLines(std::vector<Line> lines) {
    lines_ = std::move(lines);
    setSize(getWidth(), contentHeight());
    repaint();
}
int ExportTickList::contentHeight() const {
    int h = 0;
    for (const auto &line : lines_)
        h += line.heading ? kHeading : kPitch;
    return h;
}
int ExportTickList::lineAt(int y) const {
    int top = 0;
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        const int h = lines_[i].heading ? kHeading : kPitch;
        if (y >= top && y < top + h)
            return static_cast<int>(i);
        top += h;
    }
    return -1;
}
juce::String ExportTickList::whyAt(int y) const {
    const int at = lineAt(y);
    return at < 0 ? juce::String() : lines_[static_cast<std::size_t>(at)].why;
}
juce::String ExportTickList::getTooltip() { return whyAt(getMouseXYRelative().y); }
void ExportTickList::paint(juce::Graphics &g) {
    int y = 0;
    const int w = getWidth();
    for (const auto &line : lines_) {
        if (line.heading) {
            g.setFont(look::font(look::fontCaption, true));
            g.setColour(look::textFaint);
            g.drawText(line.label, 2, y + 8, w - 4, 14, juce::Justification::centredLeft, true);
            y += kHeading;
            continue;
        }
        const int indent = line.depth * 16;
        tick(g, {static_cast<float>(2 + indent), static_cast<float>(y), 14.f, 14.f}, line.on, line.enabled && isEnabled());
        int x = 24 + indent;
        if (line.swatch) {
            g.setColour(line.enabled ? *line.swatch : line.swatch->withMultipliedAlpha(0.5f));
            g.fillRoundedRectangle(static_cast<float>(x), static_cast<float>(y + 1), 10.f, 12.f, 2.f);
            x += 16;
        }
        g.setFont(look::font(look::fontBody));
        g.setColour(line.on && line.enabled ? look::text : look::textDim);
        g.drawText(line.label, x, y - 1, w - x - 100, 16, juce::Justification::centredLeft, true);
        if (line.start.isNotEmpty()) {
            g.setFont(look::font(look::fontCaption));
            g.setColour(look::textDim);
            g.drawText(line.start, w - 160, y - 1, 60, 16, juce::Justification::centredRight, false);
        }
        g.setFont(look::font(look::fontSmall));
        g.setColour(look::textFaint);
        g.drawText(line.note, w - 96, y - 1, 94, 16, juce::Justification::centredRight, true);
        y += kPitch;
    }
}
void ExportTickList::mouseDown(const juce::MouseEvent &e) {
    const int at = lineAt(e.y);
    if (!isEnabled() || at < 0)
        return;
    const auto &line = lines_[static_cast<std::size_t>(at)];
    if (line.heading || !line.enabled)
        return;
    if (onToggle)
        onToggle(static_cast<std::size_t>(at), !line.on);
}
// --- ExportFormatCards -------------------------------------------------------------------------------------
void ExportFormatCards::setFormats(const std::vector<ExportFormat> &formats, int projectRate) {
    formats_ = formats;
    projectRate_ = projectRate;
    setSize(getWidth(), static_cast<int>(formats_.size()) * kPitch);
    repaint();
}
juce::Rectangle<int> ExportFormatCards::tickArea(std::size_t i) const {
    return {0, static_cast<int>(i) * kPitch, getWidth() - 60, kCard};
}
juce::Rectangle<int> ExportFormatCards::editArea(std::size_t i) const {
    return {getWidth() - 60, static_cast<int>(i) * kPitch, 60, 32};
}
juce::String ExportFormatCards::firstLine(const ExportFormat &f, int projectRate) {
    if (f.container == "MP3")
        return "320 kbps";
    const int rate = f.sampleRate > 0 ? f.sampleRate : 0;
    juce::String line = rate > 0 ? (rate % 1000 == 0 ? juce::String(rate / 1000) : juce::String(rate / 1000.0, 1)) + " kHz"
                                 : juce::String("the project's rate");
    line << dot << (f.bitDepth == 32 ? juce::String("32 bit float") : juce::String(f.bitDepth) + " bit");
    if (f.bitDepth != 32)
        line << dot << (f.dither == "No Dither" ? juce::String("no dither") : "dither " + utf8(f.dither));
    juce::ignoreUnused(projectRate);
    return line;
}
juce::String ExportFormatCards::secondLine(const ExportFormat &f) {
    if (!f.normalize)
        return "as it plays";
    if (f.normalization.mode == render::NormalizeMode::Peak)
        return "peak at 0 dB";
    return "loudness " + juce::String(f.normalization.targetLufs, 1).trimCharactersAtEnd("0").trimCharactersAtEnd(".") +
           " LUFS, true peak " + juce::String(f.normalization.truePeakCeilingDb, 1) + " dBTP";
}
void ExportFormatCards::paint(juce::Graphics &g) {
    const int w = getWidth();
    for (std::size_t i = 0; i < formats_.size(); ++i) {
        const auto &f = formats_[i];
        const int y = static_cast<int>(i) * kPitch;
        const auto card = juce::Rectangle<float>(0.f, static_cast<float>(y), static_cast<float>(w), static_cast<float>(kCard));
        g.setColour(f.on ? look::panel.brighter(0.04f) : look::panel.interpolatedWith(columnFill(), 0.5f));
        g.fillRoundedRectangle(card, look::radiusPanel);
        g.setColour(f.on ? look::outline.brighter(0.4f) : look::outline);
        g.drawRoundedRectangle(card.reduced(0.5f), look::radiusPanel, 1.f);
        tick(g, {10.f, static_cast<float>(y + 10), 14.f, 14.f}, f.on, true);
        g.setFont(look::font(look::fontField, true));
        g.setColour(f.on ? look::text : look::textDim);
        g.drawText(utf8(f.name.empty() ? f.container : f.name), 32, y + 9, w - 100, 16, juce::Justification::centredLeft, true);
        g.setFont(look::font(look::fontLabel));
        g.setColour(look::textDim);
        g.drawText(firstLine(f, projectRate_), 32, y + 30, w - 44, 16, juce::Justification::centredLeft, true);
        g.setColour(look::textFaint);
        g.drawText(secondLine(f), 32, y + 48, w - 44, 16, juce::Justification::centredLeft, true);
        g.setFont(look::font(look::fontCaption));
        g.setColour(look::value);
        g.drawText("Edit", w - 60, y + 9, 48, 16, juce::Justification::centredRight, false);
    }
}
void ExportFormatCards::mouseDown(const juce::MouseEvent &e) {
    if (!isEnabled())
        return;
    for (std::size_t i = 0; i < formats_.size(); ++i) {
        if (editArea(i).contains(e.getPosition())) {
            if (onEdit)
                onEdit(i);
            return;
        }
        if (tickArea(i).contains(e.getPosition())) {
            if (onToggle)
                onToggle(i);
            return;
        }
    }
}
// --- ExportNameChips ---------------------------------------------------------------------------------------
std::vector<ExportNamePart::Kind> ExportNameChips::addable() const {
    using K = ExportNamePart::Kind;
    // Song, Part and Track first, each while the name lacks it (a click took it out, and the refusals ask
    // for it back); then the sheet's six, which can be added again.
    std::vector<K> kinds;
    for (const auto kind : {K::Song, K::Part, K::Track})
        if (std::none_of(pattern_.begin(), pattern_.end(), [kind](const ExportNamePart &p) { return p.kind == kind; }))
            kinds.push_back(kind);
    kinds.insert(kinds.end(), {K::Date, K::Tempo, K::Key, K::Number, K::Format, K::Preset});
    return kinds;
}
void ExportNameChips::setPattern(std::vector<ExportNamePart> pattern) {
    pattern_ = std::move(pattern);
    repaint();
}
juce::Rectangle<int> ExportNameChips::chipArea(std::size_t index) const {
    // The sheet's chips: a token 16 + 6.6 a letter wide, the text between 14 wide (wider for longer text).
    int x = 0;
    for (std::size_t i = 0; i < pattern_.size(); ++i) {
        const auto &p = pattern_[i];
        const int w = p.kind == ExportNamePart::Kind::Text
                          ? std::max(14, static_cast<int>(utf8(p.text).length()) * 7)
                          : 16 + static_cast<int>(std::lround(static_cast<double>(std::strlen(exportTokenName(p.kind))) * 6.6));
        if (i == index)
            return {x, 0, w, 22};
        x += w + 4;
    }
    return {};
}
juce::Rectangle<int> ExportNameChips::addArea(std::size_t index) const {
    int x = 30;
    const auto kinds = addable();
    for (std::size_t i = 0; i < kinds.size(); ++i) {
        const int w = 14 + static_cast<int>(std::lround(static_cast<double>(std::strlen(exportTokenName(kinds[i]))) * 6.2));
        if (i == index)
            return {x, 27, w, 18};
        x += w + 4;
    }
    return {};
}
void ExportNameChips::clickPart(std::size_t index) {
    using K = ExportNamePart::Kind;
    if (index >= pattern_.size())
        return;
    auto &p = pattern_[index];
    if (p.kind == K::Text) {
        static const std::vector<std::string> separators{"_", " - ", " ", "."};
        const auto at = std::find(separators.begin(), separators.end(), p.text);
        p.text = at == separators.end() || at + 1 == separators.end() ? separators.front() : *(at + 1);
    } else {
        // The token goes, with the text before it (or after it, when it is first).
        auto from = pattern_.begin() + static_cast<std::ptrdiff_t>(index), to = from + 1;
        if (index > 0 && (from - 1)->kind == K::Text)
            --from;
        else if (to != pattern_.end() && to->kind == K::Text)
            ++to;
        pattern_.erase(from, to);
    }
    repaint();
    if (onChange)
        onChange();
}
void ExportNameChips::clickAdd(std::size_t index) {
    using K = ExportNamePart::Kind;
    const auto kinds = addable();
    if (index >= kinds.size())
        return;
    if (!pattern_.empty())
        pattern_.push_back({K::Text, "_"});
    pattern_.push_back({kinds[index], {}});
    repaint();
    if (onChange)
        onChange();
}
void ExportNameChips::paint(juce::Graphics &g) {
    using K = ExportNamePart::Kind;
    for (std::size_t i = 0; i < pattern_.size(); ++i) {
        const auto r = chipArea(i).toFloat();
        if (pattern_[i].kind == K::Text) {
            g.setFont(look::font(look::fontLabel));
            g.setColour(look::textDim);
            g.drawText(utf8(pattern_[i].text), r, juce::Justification::centred, false);
            continue;
        }
        g.setColour(chipFill());
        g.fillRoundedRectangle(r, 11.f);
        g.setFont(look::font(look::fontCaption, true));
        g.setColour(look::text);
        g.drawText(exportTokenName(pattern_[i].kind), r, juce::Justification::centred, false);
    }
    g.setFont(look::font(look::fontCaption));
    g.setColour(look::textFaint);
    g.drawText("Add:", 0, 27, 28, 18, juce::Justification::centredLeft, false);
    const auto kinds = addable();
    for (std::size_t i = 0; i < kinds.size(); ++i) {
        const auto r = addArea(i).toFloat();
        g.setColour(look::group);
        g.fillRoundedRectangle(r, 9.f);
        g.setColour(look::groupEdge);
        g.drawRoundedRectangle(r.reduced(0.5f), 9.f, 1.f);
        g.setFont(look::font(look::fontSmall));
        g.setColour(look::textDim);
        g.drawText(exportTokenName(kinds[i]), r, juce::Justification::centred, false);
    }
}
void ExportNameChips::mouseDown(const juce::MouseEvent &e) {
    if (!isEnabled())
        return;
    for (std::size_t i = 0; i < pattern_.size(); ++i)
        if (chipArea(i).contains(e.getPosition()))
            return clickPart(i);
    for (std::size_t i = 0, count = addable().size(); i < count; ++i)
        if (addArea(i).contains(e.getPosition()))
            return clickAdd(i);
}
// --- ExportAdvanced ----------------------------------------------------------------------------------------
ExportAdvanced::ExportAdvanced() {
    for (auto *field : {&filter, &cardName, &cardPeak}) {
        field->setFont(look::font(look::fontLabel));
        field->applyFontToAllText(look::font(look::fontLabel));
    }
    filter.setTextToShowWhenEmpty("Filter by name, colour or kind", look::textFaint);
    filter.setTitle("Filter");
    filter.onTextChange = [this] { fillSources(); };
    sourceView.setViewedComponent(&sourceList, false);
    sourceView.setScrollBarsShown(true, false);
    sourceList.setTitle("What to export");
    partView.setViewedComponent(&partList, false);
    partView.setScrollBarsShown(true, false);
    partList.setTitle("Which parts of the song");
    cardView.setViewedComponent(&cards, false);
    cardView.setScrollBarsShown(true, false);
    cards.setTitle("In which formats");
    name.setTitle("Name");
    for (auto *c : std::initializer_list<juce::Component *>{&filter, &sourceView, &throughMix, &dry, &returnsPrinted,
                                                           &frozenAsTheyAre, &all, &none, &groupsOnly, &selectedTracks,
                                                           &partView, &tail, &renderAsLoop, &countIn, &cardView,
                                                           &addFormat, &monoBeside, &listFile, &chooseFolder, &name,
                                                           &ifExists})
        addAndMakeVisible(*c);
    for (auto *c : std::initializer_list<juce::Component *>{&cardName, &cardType, &cardRate, &cardDepth, &cardDither,
                                                           &cardLoudness, &cardPeak, &cardDone, &cardRemove})
        addChildComponent(*c);
    ifExists.addItem("Add a number", 1);
    ifExists.addItem("Stop", 2);
    ifExists.setTitle("If a file exists");
    // Column 1: the ticks and how each line is taken.
    sourceList.onToggle = [this](std::size_t line, bool on) {
        if (!batch_ || line >= shownSources_.size())
            return;
        const auto id = tracks_[shownSources_[line]].id;
        auto &s = batch_->sources;
        s.erase(std::remove(s.begin(), s.end(), id), s.end());
        if (on)
            s.push_back(id);
        fillSources();
        changed();
    };
    const auto choose = [this](auto pick) {
        if (!batch_)
            return;
        batch_->sources.clear();
        for (const auto &t : tracks_)
            if ((t.hasAudio || t.hardwareMidi) && pick(t))
                batch_->sources.push_back(t.id);
        fillSources();
        changed();
    };
    all.onClick = [choose] { choose([](const ExportTrack &) { return true; }); };
    none.onClick = [choose] { choose([](const ExportTrack &) { return false; }); };
    groupsOnly.onClick = [choose] { choose([](const ExportTrack &t) { return t.kind == "group"; }); };
    selectedTracks.onClick = [choose] { choose([](const ExportTrack &t) { return t.selected; }); };
    const auto toggled = [this](juce::ToggleButton &button, bool ExportBatch::*field) {
        button.onClick = [this, &button, field] {
            if (batch_)
                batch_->*field = button.getToggleState();
            changed();
        };
    };
    toggled(throughMix, &ExportBatch::throughMix);
    toggled(dry, &ExportBatch::dry);
    toggled(returnsPrinted, &ExportBatch::returnsPrinted);
    toggled(frozenAsTheyAre, &ExportBatch::frozenAsTheyAre);
    toggled(countIn, &ExportBatch::countIn);
    toggled(monoBeside, &ExportBatch::monoBeside);
    toggled(listFile, &ExportBatch::listFile);
    // Column 2.
    partList.onToggle = [this](std::size_t line, bool on) {
        if (!batch_)
            return;
        // The lines are the parts in order, with the heading "Between locators" before the locators' own.
        std::size_t part = 0;
        for (std::size_t i = 0; i < line; ++i)
            if (!partList.lines()[i].heading)
                ++part;
        if (part < batch_->parts.size())
            batch_->parts[part].on = on;
        fillParts();
        changed();
    };
    // Column 3.
    cards.onToggle = [this](std::size_t i) {
        if (batch_ && i < batch_->formats.size()) {
            batch_->formats[i].on = !batch_->formats[i].on;
            fillFormats();
            changed();
        }
    };
    cards.onEdit = [this](std::size_t i) { edit(static_cast<int>(i)); };
    addFormat.onClick = [this] {
        if (!batch_)
            return;
        ExportFormat f;
        f.name = defaultExportFormatName(f);
        batch_->formats.push_back(f);
        fillFormats();
        edit(static_cast<int>(batch_->formats.size()) - 1);
        changed();
    };
    for (const int r : kExportSampleRates)
        cardRate.addItem(juce::String(r) + " Hz", r);
    cardRate.addItem("The project's", 1);
    for (std::size_t i = 0; i < kExportDithers.size(); ++i)
        cardDither.addItem(kExportDithers[i], static_cast<int>(i) + 1);
    cardLoudness.addItem("Off  (as it plays)", 1);
    cardLoudness.addItem("Peak at 0 dB  (Normalize)", 2);
    for (std::size_t i = 0; i < kExportLoudnessTargets.size(); ++i)
        cardLoudness.addItem(juce::String(static_cast<int>(kExportLoudnessTargets[i])) + " LUFS", static_cast<int>(i) + 3);
    const auto cardChanged = [this] {
        readCard();
        changed();
    };
    cardName.onTextChange = cardChanged;
    cardPeak.onTextChange = cardChanged;
    cardType.onChange = cardChanged;
    cardDepth.onChange = cardChanged;
    for (auto *box : {&cardRate, &cardDither, &cardLoudness})
        box->onChange = cardChanged;
    cardName.setTitle("Format name");
    cardPeak.setTitle("True peak ceiling");
    cardType.setTitle("File type");
    cardDepth.setTitle("Bit depth");
    cardRate.setTitle("Sample rate");
    cardDither.setTitle("Dither");
    cardLoudness.setTitle("Loudness");
    cardDone.onClick = [this] { edit(-1); };
    cardRemove.onClick = [this] {
        if (batch_ && editing_ >= 0 && editing_ < static_cast<int>(batch_->formats.size()))
            batch_->formats.erase(batch_->formats.begin() + editing_);
        edit(-1);
        changed();
    };
    // Column 4.
    chooseFolder.onClick = [this] {
        if (onChooseFolder)
            onChooseFolder();
    };
    name.onChange = [this] {
        if (batch_)
            batch_->pattern = name.pattern();
        changed();
    };
    ifExists.onChange = [this] {
        if (batch_)
            batch_->addNumber = ifExists.getSelectedId() != 2;
        changed();
    };
}
void ExportAdvanced::setUp(ExportBatch *batch, std::vector<ExportTrack> tracks, std::vector<textproj::Meter> meters,
                           const ExportSurroundings &around) {
    batch_ = batch;
    tracks_ = std::move(tracks);
    meters_ = std::move(meters);
    around_ = around;
    throughMix.setToggleState(batch_->throughMix, juce::dontSendNotification);
    dry.setToggleState(batch_->dry, juce::dontSendNotification);
    returnsPrinted.setToggleState(batch_->returnsPrinted, juce::dontSendNotification);
    frozenAsTheyAre.setToggleState(batch_->frozenAsTheyAre, juce::dontSendNotification);
    countIn.setToggleState(batch_->countIn, juce::dontSendNotification);
    monoBeside.setToggleState(batch_->monoBeside, juce::dontSendNotification);
    listFile.setToggleState(batch_->listFile, juce::dontSendNotification);
    ifExists.setSelectedId(batch_->addNumber ? 1 : 2, juce::dontSendNotification);
    name.setPattern(batch_->pattern);
    fillSources();
    fillParts();
    fillFormats();
    edit(-1); // a card open in the editor is the old batch's
}
void ExportAdvanced::fillSources() {
    // The lines the filter keeps: a word of the name, the kind ("group", "MIDI"...), or a colour's name.
    const auto words = juce::StringArray::fromTokens(filter.getText().toLowerCase(), true);
    std::vector<ExportTickList::Line> lines;
    shownSources_.clear();
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        const auto &t = tracks_[i];
        const auto label = utf8(t.name), kind = kindLabel(t);
        bool keep = true;
        for (const auto &word : words)
            keep = keep && (label.toLowerCase().contains(word) || kind.toLowerCase().contains(word) ||
                            juce::Colour(t.colour).toDisplayString(false).toLowerCase().contains(word));
        if (!keep)
            continue;
        ExportTickList::Line line;
        line.id = t.id;
        line.label = label;
        line.note = kind;
        line.swatch = juce::Colour(t.colour);
        line.depth = words.isEmpty() ? t.depth : 0;
        line.on = batch_ && std::find(batch_->sources.begin(), batch_->sources.end(), t.id) != batch_->sources.end();
        // A line with nothing to render cannot be ticked (a ticked one can still be unticked); one that plays
        // through a hardware MIDI output can, and is then named and left out under Before it starts.
        line.enabled = t.hasAudio || t.hardwareMidi || line.on;
        line.why = t.hasAudio || t.hardwareMidi ? juce::String()
                                                : juce::String("It has no audio to export: its devices make MIDI only.");
        lines.push_back(line);
        shownSources_.push_back(i);
    }
    sourceList.setSize(std::max(0, sourceView.getMaximumVisibleWidth()), sourceList.getHeight());
    sourceList.setLines(std::move(lines));
}
void ExportAdvanced::fillParts() {
    std::vector<ExportTickList::Line> lines;
    if (!batch_)
        return partList.setLines({});
    bool betweenShown = false;
    for (std::size_t i = 0; i < batch_->parts.size(); ++i) {
        const auto &p = batch_->parts[i];
        // The first three are the song's own ranges; the rest are between locators.
        if (i >= 3 && !betweenShown) {
            ExportTickList::Line heading;
            heading.label = "Between locators";
            heading.heading = true;
            lines.push_back(heading);
            betweenShown = true;
        }
        ExportTickList::Line line;
        line.label = utf8(p.name);
        line.on = p.on;
        line.enabled = p.length > 0;
        line.start = p.length > 0 ? position(p.start, meters_) : juce::String(juce::CharPointer_UTF8("\xe2\x80\x94"));
        if (p.length > 0 && around_.secondsAt)
            line.note = durationText(around_.secondsAt(p.start + p.length) - around_.secondsAt(p.start));
        lines.push_back(line);
    }
    partList.setSize(std::max(0, partView.getMaximumVisibleWidth()), partList.getHeight());
    partList.setLines(std::move(lines));
    // The switches follow the list's height.
    if (partView.getHeight() != partsHeight() && !getBounds().isEmpty()) {
        const int x2 = kColumn2 - kColumn1;
        partView.setBounds(x2 + 12, 56, kWidth2 - 24, partsHeight());
        int y = 56 + partsHeight() + 24;
        for (auto *toggle : {&tail, &renderAsLoop, &countIn}) {
            toggle->setBounds(x2 + 12, y - 3, kWidth2 - 20, 20);
            y += 22;
        }
        repaint();
    }
}
void ExportAdvanced::fillFormats() {
    if (!batch_)
        return;
    cards.setSize(std::max(0, cardView.getMaximumVisibleWidth()), cards.getHeight());
    cards.setFormats(batch_->formats, batch_->projectRate);
}
void ExportAdvanced::edit(int card) {
    // The card being edited takes the cards' place in the column; Done or Remove gives it back.
    editing_ = batch_ && card >= 0 && card < static_cast<int>(batch_->formats.size()) ? card : -1;
    const bool open = editing_ >= 0;
    for (auto *c : std::initializer_list<juce::Component *>{&cardName, &cardType, &cardRate, &cardDepth, &cardDither,
                                                           &cardLoudness, &cardPeak, &cardDone, &cardRemove})
        c->setVisible(open);
    for (auto *c : std::initializer_list<juce::Component *>{&cardView, &addFormat, &monoBeside, &listFile})
        c->setVisible(!open);
    if (open) {
        const auto &f = batch_->formats[static_cast<std::size_t>(editing_)];
        cardName.setText(utf8(f.name), false);
        cardName.applyFontToAllText(look::font(look::fontLabel));
        const auto type = std::find(cardType.labels().begin(), cardType.labels().end(), utf8(f.container));
        cardType.setChoice(type == cardType.labels().end() ? -1 : static_cast<int>(type - cardType.labels().begin()));
        cardRate.setSelectedId(f.sampleRate > 0 ? f.sampleRate : 1, juce::dontSendNotification);
        cardDepth.setChoice(f.bitDepth == 16 ? 0 : f.bitDepth == 32 ? 2 : 1);
        int dither = 1;
        for (std::size_t i = 0; i < kExportDithers.size(); ++i)
            if (f.dither == kExportDithers[i])
                dither = static_cast<int>(i) + 1;
        cardDither.setSelectedId(dither, juce::dontSendNotification);
        // The targets offered, and the card's own where the list lacks it (from a preset or Settings).
        cardLoudness.clear(juce::dontSendNotification);
        cardLoudness.addItem("Off  (as it plays)", 1);
        cardLoudness.addItem("Peak at 0 dB  (Normalize)", 2);
        for (std::size_t i = 0; i < kExportLoudnessTargets.size(); ++i)
            cardLoudness.addItem(juce::String(static_cast<int>(kExportLoudnessTargets[i])) + " LUFS", static_cast<int>(i) + 3);
        int level = !f.normalize ? 1 : f.normalization.mode == render::NormalizeMode::Peak ? 2 : 0;
        for (std::size_t i = 0; i < kExportLoudnessTargets.size() && level == 0; ++i)
            if (std::abs(kExportLoudnessTargets[i] - f.normalization.targetLufs) < 1e-9)
                level = static_cast<int>(i) + 3;
        if (level == 0) {
            level = kOwnTarget;
            cardLoudness.addItem(juce::String(f.normalization.targetLufs, 1) + " LUFS", kOwnTarget);
        }
        cardLoudness.setSelectedId(level, juce::dontSendNotification);
        cardPeak.setText(juce::String(f.normalization.truePeakCeilingDb, 1) + " dBTP", false);
        cardShownPeak_ = cardPeak.getText();
        cardExactPeak_ = f.normalization.truePeakCeilingDb;
        cardPeak.applyFontToAllText(look::font(look::fontLabel));
        setExportEncodingChoices(cardDepth, cardRate, cardDither, cardLoudness, f.container == "MP3",
                                 f.container == "FLAC", f.bitDepth, batch_->projectRate, true);
        cardPeak.setEnabled(f.container != "MP3" && f.normalize && f.normalization.mode == render::NormalizeMode::Loudness);
    } else
        fillFormats();
    resized();
    repaint();
}
void ExportAdvanced::readCard() {
    if (!batch_ || editing_ < 0 || editing_ >= static_cast<int>(batch_->formats.size()))
        return;
    auto &f = batch_->formats[static_cast<std::size_t>(editing_)];
    const auto enteredName = cardName.getText().toStdString();
    const bool followFormat = enteredName == f.name && f.name == defaultExportFormatName(f);
    if (cardType.choice() >= 0)
        f.container = cardType.labels()[cardType.choice()].toStdString();
    f.sampleRate = cardRate.getSelectedId() > 1 ? cardRate.getSelectedId() : 0;
    if (cardDepth.choice() >= 0)
        f.bitDepth = kExportBitDepths[static_cast<std::size_t>(cardDepth.choice())];
    f.name = followFormat ? defaultExportFormatName(f) : enteredName;
    if (f.name != enteredName) {
        cardName.setText(utf8(f.name), false);
        cardName.applyFontToAllText(look::font(look::fontLabel));
    }
    f.dither = cardDither.getText().toStdString();
    const int level = cardLoudness.getSelectedId();
    f.normalize = level >= 2;
    if (level == 2)
        f.normalization.mode = render::NormalizeMode::Peak;
    else if (level == kOwnTarget)
        f.normalization.mode = render::NormalizeMode::Loudness; // the card's own target, kept
    else if (level >= 3 && static_cast<std::size_t>(level - 3) < kExportLoudnessTargets.size()) {
        f.normalization.mode = render::NormalizeMode::Loudness;
        f.normalization.targetLufs = kExportLoudnessTargets[static_cast<std::size_t>(level - 3)];
    }
    // The ceiling as typed; one that is no level the renderer takes is kept as typed and refused by the card's
    // reason (exportFormatRefusal), never left at its old value without a word.
    auto raw = cardPeak.getText().trim();
    for (const char *unit : {"dBTP", "dB"})
        if (raw.endsWithIgnoreCase(unit)) {
            raw = raw.dropLastCharacters(static_cast<int>(std::string_view(unit).size())).trimEnd();
            break;
        }
    if (cardPeak.getText() == cardShownPeak_)
        f.normalization.truePeakCeilingDb = cardExactPeak_;
    else {
        const auto ceiling = valueNumber(raw);
        f.normalization.truePeakCeilingDb = ceiling ? *ceiling : kNoCeiling;
    }
    setExportEncodingChoices(cardDepth, cardRate, cardDither, cardLoudness, f.container == "MP3",
                                 f.container == "FLAC", f.bitDepth, batch_->projectRate, true);
    cardPeak.setEnabled(f.container != "MP3" && f.normalize && f.normalization.mode == render::NormalizeMode::Loudness);
}
void ExportAdvanced::changed() {
    if (onChange)
        onChange();
    repaint();
}
void ExportAdvanced::refresh(const std::vector<std::string> &refusals, const std::vector<std::string> &notes) {
    refusals_ = refusals;
    notes_ = notes;
    repaint();
}
std::vector<std::pair<juce::String, juce::String>> ExportAdvanced::preview(std::size_t limit) const {
    // The names as the files take them (the renderer's own resolution of the page's names), with their sizes.
    std::vector<std::pair<juce::String, juce::String>> files;
    if (!batch_)
        return files;
    const auto names = exportBatchFileNames(*batch_, exportTempoText(around_), nullptr);
    std::size_t at = 0;
    for (std::size_t s1 = 0; s1 < exportSourcesOn(*batch_).size(); ++s1)
        for (const auto *part : exportPartsOn(*batch_))
            for (const auto *format : exportFormatsOn(*batch_)) {
                if (files.size() >= limit || at >= names.size())
                    return files;
                const double seconds =
                    around_.secondsAt ? around_.secondsAt(part->start + part->length) - around_.secondsAt(part->start) : 0;
                files.emplace_back(utf8(names[at++]),
                                   seconds > 0 ? sizeText(fileBytes(*format, seconds, batch_->projectRate)) : juce::String());
            }
    return files;
}
juce::String ExportAdvanced::countText() const {
    if (!batch_)
        return {};
    const auto files = exportFileCount(*batch_);
    juce::String text = juce::String(static_cast<int>(files)) + (files == 1 ? " file" : " files");
    if (!around_.secondsAt || files == 0)
        return text;
    double bytes = 0;
    for (const auto *part : exportPartsOn(*batch_)) {
        const double seconds = around_.secondsAt(part->start + part->length) - around_.secondsAt(part->start);
        for (const auto *format : exportFormatsOn(*batch_))
            bytes += fileBytes(*format, seconds, batch_->projectRate) * static_cast<double>(exportSourcesOn(*batch_).size());
    }
    return text + dot + "about " + sizeText(bytes);
}
juce::String ExportAdvanced::factorText() const {
    if (!batch_)
        return {};
    const auto plural = [](std::size_t n, const char *word) {
        return juce::String(static_cast<int>(n)) + " " + word + (n == 1 ? "" : "s");
    };
    return plural(exportSourcesOn(*batch_).size(), "source") + juce::String::fromUTF8(" \xc3\x97 ") +
           plural(exportPartsOn(*batch_).size(), "part") + juce::String::fromUTF8(" \xc3\x97 ") +
           plural(exportFormatsOn(*batch_).size(), "format");
}
juce::String ExportAdvanced::folderText() const {
    if (!batch_ || batch_->folder.empty())
        return {};
    const auto from = around_.songFolder.parent_path();
    const auto relative = from.empty() ? std::filesystem::path{} : batch_->folder.lexically_relative(from);
    const auto &shown = relative.empty() || *relative.begin() == ".." ? batch_->folder : relative;
    juce::StringArray parts;
    for (const auto &part : shown)
        if (!part.empty() && part != shown.root_name() && part != shown.root_directory())
            parts.add(utf8(media::pathUtf8(part)));
    return parts.joinIntoString(" / ");
}
int ExportAdvanced::partsHeight() const {
    return std::min(partList.contentHeight(), 13 * ExportTickList::kPitch);
}
void ExportAdvanced::resized() {
    // The component's own top left is column 1's: the columns' top, 16 from the page's left.
    const int top = 0;
    // Column 1 (420 wide): the filter, the list, the four switches and the four buttons.
    const int x1 = 0, w1 = kWidth1;
    filter.setBounds(x1 + 12, top + 48, w1 - 24, 24);
    sourceView.setBounds(x1 + 12, top + 84, w1 - 24, 13 * ExportTickList::kPitch);
    int y = top + 84 + 13 * ExportTickList::kPitch + 20;
    for (auto *toggle : {&throughMix, &dry, &returnsPrinted, &frozenAsTheyAre}) {
        toggle->setBounds(x1 + 12, y - 3, w1 - 20, 20);
        y += 22;
    }
    const int buttons = top + kHeight - 34;
    all.setBounds(x1 + 12, buttons, 76, 22);
    none.setBounds(x1 + 94, buttons, 76, 22);
    groupsOnly.setBounds(x1 + 176, buttons, 110, 22);
    selectedTracks.setBounds(x1 + 292, buttons, 116, 22);
    // Column 2 (x 452, 380 wide).
    const int x2 = kColumn2 - kColumn1, w2 = kWidth2;
    // The parts, then (as the sheet draws them) the line and the switches right under them.
    partView.setBounds(x2 + 12, top + 56, w2 - 24, partsHeight());
    y = top + 56 + partsHeight() + 24;
    for (auto *toggle : {&tail, &renderAsLoop, &countIn}) {
        toggle->setBounds(x2 + 12, y - 3, w2 - 20, 20);
        y += 22;
    }
    // Column 3 (x 848, 400 wide): four cards in view, then + Add a format and Also write.
    const int x3 = kColumn3 - kColumn1, w3 = kWidth3;
    cardView.setBounds(x3 + 12, top + 52, w3 - 24, 4 * ExportFormatCards::kPitch);
    addFormat.setBounds(x3 + 12, top + 52 + 4 * ExportFormatCards::kPitch + 2, 140, 24);
    y = top + 52 + 4 * ExportFormatCards::kPitch + 58;
    for (auto *toggle : {&monoBeside, &listFile}) {
        toggle->setBounds(x3 + 12, y - 3, w3 - 20, 20);
        y += 22;
    }
    // The card being edited: its rows as the Simple page's (28 apart, controls 250 by 20).
    y = top + 52;
    const int cx = x3 + w3 - 12 - 230, cw = 230;
    for (auto *c : std::initializer_list<juce::Component *>{&cardName, &cardType, &cardRate, &cardDepth, &cardDither,
                                                           &cardLoudness, &cardPeak}) {
        c->setBounds(cx, y, c == &cardPeak ? 120 : cw, 20);
        y += 28;
    }
    cardRemove.setBounds(x3 + 12, y + 8, 92, 26);
    cardDone.setBounds(x3 + w3 - 12 - 92, y + 8, 92, 26);
    // Column 4 (x 1264, to 16 from the right).
    const int x4 = kColumn4 - kColumn1, w4 = columnWidth4();
    chooseFolder.setBounds(x4 + w4 - 92, top + 42, 78, 22);
    name.setBounds(x4 + 70, top + 72, w4 - 84, 46);
    ifExists.setBounds(x4 + 110, top + 126, 170, 22);
    fillSources();
    fillParts();
    fillFormats();
}
void ExportAdvanced::paint(juce::Graphics &g) {
    const auto column = [&](int x, int w) {
        g.setColour(columnFill());
        g.fillRoundedRectangle(static_cast<float>(x), 0.f, static_cast<float>(w), static_cast<float>(kHeight), look::radiusPanel);
    };
    const int x2 = kColumn2 - kColumn1, x3 = kColumn3 - kColumn1, x4 = kColumn4 - kColumn1, w4 = columnWidth4();
    column(0, kWidth1);
    column(x2, kWidth2);
    column(x3, kWidth3);
    column(x4, w4);
    head(g, 12, 22, kWidth1 - 24, "WHAT TO EXPORT", "One file for each ticked line.");
    head(g, x2 + 12, 22, kWidth2 - 24, "WHICH PARTS OF THE SONG", "One file for each ticked part.");
    head(g, x3 + 12, 22, kWidth3 - 24, editing_ >= 0 ? "EDIT A FORMAT" : "IN WHICH FORMATS",
         editing_ >= 0 ? "" : "One file for each format.");
    head(g, x4 + 12, 22, w4 - 24, "NAMES, AND WHAT WILL BE WRITTEN", "");
    // The lines between a list and its switches.
    g.setColour(look::outline);
    const int under1 = 84 + 13 * ExportTickList::kPitch + 6, under2 = 56 + partsHeight() + 8;
    g.drawHorizontalLine(under1, 12.f, static_cast<float>(kWidth1 - 12));
    g.drawHorizontalLine(under2, static_cast<float>(x2 + 12), static_cast<float>(x2 + kWidth2 - 12));
    g.setFont(look::font(look::fontCaption));
    g.setColour(look::textFaint);
    g.drawText("Locators are made in the Arrangement; a part runs to the next one.", x2 + 14, kHeight - 26, kWidth2 - 28, 14,
               juce::Justification::centredLeft, true);
    if (editing_ < 0) {
        g.setFont(look::font(look::fontCaption, true));
        g.drawText("Also write", x3 + 14, 52 + 4 * ExportFormatCards::kPitch + 34, 200, 14, juce::Justification::centredLeft, false);
    } else {
        // The card's labels, beside its controls.
        g.setFont(look::font(look::fontBody));
        g.setColour(labelColour());
        int y = 52;
        for (const char *label : {"Name", "File type", "Sample rate", "Bit depth", "Dither", "Loudness", "True peak ceiling"}) {
            g.drawText(label, x3 + 14, y, 140, 20, juce::Justification::centredLeft, true);
            y += 28;
        }
    }
    // Column 4: the folder, the name, what happens if a file exists, and what will be written.
    g.setFont(look::font(look::fontLabel));
    g.setColour(look::textDim);
    g.drawText("Folder", x4 + 14, 46, 54, 16, juce::Justification::centredLeft, false);
    g.drawText("Name", x4 + 14, 76, 54, 16, juce::Justification::centredLeft, false);
    g.drawText("If a file exists", x4 + 14, 129, 96, 16, juce::Justification::centredLeft, false);
    const juce::Rectangle<float> well(static_cast<float>(x4 + 70), 42.f, static_cast<float>(w4 - 170), 22.f);
    g.setColour(look::boxFill);
    g.fillRoundedRectangle(well, look::radiusBox);
    g.setColour(look::boxEdge);
    g.drawRoundedRectangle(well.reduced(0.5f), look::radiusBox, 1.f);
    g.setColour(look::text);
    g.drawFittedText(folderText(), well.reduced(8, 0).toNearestInt(), juce::Justification::centredLeft, 1, 0.9f);
    g.setColour(look::outline);
    g.drawHorizontalLine(160, static_cast<float>(x4 + 12), static_cast<float>(x4 + w4 - 12));
    g.setFont(look::font(look::fontBody, true));
    g.setColour(look::text);
    g.drawText(countText(), x4 + 14, 170, w4 - 200, 16, juce::Justification::centredLeft, true);
    g.setFont(look::font(look::fontCaption));
    g.setColour(look::textFaint);
    g.drawText(factorText(), x4 + w4 - 220, 170, 206, 16, juce::Justification::centredRight, true);
    // The files, as many as fit above "Before it starts".
    std::vector<const std::string *> lines;
    for (const auto *list : {&refusals_, &notes_})
        for (const auto &line : *list)
            lines.push_back(&line);
    const int shownLines = static_cast<int>(std::min<std::size_t>(lines.size(), 4));
    const int boxHeight = lines.empty() ? 0 : 36 + 18 * shownLines;
    const int listBottom = kHeight - 12 - (boxHeight > 0 ? boxHeight + 10 : 0);
    const auto rows = static_cast<std::size_t>(std::max(0, (listBottom - 196 - 20) / 21));
    const auto files = preview(rows);
    const auto total = batch_ ? exportFileCount(*batch_) : 0;
    int y = 196;
    for (std::size_t i = 0; i < files.size(); ++i) {
        g.setColour(i % 2 ? look::panel.interpolatedWith(columnFill(), 0.6f) : look::panel.interpolatedWith(columnFill(), 0.3f));
        g.fillRoundedRectangle(static_cast<float>(x4 + 12), static_cast<float>(y), static_cast<float>(w4 - 24), 20.f, 3.f);
        g.setFont(look::font(look::fontCaption));
        g.setColour(labelColour());
        g.drawText(files[i].first, x4 + 20, y + 2, w4 - 110, 16, juce::Justification::centredLeft, true);
        g.setFont(look::font(look::fontSmall));
        g.setColour(look::textFaint);
        g.drawText(files[i].second, x4 + w4 - 100, y + 2, 80, 16, juce::Justification::centredRight, false);
        y += 21;
    }
    if (total > files.size()) {
        g.setFont(look::font(look::fontCaption));
        g.setColour(look::textFaint);
        g.drawText(juce::String::fromUTF8("\xe2\x80\xa6 and ") + juce::String(static_cast<int>(total - files.size())) + " more",
                   x4 + 20, y + 2, w4 - 40, 16, juce::Justification::centredLeft, false);
    }
    if (boxHeight > 0) {
        const juce::Rectangle<float> box(static_cast<float>(x4 + 12), static_cast<float>(kHeight - 12 - boxHeight),
                                         static_cast<float>(w4 - 24), static_cast<float>(boxHeight));
        g.setColour(look::panel.interpolatedWith(look::accent, 0.08f).darker(0.15f));
        g.fillRoundedRectangle(box, look::radiusPanel);
        g.setColour(look::panel.interpolatedWith(look::accent, 0.3f));
        g.drawRoundedRectangle(box.reduced(0.5f), look::radiusPanel, 1.f);
        g.setColour(look::accent.interpolatedWith(look::text, 0.5f));
        g.setFont(look::font(look::fontLabel, true));
        g.drawText("Before it starts", box.toNearestInt().getX() + 10, box.toNearestInt().getY() + 6, 200, 16,
                   juce::Justification::centredLeft, false);
        g.setColour(look::text);
        g.setFont(look::font(look::fontCaption));
        for (int i = 0; i < shownLines; ++i) {
            auto line = juce::String::fromUTF8("\xe2\x80\xa2 ") + utf8(*lines[static_cast<std::size_t>(i)]);
            if (i == 3 && lines.size() > 4)
                line << " (and " << juce::String(static_cast<int>(lines.size()) - 4) << " more)";
            g.drawFittedText(line, box.toNearestInt().getX() + 10, box.toNearestInt().getY() + 24 + 18 * i,
                             box.toNearestInt().getWidth() - 20, 16, juce::Justification::centredLeft, 1, 0.85f);
        }
    }
}
} // namespace adi::ui
