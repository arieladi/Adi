// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_export.hpp"
#include "adi/ui/export_presets.hpp"
#include "ui_export_advanced.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "ui_controls.hpp"
#include "ui_controlbar.hpp"
#include "ui_look.hpp"
#include "ui_place.hpp"
#include "ui_value_entry.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string_view>
namespace adi::ui {
namespace {
void fill(juce::ComboBox &box, const std::vector<juce::String> &items, int current) {
    box.clear(juce::dontSendNotification);
    for (std::size_t i = 0; i < items.size(); ++i)
        box.addItem(items[i], static_cast<int>(i) + 1);
    box.setSelectedId(current + 1, juce::dontSendNotification);
}
juce::String utf8(const std::string &text) { return juce::String::fromUTF8(text.c_str()); }
juce::String fileName(const std::filesystem::path &path) { return utf8(media::pathUtf8(path.filename())); }
// "0:32", "3:12", "1:02:05".
juce::String duration(double seconds) {
    const auto total = static_cast<long long>(std::llround(std::max(0.0, seconds)));
    const auto h = total / 3600, m = total / 60 % 60, s = total % 60;
    char text[32];
    if (h > 0)
        std::snprintf(text, sizeof text, "%lld:%02lld:%02lld", h, m, s);
    else
        std::snprintf(text, sizeof text, "%lld:%02lld", m, s);
    return text;
}
// "9.2 MB", "86 MB", "1.9 GB" (decimal units).
juce::String size(double bytes) {
    const double mb = bytes / 1e6;
    if (mb >= 1000)
        return juce::String(mb / 1000, 1) + " GB";
    if (mb >= 10)
        return juce::String(static_cast<long long>(std::llround(mb))) + " MB";
    return juce::String(mb, 1) + " MB";
}
juce::String rate(double hz) {
    const double khz = hz / 1000;
    return (std::abs(khz - std::round(khz)) < 1e-6 ? juce::String(static_cast<int>(std::round(khz)))
                                                    : juce::String(khz, 1)) +
           " kHz";
}
juce::String depth(int bits) { return bits == 32 ? juce::String("32 bit float") : juce::String(bits) + " bit"; }
juce::String plural(std::int64_t n, const char *one) { return juce::String(n) + " " + one + (n == 1 ? "" : "s"); }
// A length in the song as words: "16 bars", "1 bar 2 beats".
juce::String bars(const BarPosition &span) {
    juce::String text;
    if (span.bar > 0 || (span.beat == 0 && span.sixteenth == 0))
        text = plural(span.bar, "bar");
    if (span.beat > 0)
        text << (text.isEmpty() ? "" : " ") << plural(span.beat, "beat");
    if (span.sixteenth > 0)
        text << (text.isEmpty() ? "" : " ") << plural(span.sixteenth, "sixteenth");
    return text;
}
const char *suffixOf(int type) {
    static constexpr const char *suffixes[] = {".wav", ".aiff", ".flac", ".mp3"};
    return type >= 0 && type < 4 ? suffixes[type] : ".wav";
}
// The caution box's colours (the sheet's amber over the panel), from the theme so a light one keeps them apart.
juce::Colour cautionFill() { return look::panel.interpolatedWith(look::accent, 0.08f).darker(0.15f); }
juce::Colour cautionEdge() { return look::panel.interpolatedWith(look::accent, 0.3f); }
juce::Colour cautionHead() { return look::accent.interpolatedWith(look::text, 0.5f); }
// A row's label: between the theme's text and its dim text, as the sheet's #bdbdbd.
juce::Colour labelColour() { return look::text.interpolatedWith(look::textDim, 0.35f); }
juce::Font headFont() {
    auto font = look::font(look::fontCaption, true);
    font.setExtraKerningFactor(0.08f);
    return font;
}
} // namespace
ExportCompletion exportCompletion(const std::vector<render::Entry> &entries, bool cancelled) {
    std::size_t succeeded = 0;
    std::uintmax_t bytes = 0;
    for (const auto &entry : entries)
        if (entry.result.state == render::JobState::Completed && !entry.result.output.empty()) {
            ++succeeded;
            std::error_code error;
            const auto onDisk = std::filesystem::file_size(entry.result.output, error);
            if (!error)
                bytes += onDisk;
        }
    if (!entries.empty() && succeeded == entries.size()) {
        const auto &first = entries.front();
        ExportCompletion done;
        done.output = first.result.output;
        done.message = "Exported " + media::pathUtf8(done.output.filename());
        if (succeeded > 1)
            done.message += " and " + std::to_string(succeeded - 1) + " more";
        done.message += ".";
        done.files = succeeded;
        done.bytes = bytes;
        done.sampleRate = first.job.session.sampleRate;
        if (done.sampleRate > 0)
            done.seconds = static_cast<double>(first.result.framesWritten) / done.sampleRate;
        done.bitDepth = first.job.container == render::PcmContainer::Mp3 ? 0 : first.job.encoding.format == audio::WavFormat::Pcm16   ? 16
                        : first.job.encoding.format == audio::WavFormat::Float32 ? 32
                                                                                 : 24;
        // The level as written: measured after a target, or the source's moved by the gain applied.
        if (const auto &report = first.result.normalization) {
            const auto moved = [&](const std::optional<double> &out, const std::optional<double> &in) {
                return out ? out : in ? std::optional<double>(*in + report->appliedGainDb) : std::nullopt;
            };
            done.peakDb = moved(report->outputTruePeakDb, report->sourceTruePeakDb);
            done.lufs = moved(report->outputLufs, report->sourceLufs);
        }
        return done;
    }
    const auto failed = std::find_if(entries.begin(), entries.end(), [](const auto &entry) {
        return entry.result.state == render::JobState::Failed;
    });
    auto message = cancelled ? "The export was cancelled."
                             : "The export failed: " + (failed == entries.end() ? std::string("no output") : failed->result.error);
    if (succeeded > 0)
        message += " " + std::to_string(succeeded) + " tracks were exported.";
    ExportCompletion ended;
    ended.message = std::move(message);
    return ended;
}
std::string exportListText(const std::vector<render::Entry> &entries, const render::RunReport &run,
                           const std::filesystem::path &song) {
    std::string text = "Exported from " + media::pathUtf8(song) + "\n";
    for (const auto &entry : entries) {
        if (entry.result.output.empty())
            continue;
        text += "\n" + media::pathUtf8(entry.result.output.filename());
        if (const auto &snap = entry.result.snapshot) {
            text += "\n  source: " + (snap->names.track.empty() ? std::string("track ") + std::to_string(snap->source.trackId)
                                                                : snap->names.track);
            text += snap->source.tap == engine::OfflineTap::PreFader ? " (before its fader)" : " (after its fader)";
            text += "\n  samples " + std::to_string(snap->beginSample) + " to " + std::to_string(snap->endSample) + " at " +
                    std::to_string(static_cast<long long>(snap->sampleRate)) + " Hz";
            text += "\n  the song's state: journal head " + std::to_string(snap->journalHead);
        }
        text += "\n";
    }
    try {
        // Run members capture the render before the batch moves it to its final name.
        auto delivered = run;
        std::map<render::JobId, const render::Entry*> byId;
        for (const auto &entry : entries)
            if (!entry.result.output.empty()) byId.emplace(entry.id, &entry);
        for (auto &member : delivered.members) {
            const auto at = byId.find(member.id);
            if (at == byId.end()) continue;
            const auto &entry = *at->second;
            if (member.job) member.job->directory = entry.job.directory;
            if (member.result) {
                member.result->output = entry.result.output;
                member.result->publication = entry.result.publication;
            }
        }
        text += "\nThe run, for a machine:\n" + render::serializeRunManifest(delivered) + "\n";
    } catch (const std::exception &) {
    }
    return text;
}
std::filesystem::path writeExportList(const std::filesystem::path &folder, const std::string &songName,
                                      const std::string &text, std::string &error) {
    namespace fs = std::filesystem;
    error.clear();
    std::string stem;
    try {
        if (!songName.empty()) stem = render::resolveName(literalTemplate(songName), {});
    } catch (const std::exception &) {
    }
    const auto base = (stem.empty() ? std::string("Export") : stem) + " - what was exported";
    struct Stage {
        fs::path directory, file;
        ~Stage() {
            std::error_code ignored;
            if (!file.empty()) fs::remove(file, ignored);
            if (!directory.empty()) fs::remove(directory, ignored);
        }
    } stage;
    static std::atomic<unsigned long long> sequence{0};
    const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        auto candidate = folder / (".adi-export-list-" + stamp + "-" +
                                   std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)));
        std::error_code ec;
        if (fs::create_directory(candidate, ec)) {
            stage.directory = std::move(candidate);
            break;
        }
        if (ec && ec != std::errc::file_exists) break;
    }
    if (stage.directory.empty()) {
        error = "The list of what was exported could not be written.";
        return {};
    }
    stage.file = stage.directory / "list.txt";
    std::ofstream out(stage.file, std::ios::binary);
    out << text;
    out.close();
    if (!out) {
        error = "The list of what was exported could not be written.";
        return {};
    }
    for (int n = 1; n <= 999; ++n) {
        const auto leaf = n == 1 ? base + ".txt" : base + " (" + std::to_string(n) + ").txt";
        const auto file = folder / media::pathFromUtf8(leaf);
        std::error_code ec;
        if (fs::symlink_status(file, ec).type() != fs::file_type::not_found && !ec) continue;
        const auto published = media::publishFile(stage.file, file, {}, media::PublishPolicy::VerifiedCopyFallback);
        if (published.status == media::PublishStatus::published) return file;
        if (published.status == media::PublishStatus::exists) continue;
        error = "The list of what was exported could not be written: " + published.error;
        return {};
    }
    error = "Too many export lists are already in this folder.";
    return {};
}
std::function<std::string(std::int64_t)> exportTempoText(const ExportSurroundings &around) {
    if (!around.tempoAt)
        return {};
    return [tempoAt = around.tempoAt](std::int64_t tick) { return textproj::renderF64(tempoAt(tick)); };
}
// --- OneOfChoice -------------------------------------------------------------------------------------------
OneOfChoice::OneOfChoice(juce::StringArray labels)
    : labels_(std::move(labels)), enabled_(static_cast<std::size_t>(labels_.size()), true) {
    setWantsKeyboardFocus(true);
}
void OneOfChoice::setChoice(int index, juce::NotificationType notification) {
    if (index < -1 || index >= labels_.size() || index == choice_)
        return;
    choice_ = index;
    repaint();
    if (notification != juce::dontSendNotification && onChange)
        onChange();
}
void OneOfChoice::setItemEnabled(int index, bool enabled) {
    if (index >= 0 && index < labels_.size() && enabled_[static_cast<std::size_t>(index)] != enabled) {
        enabled_[static_cast<std::size_t>(index)] = enabled;
        repaint();
    }
}
bool OneOfChoice::isItemEnabled(int index) const {
    return index >= 0 && index < labels_.size() && enabled_[static_cast<std::size_t>(index)];
}
void OneOfChoice::paint(juce::Graphics &g) {
    // The sheet's one-of: equal cells in a group, the chosen one lit; a choice that cannot be made is faint.
    const auto r = getLocalBounds().toFloat();
    controls::group(g, r);
    g.setFont(look::font(look::fontCaption, true));
    for (int i = 0; i < labels_.size(); ++i) {
        const auto cell = controls::oneOfCell(r, labels_.size(), i);
        const bool lit = i == choice_;
        if (lit) {
            g.setColour(isEnabled() ? look::accent : look::accent.withMultipliedAlpha(0.5f));
            g.fillRoundedRectangle(cell.reduced(2.f), std::min(look::radiusBox, cell.getHeight() / 2 - 2.f));
        }
        g.setColour(lit ? look::ink : isEnabled() && isItemEnabled(i) ? look::textDim : look::textFaint);
        g.drawText(labels_[i], cell, juce::Justification::centred, true);
    }
}
void OneOfChoice::mouseDown(const juce::MouseEvent &e) {
    if (!isEnabled())
        return;
    for (int i = 0; i < labels_.size(); ++i)
        if (isItemEnabled(i) && controls::oneOfCell(getLocalBounds().toFloat(), labels_.size(), i).contains(e.position))
            setChoice(i, juce::sendNotificationSync);
}
bool OneOfChoice::keyPressed(const juce::KeyPress &key) {
    const int step = key == juce::KeyPress::leftKey ? -1 : key == juce::KeyPress::rightKey ? 1 : 0;
    if (step == 0 || !isEnabled())
        return false;
    for (int i = choice_ + step; i >= 0 && i < labels_.size(); i += step)
        if (isItemEnabled(i)) {
            setChoice(i, juce::sendNotificationSync);
            break;
        }
    return true;
}
// --- ExportPage --------------------------------------------------------------------------------------------
void ExportPage::TimeField::mouseDown(const juce::MouseEvent &e) {
    juce::TextEditor::mouseDown(e);
    primary_ = e.mods.isLeftButtonDown() && !e.mods.isPopupMenu();
    if (!primary_)
        return;
    const auto text = getText();
    const int index = getTextIndexAt(e.getPosition());
    int begin = 0, end = text.indexOfChar('.');
    part_ = 0;
    while (end >= 0 && index > end && part_ < 2) {
        ++part_;
        begin = end + 1;
        end = text.indexOfChar(begin, '.');
    }
    selected_ = {begin, end < 0 ? text.length() : end};
    steps_ = 0;
    original_ = ticks();
}
void ExportPage::TimeField::mouseDrag(const juce::MouseEvent &e) {
    if (!primary_)
        return juce::TextEditor::mouseDrag(e);
    const int steps = -e.getDistanceFromDragStartY() / 4;
    if (steps != steps_) {
        steps_ = steps;
        adjust(original_, part_, steps);
    }
}
void ExportPage::TimeField::mouseUp(const juce::MouseEvent &e) {
    if (primary_)
        mouseDrag(e);
    juce::TextEditor::mouseUp(e);
    if (primary_ && e.mouseWasClicked())
        setHighlightedRegion(selected_);
    primary_ = false;
}
ExportPage::ExportPage(ExportChoices initial, std::vector<ExportTrack> tracks, std::vector<textproj::Meter> meters,
                       ExportSurroundings around)
    : choices_(std::move(initial)), tracks_(std::move(tracks)), meters_(std::move(meters)),
      around_(std::move(around)), destination_(around_.destination) {
    // The page draws only what it shows: Live's other choices stay as Live starts them.
    choices_.includeReturnAndMain = choices_.convertToMono = choices_.createAnalysisFile = choices_.video = false;
    if (!around_.song)
        around_.song = ExportRange{choices_.startTicks, choices_.lengthTicks, choices_.songEnd};
    // Source: Main, every track, the selected ones, or one track.
    renderedTrack.addItem("Main", 1);
    renderedTrack.addItem("All Individual Tracks", 2);
    renderedTrack.addItem("Selected Tracks Only", 3);
    renderedTrack.setItemEnabled(3, std::any_of(tracks_.begin(), tracks_.end(), [](const ExportTrack &track) {
        return track.selected && (track.hasAudio || track.hardwareMidi);
    }));
    int currentTrack = choices_.tracks == ExportTracks::All ? 2 : 1;
    if (choices_.tracks == ExportTracks::Selected && renderedTrack.isItemEnabled(3))
        currentTrack = 3;
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
        const auto &track = tracks_[i];
        if (track.id == 0)
            continue;
        const int item = static_cast<int>(i) + 4;
        renderedTrack.addItem(utf8(track.name), item);
        if (choices_.tracks == ExportTracks::One && choices_.track == track.id)
            currentTrack = item;
    }
    renderedTrack.setSelectedId(currentTrack, juce::dontSendNotification);
    // Range, and its start and length. The fields show sixteenths; the range they were filled from is kept
    // exact while they are unchanged, so the song's last part is not cut to a sixteenth.
    for (int which = 0; which < 3; ++which)
        range.setItemEnabled(which, rangeOf(which).has_value());
    setRangeFields({choices_.startTicks, choices_.lengthTicks, choices_.songEnd});
    includeTail.setToggleState(choices_.includeTail, juce::dontSendNotification);
    renderAsLoop.setToggleState(choices_.renderAsLoop, juce::dontSendNotification);
    // File: the type (MP3 is one of them), the rate, the depth, the dither, a mono file too.
    if (choices_.encodeMp3 && !choices_.encodePcm)
        fileType.setChoice(3);
    else
        for (int i = 0; i < 3; ++i)
            if (choices_.fileType == fileType.labels()[i].toStdString())
                fileType.setChoice(i);
    std::vector<int> rates(kExportSampleRates.begin(), kExportSampleRates.end());
    // The project's own rate is always offered, where the list does not hold it (192 kHz, say).
    for (const int own : {choices_.sampleRate, around_.projectRate})
        if (own > 0 && std::find(rates.begin(), rates.end(), own) == rates.end())
            rates.push_back(own);
    std::vector<juce::String> rateItems;
    int currentRate = 0;
    for (std::size_t i = 0; i < rates.size(); ++i) {
        rateItems.push_back(juce::String(rates[i]) + " Hz" + (rates[i] == around_.projectRate ? "  (the project's)" : ""));
        if (rates[i] == choices_.sampleRate)
            currentRate = static_cast<int>(i);
    }
    fill(sampleRate, rateItems, currentRate);
    for (int i = 0; i < 3; ++i)
        if (choices_.bitDepth == kExportBitDepths[static_cast<std::size_t>(i)])
            bitDepth.setChoice(i);
    int currentDither = 0;
    for (std::size_t i = 0; i < kExportDithers.size(); ++i)
        if (choices_.dither == kExportDithers[i])
            currentDither = static_cast<int>(i);
    fill(dither, {kExportDithers.begin(), kExportDithers.end()}, currentDither);
    monoFileToo.setToggleState(choices_.monoFileToo, juce::dontSendNotification);
    // Level: off as it plays, Live's Normalize, or a loudness target held under a true-peak ceiling.
    targets_.assign(kExportLoudnessTargets.begin(), kExportLoudnessTargets.end());
    const bool loud = choices_.normalize && choices_.normalization.mode == render::NormalizeMode::Loudness;
    if (loud && std::none_of(targets_.begin(), targets_.end(),
                             [&](double t) { return std::abs(t - choices_.normalization.targetLufs) < 1e-9; }))
        targets_.push_back(choices_.normalization.targetLufs);
    std::vector<juce::String> levels{"Off  (as it plays)", "Peak at 0 dB  (Normalize)"};
    int currentLevel = !choices_.normalize ? 0 : loud ? -1 : 1;
    for (std::size_t i = 0; i < targets_.size(); ++i) {
        levels.push_back(juce::String(targets_[i], 1).trimCharactersAtEnd("0").trimCharactersAtEnd(".") + " LUFS");
        if (loud && std::abs(targets_[i] - choices_.normalization.targetLufs) < 1e-9)
            currentLevel = static_cast<int>(i) + 2;
    }
    fill(loudness, levels, currentLevel);
    truePeak.setText(juce::String(choices_.normalization.truePeakCeilingDb, 1) + " dBTP", false);
    // The ceiling shows one decimal; the stored one is kept exact while the field is unchanged.
    shownPeak_ = truePeak.getText();
    exactPeak_ = choices_.normalization.truePeakCeilingDb;
    // The sheet's order, in its four parts.
    rows_ = {{"Source", &renderedTrack},
             {"Range", &range},
             {"Start and length", &start},
             {"Include the tail of reverbs and delays", &includeTail},
             {"Render as Loop", &renderAsLoop},
             {"File type", &fileType},
             {"Sample rate", &sampleRate},
             {"Bit depth", &bitDepth},
             {"Dither", &dither},
             {"Create a mono file too", &monoFileToo},
             {"Loudness", &loudness},
             {"True peak ceiling", &truePeak}};
    int y = kHead + 22;
    const auto head = [&](const char *title) {
        heads_.emplace_back(title, y);
        y += kHeadGap;
    };
    const auto rowsOf = [&](std::size_t from, std::size_t to) {
        for (auto i = from; i < to; ++i) {
            rows_[i].top = y;
            y += i + 1 == to ? kSectionGap : kRow;
        }
    };
    head("WHAT");
    rowsOf(0, 5);
    head("FILE");
    rowsOf(5, 10);
    head("LEVEL");
    rowsOf(10, 12);
    head("WHERE");
    whereTop_ = y;
    boxTop_ = y + 34;
    const auto changed = [this] {
        problems_.clear();
        read();
        judge();
        repaint();
    };
    range.onChange = [this, changed] {
        fillRange(range.choice());
        changed();
    };
    fileType.onChange = [this, changed] {
        if (!destination_.empty() && fileType.choice() >= 0)
            destination_.replace_extension(suffixOf(fileType.choice()));
        changed();
    };
    for (auto *box : {&renderedTrack, &sampleRate, &dither, &loudness})
        box->onChange = changed;
    bitDepth.onChange = changed;
    for (auto *toggle : {&includeTail, &renderAsLoop, &monoFileToo})
        toggle->onClick = changed;
    for (auto *field : {&start, &length}) {
        const bool position = field == &start;
        field->ticks = [this, position] { return position ? choices_.startTicks : choices_.lengthTicks; };
        field->adjust = [this, position, changed](std::int64_t from, int part, int steps) {
            if (std::ranges::any_of(meters_, [](const auto &meter) { return meter.barTicks() <= 0; }))
                return;
            ExportRange result{choices_.startTicks, choices_.lengthTicks};
            if (position) {
                result.start = steps == 0 ? from : adjustedPosition(from, meters_, part, steps);
            } else {
                const auto &meter = meterAt(result.start, meters_);
                const auto unit = part == 0 ? meter.barTicks() : part == 1 ? textproj::kWhole / meter.denominator
                                                                          : textproj::kWhole / 16;
                result.length = std::max<std::int64_t>(0, from + steps * unit);
            }
            result.songEnd = songEndFor(result.start, result.length);
            setRangeFields(result);
            changed();
            showRangeChoice();
        };
        field->onTextChange = [this, position, changed] {
            if (position && lengthOk_) {
                const auto at = parsePosition(start.getText().toStdString());
                if (const auto tick = at ? tickOf(*at, meters_) : std::nullopt) {
                    if (exactLength_ != choices_.lengthTicks) {
                        exactLength_ = choices_.lengthTicks;
                        exactSongEnd_ = songEndFor(exactStart_, exactLength_);
                    }
                    shownLength_ = exportLengthText(*tick, exactLength_, meters_);
                    length.setText(shownLength_, false);
                }
            }
            changed();
            showRangeChoice();
        };
    }
    truePeak.onTextChange = changed;
    for (auto *field : std::initializer_list<juce::TextEditor *>{&start, &length, &truePeak}) {
        field->setFont(look::font(look::fontLabel));
        field->applyFontToAllText(look::font(look::fontLabel)); // the text already in it too
        field->setJustification(juce::Justification::centred);
    }
    start.setTitle("Start");
    length.setTitle("Length");
    for (auto &row : rows_) {
        if (row.control != &start)
            row.control->setTitle(row.label);
        addAndMakeVisible(*row.control);
    }
    addAndMakeVisible(length);
    choose.setTitle("Choose...");
    choose.onClick = [this] {
        if (state_ == State::SetUp && onChoose)
            onChoose();
    };
    exportButton.setToggleState(true, juce::dontSendNotification); // the lit button, as the sheet's
    exportButton.onClick = [this] {
        if (state_ != State::SetUp)
            return;
        problems_.clear(); // the last attempt's problem; this attempt says its own
        read();
        judge();
        if (refusals_.empty() && onExport)
            onExport(choices_);
    };
    cancelButton.onClick = [this] {
        if (onCancel && !cancelling_)
            onCancel();
    };
    closeButton.onClick = [this] {
        if (onCancel)
            onCancel();
    };
    veil.painter = [this](juce::Graphics &g) { paintVeil(g); };
    for (auto *button : {&choose, &exportButton})
        addAndMakeVisible(*button);
    // The head strip: Simple or Advanced, and on the advanced side the presets.
    side.setTitle("Simple or Advanced");
    side.setChoice(choices_.batch.advanced ? 1 : 0);
    side.onChange = [this] { setAdvanced(side.choice() == 1); };
    addAndMakeVisible(side);
    preset.setTitle("Preset");
    preset.setTextWhenNothingSelected("No preset");
    preset.onChange = [this] {
        if (!presets_ || preset.getSelectedId() <= 0)
            return;
        const auto name = preset.getText().toStdString();
        if (const auto *saved = presets_->find(name);
            saved && ExportPresets::apply(*saved, choices_.batch, choices_, tracks_)) {
            choices_.batch.preset = name;
            includeTail.setToggleState(choices_.includeTail, juce::dontSendNotification);
            renderAsLoop.setToggleState(choices_.renderAsLoop, juce::dontSendNotification);
            advanced_->setUp(&choices_.batch, tracks_, meters_, around_);
            advanced_->tail.setToggleState(choices_.includeTail, juce::dontSendNotification);
            advanced_->renderAsLoop.setToggleState(choices_.renderAsLoop, juce::dontSendNotification);
            problems_.clear();
            judge();
            repaint();
        }
    };
    savePreset.onClick = [this] {
        if (presets_ && !choices_.batch.preset.empty()) {
            if (refusePresetSave())
                return;
            presets_->put(choices_.batch.preset, ExportPresets::toJson(choices_.batch, choices_, tracks_));
            if (onPresetsChanged)
                onPresetsChanged();
        }
    };
    saveAsNew.onClick = [this] {
        // The name is asked in the strip itself; Keep saves it.
        presetName.setText({}, false);
        replacing_.clear();
        keepPreset.setButtonText("Keep");
        presetName.setVisible(true);
        keepPreset.setVisible(true);
        if (presetName.isShowing())
            presetName.grabKeyboardFocus();
        resized();
    };
    const auto keep = [this] {
        const auto name = presetName.getText().trim().toStdString();
        if (presets_ && !name.empty() && refusePresetSave())
            return;
        // A name already kept is asked about first: Keep turns to Replace, and a second press replaces it.
        if (presets_ && !name.empty() && presets_->find(name) != nullptr && replacing_ != name) {
            replacing_ = name;
            keepPreset.setButtonText("Replace");
            problems_.clear();
            problems_.push_back("A preset named \"" + name + "\" is already kept. Replace replaces it; or type another name.");
            judge();
            repaint();
            return;
        }
        presetName.setVisible(false);
        keepPreset.setVisible(false);
        keepPreset.setButtonText("Keep");
        replacing_.clear();
        problems_.clear();
        if (presets_ && !name.empty()) {
            choices_.batch.preset = name;
            presets_->put(name, ExportPresets::toJson(choices_.batch, choices_, tracks_));
            fillPresets();
            if (onPresetsChanged)
                onPresetsChanged();
        }
        judge();
        resized();
        repaint();
    };
    keepPreset.onClick = keep;
    presetName.onReturnKey = keep;
    presetName.onTextChange = [this] {
        // Another name: the question about the old one is withdrawn.
        if (replacing_.empty())
            return;
        replacing_.clear();
        keepPreset.setButtonText("Keep");
        problems_.clear();
        judge();
        repaint();
    };
    presetName.setTextToShowWhenEmpty("The preset's name", look::textFaint);
    presetName.setTitle("Preset name");
    for (auto *c : std::initializer_list<juce::Component *>{&preset, &savePreset, &saveAsNew, &presetName, &keepPreset})
        addChildComponent(*c);
    advanced_ = std::make_unique<ExportAdvanced>();
    advanced_->onChange = [this] {
        problems_.clear();
        judge();
        repaint();
    };
    advanced_->onChooseFolder = [this] {
        if (state_ == State::SetUp && onChooseFolder)
            onChooseFolder();
    };
    advanced_->tail.onClick = [this] {
        choices_.includeTail = advanced_->tail.getToggleState();
        includeTail.setToggleState(choices_.includeTail, juce::dontSendNotification);
        advanced_->onChange();
    };
    advanced_->renderAsLoop.onClick = [this] {
        choices_.renderAsLoop = advanced_->renderAsLoop.getToggleState();
        renderAsLoop.setToggleState(choices_.renderAsLoop, juce::dontSendNotification);
        advanced_->onChange();
    };
    addChildComponent(*advanced_);
    addChildComponent(veil);
    addAndMakeVisible(cancelButton);
    addChildComponent(closeButton);
    read();
    showRangeChoice();
    seedBatch();
    showSide();
}
ExportPage::ExportPage(ExportChoices initial, std::vector<ExportTrack> tracks, std::vector<textproj::Meter> meters,
                       AdmissionCheck admission)
    : ExportPage(std::move(initial), std::move(tracks), std::move(meters), [&admission] {
          ExportSurroundings around;
          around.admission = std::move(admission);
          return around;
      }()) {}
ExportPage::~ExportPage() = default;
void ExportPage::seedBatch() {
    // The advanced side starts from the Simple side's choices: its source, its range ticked among the parts,
    // its file as the one format card, its folder; what an earlier page or a preset held stays.
    auto &b = choices_.batch;
    b.projectRate = around_.projectRate > 0 ? around_.projectRate : choices_.sampleRate;
    // The names the files take: the song's and the lines' as the page shows them.
    b.song = around_.songName;
    b.names.clear();
    for (const auto &t : tracks_)
        b.names.emplace_back(t.id, t.id == 0 ? std::string("Main") : t.name);
    // A line remembered from an earlier page that this song lacks, or that has nothing to render, is dropped.
    const auto usable = [this](std::int64_t id) {
        return std::any_of(tracks_.begin(), tracks_.end(), [id](const ExportTrack &t) {
            return t.id == id && (t.hasAudio || t.hardwareMidi);
        });
    };
    b.sources.erase(std::remove_if(b.sources.begin(), b.sources.end(), [&](std::int64_t id) { return !usable(id); }),
                    b.sources.end());
    b.leftOut.clear();
    if (b.sources.empty()) {
        if (choices_.tracks != ExportTracks::One)
            b.sources = choices_.stemTracks;
        else if (usable(choices_.track))
            b.sources.push_back(choices_.track);
    }
    std::vector<ExportPart> parts{{"Whole song", around_.song ? around_.song->start : 0, around_.song ? around_.song->length : 0, false},
                                  {"The loop", around_.loop ? around_.loop->start : 0, around_.loop ? around_.loop->length : 0, false},
                                  {"The time selection", around_.selection ? around_.selection->start : 0,
                                   around_.selection ? around_.selection->length : 0, false}};
    const std::int64_t songEnd = around_.song ? around_.song->start + around_.song->length : 0;
    if (around_.song)
        parts.front().songEnd = around_.song->songEnd;
    for (auto &part : partsBetweenLocators(around_.locators, songEnd, parts.front().songEnd))
        parts.push_back(std::move(part));
    // A part ticked before stays ticked where this song still has it by name.
    bool any = false;
    for (auto &part : parts) {
        part.on = part.length > 0 && std::any_of(b.parts.begin(), b.parts.end(), [&](const ExportPart &old) {
                      return old.on && old.name == part.name;
                  });
        any = any || part.on;
    }
    if (!any) {
        for (auto &part : parts)
            if (!any && part.length > 0 && part.start == choices_.startTicks && part.length == choices_.lengthTicks)
                part.on = any = true;
        if (!any && parts.front().length > 0)
            parts.front().on = true;
    }
    b.parts = std::move(parts);
    if (b.formats.empty()) {
        ExportFormat f;
        f.container = choices_.encodeMp3 && !choices_.encodePcm ? "MP3" : choices_.fileType;
        f.sampleRate = choices_.sampleRate == b.projectRate ? 0 : choices_.sampleRate;
        f.bitDepth = choices_.bitDepth;
        f.dither = choices_.dither;
        f.normalize = choices_.normalize;
        f.normalization = choices_.normalization;
        f.name = defaultExportFormatName(f);
        b.formats.push_back(std::move(f));
    }
    if (b.pattern.empty())
        b.pattern = defaultExportPattern();
    if (b.folder.empty())
        b.folder = destination_.parent_path();
    advanced_->setUp(&b, tracks_, meters_, around_);
    advanced_->tail.setToggleState(choices_.includeTail, juce::dontSendNotification);
    advanced_->renderAsLoop.setToggleState(choices_.renderAsLoop, juce::dontSendNotification);
}
void ExportPage::setAdvanced(bool on) {
    if (state_ != State::SetUp || on == choices_.batch.advanced) {
        side.setChoice(choices_.batch.advanced ? 1 : 0);
        return;
    }
    choices_.batch.advanced = on;
    side.setChoice(on ? 1 : 0);
    problems_.clear();
    showSide();
}
void ExportPage::showSide() {
    const bool on = choices_.batch.advanced;
    for (const auto &row : rows_)
        row.control->setVisible(!on);
    length.setVisible(!on);
    choose.setVisible(!on);
    advanced_->setVisible(on);
    for (auto *c : std::initializer_list<juce::Component *>{&preset, &savePreset, &saveAsNew})
        c->setVisible(on);
    if (!on) {
        presetName.setVisible(false);
        keepPreset.setVisible(false);
    }
    fillPresets();
    read();
    judge();
    // The window follows the page's size (its content is resized to fit).
    if (on)
        setSize(kAdvancedWidth, kAdvancedHeight);
    else
        setSize(kWidth, kHeight);
    resized();
    repaint();
    if (onSizeChanged)
        onSizeChanged();
}
void ExportPage::setFolder(std::filesystem::path folder) {
    choices_.batch.folder = std::move(folder);
    problems_.clear();
    judge();
    repaint();
    advanced_->repaint();
}
bool ExportPage::refusePresetSave() {
    if (!presets_ || !presets_->unreadable())
        return false;
    presetName.setVisible(false);
    keepPreset.setVisible(false);
    keepPreset.setButtonText("Keep");
    replacing_.clear();
    problems_.clear();
    problems_.push_back(ExportPresets::kUnreadableRefusal);
    judge();
    resized();
    repaint();
    return true;
}
void ExportPage::setPresets(ExportPresets *presets) {
    presets_ = presets;
    fillPresets();
}
void ExportPage::fillPresets() {
    preset.clear(juce::dontSendNotification);
    if (!presets_)
        return;
    const auto names = presets_->names();
    for (std::size_t i = 0; i < names.size(); ++i) {
        preset.addItem(utf8(names[i]), static_cast<int>(i) + 1);
        if (names[i] == choices_.batch.preset)
            preset.setSelectedId(static_cast<int>(i) + 1, juce::dontSendNotification);
    }
    savePreset.setEnabled(!choices_.batch.preset.empty() && presets_->find(choices_.batch.preset) != nullptr);
}
std::optional<ExportRange> ExportPage::rangeOf(int which) const {
    const auto &r = which == 0 ? around_.loop : which == 1 ? around_.selection : around_.song;
    return r && r->length > 0 ? r : std::nullopt;
}
SongEnd ExportPage::songEndFor(std::int64_t from, std::int64_t span) const {
    for (int which = 0; which < 3; ++which)
        if (const auto r = rangeOf(which); r && r->start == from && r->length == span)
            return which == 2 ? r->songEnd : SongEnd{};
    return {};
}
void ExportPage::fillRange(int which) {
    if (const auto chosen = rangeOf(which))
        setRangeFields(*chosen);
}
void ExportPage::setRangeFields(ExportRange value) {
    const auto pos = barPosition(value.start, meters_);
    start.setText(juce::String(pos.bar) + "." + juce::String(pos.beat) + "." + juce::String(pos.sixteenth), false);
    length.setText(exportLengthText(value.start, value.length, meters_), false);
    shownStart_ = start.getText();
    shownLength_ = length.getText();
    exactStart_ = value.start;
    exactLength_ = value.length;
    exactSongEnd_ = value.songEnd;
    choices_.songEnd = value.songEnd;
}
void ExportPage::showRangeChoice() {
    // The range the fields hold, where it is one of the three; none lit once they are typed away from it.
    int lit = -1;
    for (int which = 0; which < 3 && lit < 0; ++which)
        if (const auto r = rangeOf(which); r && r->start == choices_.startTicks && r->length == choices_.lengthTicks)
            lit = which;
    range.setChoice(lit);
}
void ExportPage::setDefaultDestination(std::filesystem::path file, std::filesystem::path songFolder) {
    around_.songFolder = std::move(songFolder);
    if (chosen_)
        return repaint();
    destination_ = std::move(file);
    if (fileType.choice() >= 0 && !destination_.empty())
        destination_.replace_extension(suffixOf(fileType.choice()));
    repaint();
}
void ExportPage::setDestination(std::filesystem::path path) {
    chosen_ = true;
    destination_ = std::move(path);
    if (fileType.choice() >= 0 && !destination_.empty())
        destination_.replace_extension(suffixOf(fileType.choice()));
    problems_.clear();
    judge();
    repaint();
}
void ExportPage::read() {
    const int source = renderedTrack.getSelectedId();
    const int track = source - 4;
    choices_.tracks = source == 2 ? ExportTracks::All : source == 3 ? ExportTracks::Selected : ExportTracks::One;
    choices_.track = track < 0 || track >= static_cast<int>(tracks_.size()) ? 0 : tracks_[static_cast<std::size_t>(track)].id;
    choices_.stemTracks.clear();
    choices_.batchAdmissionTracks.clear();
    if (choices_.tracks != ExportTracks::One) {
        for (const auto &stem : tracks_) {
            if (choices_.tracks == ExportTracks::Selected && !stem.selected)
                continue;
            choices_.batchAdmissionTracks.push_back(stem.id);
            if (stem.hasAudio)
                choices_.stemTracks.push_back(stem.id);
        }
    }
    if (const auto at = parsePosition(start.getText().toStdString()))
        if (const auto tick = tickOf(*at, meters_)) {
            choices_.startTicks = *tick;
            startOk_ = true;
        } else
            startOk_ = false;
    else
        startOk_ = false;
    if (const auto ticks = parseExportLength(length.getText().toStdString(), choices_.startTicks, meters_)) {
        choices_.lengthTicks = *ticks;
        lengthOk_ = true;
    } else
        lengthOk_ = false;
    if (start.getText() == shownStart_) {
        choices_.startTicks = exactStart_;
        startOk_ = true;
    }
    if (length.getText() == shownLength_) {
        choices_.lengthTicks = exactLength_;
        lengthOk_ = true;
    }
    choices_.songEnd = start.getText() == shownStart_ && length.getText() == shownLength_
                           ? exactSongEnd_
                           : startOk_ && lengthOk_ ? songEndFor(choices_.startTicks, choices_.lengthTicks)
                                                   : SongEnd{};
    choices_.includeTail = includeTail.getToggleState();
    choices_.renderAsLoop = renderAsLoop.getToggleState();
    if (const int type = fileType.choice(); type == 3) {
        choices_.fileType = "WAV";
        choices_.encodePcm = false;
        choices_.encodeMp3 = true;
    } else if (type >= 0) {
        choices_.fileType = fileType.labels()[type].toStdString();
        choices_.encodePcm = true;
        choices_.encodeMp3 = false;
    }
    choices_.sampleRate = sampleRate.getText().getIntValue();
    if (bitDepth.choice() >= 0)
        choices_.bitDepth = kExportBitDepths[static_cast<std::size_t>(bitDepth.choice())];
    choices_.dither = dither.getText().toStdString();
    choices_.monoFileToo = monoFileToo.getToggleState();
    const int level = loudness.getSelectedId() - 1;
    choices_.normalize = level > 0;
    if (level == 1)
        choices_.normalization.mode = render::NormalizeMode::Peak;
    else if (level >= 2 && static_cast<std::size_t>(level - 2) < targets_.size()) {
        choices_.normalization.mode = render::NormalizeMode::Loudness;
        choices_.normalization.targetLufs = targets_[static_cast<std::size_t>(level - 2)];
    }
    // The ceiling as typed, with or without its unit; the renderer takes -12 to 0 dBTP.
    auto raw = truePeak.getText().trim();
    for (const char *unit : {"dBTP", "dB"})
        if (raw.endsWithIgnoreCase(unit)) {
            raw = raw.dropLastCharacters(static_cast<int>(std::string_view(unit).size())).trimEnd();
            break;
        }
    const auto ceiling = valueNumber(raw);
    peakOk_ = ceiling && *ceiling >= -12 && *ceiling <= 0;
    if (truePeak.getText() == shownPeak_) {
        peakOk_ = true;
        choices_.normalization.truePeakCeilingDb = exactPeak_;
    } else if (peakOk_)
        choices_.normalization.truePeakCeilingDb = *ceiling;
}
void setExportEncodingChoices(OneOfChoice &depths, juce::ComboBox &rates, juce::ComboBox &dithers,
                              juce::ComboBox &levels, bool mp3, bool flac, int bits, int projectRate, bool setup) {
    depths.setEnabled(setup && !mp3);
    depths.setItemEnabled(2, !flac);
    dithers.setEnabled(setup && !mp3 && bits != 32);
    for (int i = 0; i < rates.getNumItems(); ++i) {
        const int hz = rates.getItemText(i).getIntValue();
        const int effective = hz ? hz : projectRate;
        rates.setItemEnabled(rates.getItemId(i),
                             mp3 ? mp3Rate(effective) : effective >= 44100 && effective <= (flac ? 655350 : 768000));
    }
    for (int i = 1; i < levels.getNumItems(); ++i)
        levels.setItemEnabled(levels.getItemId(i), !mp3);
    rates.setTooltip(mp3 ? "MP3 needs 44100 or 48000 Hz."
                         : flac ? "FLAC needs 44100 to 655350 Hz." : "Export needs 44100 to 768000 Hz.");
    levels.setTooltip(mp3 ? "MP3 is encoded without normalization." : "");
    dithers.setTooltip(mp3 ? "MP3 has no PCM bit depth or dither." : "");
}
void ExportPage::judge() {
    const bool setUp = state_ == State::SetUp;
    const bool loud = choices_.normalize && choices_.normalization.mode == render::NormalizeMode::Loudness;
    for (const auto &row : rows_)
        row.control->setEnabled(setUp);
    length.setEnabled(setUp);
    choose.setEnabled(setUp);
    // Live greys the dither at 32-bit float; the ceiling counts only under a loudness target.
    setExportEncodingChoices(bitDepth, sampleRate, dither, loudness, choices_.encodeMp3,
                             choices_.fileType == "FLAC", choices_.bitDepth, around_.projectRate, setUp);
    truePeak.setEnabled(setUp && loud && !choices_.encodeMp3);
    // A control that cannot be used while the page is set up is dimmed (the veil covers them all otherwise).
    for (const auto &row : rows_)
        row.control->setAlpha(!setUp || row.control->isEnabled() ? 1.f : 0.45f);
    if (choices_.batch.advanced) {
        // The advanced side: a source that cannot be rendered is left out by name, and Export goes on with the
        // rest (ADR-0270 d2; the sheet's "its 8 files are left out").
        notes_.clear();
        choices_.batch.leftOut.clear();
        std::vector<std::string> blocking;
        if (around_.beforeItStarts)
            for (auto &notice : around_.beforeItStarts(choices_)) {
                if (notice.leavesOut)
                    choices_.batch.leftOut.push_back(*notice.leavesOut);
                (notice.blocks && !notice.leavesOut ? blocking : notes_).push_back(std::move(notice.text));
            }
        const auto tempoText = exportTempoText(around_);
        refusals_ = exportBatchRefusals(choices_, tempoText);
        // "If a file exists: Stop" is judged here, before anything renders, not at delivery after all of it.
        if (std::string why; !choices_.batch.addNumber) {
            const auto files = exportBatchFileNames(choices_.batch, tempoText, &why);
            if (why.empty())
                if (auto there = exportFilesThereRefusal(exportFilesAlreadyThere(choices_.batch, files)); !there.empty())
                    refusals_.push_back(std::move(there));
        }
        refusals_.insert(refusals_.end(), blocking.begin(), blocking.end());
        notes_.insert(notes_.end(), problems_.begin(), problems_.end());
        const auto files = exportFileCount(choices_.batch);
        exportButton.setButtonText("Export " + juce::String(static_cast<int>(files)) + (files == 1 ? " file" : " files"));
        exportButton.setEnabled(refusals_.empty() && setUp);
        side.setEnabled(setUp);
        advanced_->setEnabled(setUp);
        for (auto *c : std::initializer_list<juce::Component *>{&preset, &saveAsNew})
            c->setEnabled(setUp);
        savePreset.setEnabled(setUp && presets_ && !choices_.batch.preset.empty() &&
                              presets_->find(choices_.batch.preset) != nullptr);
        advanced_->refresh(refusals_, notes_);
        return;
    }
    exportButton.setButtonText("Export");
    side.setEnabled(setUp);
    // The owner's admission first, by name (a track that needs real time, a hardware-only selection).
    refusals_ = exportRefusals(choices_, setUp && around_.admission ? around_.admission(choices_) : std::string{});
    if (loud && !choices_.encodeMp3 && !peakOk_)
        refusals_.insert(refusals_.begin(), "The true peak ceiling is a level from -12 to 0 dBTP.");
    if (!startOk_)
        refusals_.insert(refusals_.begin(), "The start is not a position in the song (bar.beat.sixteenth).");
    if (!lengthOk_)
        refusals_.insert(refusals_.begin(), "The length is not a length (bars.beats.sixteenths).");
    notes_.clear();
    if (around_.beforeItStarts)
        for (auto &notice : around_.beforeItStarts(choices_))
            (notice.blocks ? refusals_ : notes_).push_back(std::move(notice.text));
    notes_.insert(notes_.end(), problems_.begin(), problems_.end());
    exportButton.setEnabled(refusals_.empty() && setUp);
}
double ExportPage::seconds(std::int64_t from, std::int64_t span) const {
    return around_.secondsAt ? around_.secondsAt(from + span) - around_.secondsAt(from) : 0;
}
juce::String ExportPage::summaryText() const {
    // "Length 16 bars · 0:32 · about 9 MB": the time and the size where the page knows the tempo.
    auto text = "Length " + bars(barSpan(choices_.startTicks, choices_.lengthTicks, meters_));
    const double s = seconds(choices_.startTicks, choices_.lengthTicks);
    if (!around_.secondsAt || s <= 0)
        return text;
    text << juce::String::fromUTF8("  \xc2\xb7  ") << duration(s);
    const double frames = s * choices_.sampleRate;
    const int width = choices_.bitDepth == 16 ? 2 : choices_.bitDepth == 32 ? 4 : 3;
    const auto files = choices_.tracks == ExportTracks::One ? std::size_t{1} : choices_.stemTracks.size();
    // MP3 at 320 kbps; FLAC at about 60 % of its PCM (READING: a typical mix's ratio).
    double each = choices_.encodeMp3 && !choices_.encodePcm ? s * 320000 / 8 : frames * 2 * width;
    if (choices_.fileType == "FLAC" && choices_.encodePcm)
        each *= 0.6;
    if (choices_.monoFileToo)
        each += frames * width;
    text << juce::String::fromUTF8("  \xc2\xb7  about ") << size(each * static_cast<double>(files));
    return text;
}
juce::String ExportPage::whereText() const {
    // The file from the song's folder ("Norway / Exports / Norway.wav"), else its whole path.
    if (destination_.empty())
        return {};
    auto from = around_.songFolder.parent_path();
    juce::StringArray parts;
    const auto relative = from.empty() ? std::filesystem::path{} : destination_.lexically_relative(from);
    const auto &shown = relative.empty() || *relative.begin() == ".." ? destination_ : relative;
    for (const auto &part : shown)
        if (!part.empty() && part != shown.root_name() && part != shown.root_directory())
            parts.add(utf8(media::pathUtf8(part)));
    return parts.joinIntoString(" / ");
}
void ExportPage::setState(State state) {
    state_ = state;
    const bool setUp = state == State::SetUp;
    veil.setVisible(!setUp);
    closeButton.setVisible(state == State::Done);
    cancelButton.setVisible(state != State::Done);
    cancelButton.setEnabled(!cancelling_);
    if (!setUp) {
        veil.toFront(false);
        cancelButton.toFront(false);
        closeButton.toFront(false);
    }
    judge();
    resized();
    repaint();
}
void ExportPage::showPreparing(std::string message) {
    if (cancelling_ || (state_ == State::Running && progressLeft_ == utf8(message)))
        return;
    if (state_ != State::Running) {
        warnings_.clear();
        progress_ = startedAt_ = -1;
        if (choices_.batch.advanced)
            headline_ = "Exporting " + plural(static_cast<std::int64_t>(exportFileCount(choices_.batch)), "file");
        else
            headline_ = "Exporting " + (choices_.tracks == ExportTracks::One || choices_.stemTracks.size() == 1
                                            ? fileName(destination_)
                                            : plural(static_cast<std::int64_t>(choices_.stemTracks.size()), "file"));
        setState(State::Running);
    }
    progressLeft_ = utf8(message);
    progressRight_.clear();
    veil.repaint();
}
void ExportPage::showProgress(double fraction) {
    if (cancelling_)
        return;
    if (state_ != State::Running)
        showPreparing({});
    fraction = std::clamp(fraction, 0.0, 1.0);
    progress_ = fraction;
    const double now = around_.clock ? around_.clock() : juce::Time::getMillisecondCounterHiRes() / 1000.0;
    if (startedAt_ < 0)
        startedAt_ = now;
    // "Bar 15 of 24": the bar of the song being rendered, of the range's last; a batch says which file too.
    const auto files = choices_.batch.advanced ? std::max<std::size_t>(1, exportFileCount(choices_.batch))
                       : choices_.tracks == ExportTracks::One ? std::size_t{1}
                                                              : std::max<std::size_t>(1, choices_.stemTracks.size());
    const double scaled = fraction * static_cast<double>(files);
    const auto file = std::min(files - 1, static_cast<std::size_t>(scaled));
    const double local = std::clamp(scaled - static_cast<double>(file), 0.0, 1.0);
    progressLeft_.clear();
    if (choices_.lengthTicks > 0 && !choices_.batch.advanced) {
        const auto last = choices_.startTicks + choices_.lengthTicks - 1;
        const auto at = std::min(last, choices_.startTicks + static_cast<std::int64_t>(local * static_cast<double>(choices_.lengthTicks)));
        progressLeft_ = "Bar " + juce::String(barPosition(at, meters_).bar) + " of " + juce::String(barPosition(last, meters_).bar);
    }
    if (files > 1)
        progressLeft_ = "File " + juce::String(static_cast<int>(file) + 1) + " of " + juce::String(static_cast<int>(files)) +
                        (progressLeft_.isEmpty() ? juce::String() : juce::String::fromUTF8("  \xc2\xb7  ") + progressLeft_);
    progressRight_ = juce::String(static_cast<int>(fraction * 100)) + " %";
    // The time left once there is enough to go by.
    const double elapsed = now - startedAt_;
    if (fraction >= 0.02 && fraction < 1 && elapsed >= 0.5) {
        const double left = elapsed * (1 - fraction) / fraction;
        progressRight_ << juce::String::fromUTF8("  \xc2\xb7  about ")
                       << (left < 60 ? juce::String(static_cast<int>(std::ceil(left))) + " s"
                                     : juce::String(static_cast<int>(std::lround(left / 60))) + " min")
                       << " left";
    }
    veil.repaint();
}
void ExportPage::showWarning(const std::string &message) {
    if (!message.empty() && std::find(warnings_.begin(), warnings_.end(), message) == warnings_.end()) {
        warnings_.push_back(message);
        veil.repaint();
    }
}
void ExportPage::showCancelling() {
    cancelling_ = true;
    if (state_ != State::Running)
        showPreparing({});
    cancelButton.setEnabled(false);
    progressLeft_ = juce::String::fromUTF8("Cancelling the export\xe2\x80\xa6");
    progressRight_.clear();
    veil.repaint();
}
void ExportPage::showWritten(const ExportCompletion &done) {
    cancelling_ = false;
    written_ = true;
    headline_ = fileName(done.output) + (done.files > 1 ? " and " + juce::String(static_cast<int>(done.files) - 1) + " more are written" : " is written");
    const auto dot = juce::String::fromUTF8("  \xc2\xb7  ");
    detail_ = duration(done.seconds) + dot + rate(done.sampleRate) + dot + (done.bitDepth ? depth(done.bitDepth) : juce::String("320 kbps")) + dot +
              size(static_cast<double>(done.bytes));
    measure_.clear();
    if (done.peakDb)
        measure_ << "Peak " << juce::String(*done.peakDb, 1) << " dBTP";
    if (done.lufs)
        measure_ << (measure_.isEmpty() ? "" : dot) << juce::String(*done.lufs, 1) << " LUFS integrated";
    if (!done.warning.empty())
        showWarning(done.warning);
    setState(State::Done);
}
void ExportPage::showDone(const std::string &message) {
    cancelling_ = false;
    written_ = false;
    headline_ = "Nothing was written";
    detail_ = utf8(message);
    measure_.clear();
    setState(State::Done);
}
void ExportPage::showProblem(const std::string &message) {
    // Before anything ran: Set up stays, and the problem is listed until a choice changes or Export is pressed
    // again. It does not keep Export back: what it named may have gone by then (an import that finished).
    cancelling_ = false;
    if (std::find(problems_.begin(), problems_.end(), message) == problems_.end())
        problems_.push_back(message);
    setState(State::SetUp);
}
void ExportPage::resized() {
    const bool on = choices_.batch.advanced;
    const int strip = on ? kAdvancedHead : kHead;
    side.setBounds(130, (strip - 22) / 2, 150, 22);
    if (on) {
        // The sheet's strip: Preset at 470 from the right, its chooser 230 wide, Save 58, Save as new... 110.
        const int px = getWidth() - 470;
        preset.setBounds(px + 46, (strip - 22) / 2, 230, 22);
        savePreset.setBounds(px + 282, (strip - 22) / 2, 58, 22);
        saveAsNew.setBounds(px + 346, (strip - 22) / 2, 110, 22);
        presetName.setBounds(px - 250, (strip - 22) / 2, 180, 22);
        keepPreset.setBounds(px - 64, (strip - 22) / 2, 58, 22);
        advanced_->setBounds(ExportAdvanced::kColumn1, ExportAdvanced::kTop, getWidth() - ExportAdvanced::kColumn1,
                             ExportAdvanced::kHeight);
        const int buttons = ExportAdvanced::kTop + ExportAdvanced::kHeight + 16;
        exportButton.setBounds(getWidth() - ExportAdvanced::kGap - 14 - 120, buttons, 120, 32);
        veil.setBounds(getLocalBounds());
        const int cy = getHeight() / 2;
        if (state_ == State::SetUp)
            cancelButton.setBounds(exportButton.getX() - 8 - 96, buttons, 96, 32);
        else
            cancelButton.setBounds(getWidth() / 2 - 50, cy + 124, 100, kButtonHeight);
        closeButton.setBounds(getWidth() / 2 - 80, cy + 84, 160, kButtonHeight);
        return;
    }
    const int x = kWidth - kPad - kControlWidth;
    for (const auto &row : rows_) {
        const int w = row.control == &start || row.control == &truePeak ? kBoxWidth : kControlWidth;
        row.control->setBounds(x, row.top, w, kControlHeight);
    }
    length.setBounds(x + kBoxWidth + 10, rows_[2].top, kBoxWidth, kControlHeight);
    choose.setBounds(getWidth() - kPad - 82, whereTop_, 82, 22);
    exportButton.setBounds(getWidth() - kPad - 100, getHeight() - 48, 100, kButtonHeight);
    veil.setBounds(getLocalBounds());
    const int cy = getHeight() / 2;
    if (state_ == State::SetUp)
        cancelButton.setBounds(exportButton.getX() - 8 - 92, getHeight() - 48, 92, kButtonHeight);
    else
        cancelButton.setBounds(getWidth() / 2 - 50, cy + 124, 100, kButtonHeight);
    closeButton.setBounds(getWidth() / 2 - 80, cy + 84, 160, kButtonHeight);
}
void ExportPage::paint(juce::Graphics &g) {
    g.fillAll(look::panel);
    // The head strip (sheet 1's 30, sheet 2's 34): the page's name, then Simple or Advanced.
    const bool on = choices_.batch.advanced;
    const int strip = on ? kAdvancedHead : kHead;
    g.setColour(look::field);
    g.fillRect(0, 0, getWidth(), strip);
    g.setColour(look::text);
    g.setFont(look::font(on ? look::fontField : look::fontBody + 1.5f, true));
    g.drawText("Export Audio", 14, 0, 110, strip, juce::Justification::centredLeft, false);
    if (on) {
        g.setColour(look::textDim);
        g.setFont(look::font(look::fontLabel));
        g.drawText("Preset", getWidth() - 470, 0, 44, strip, juce::Justification::centredLeft, false);
        g.setColour(look::textFaint);
        g.drawText("Playback stops while ADI exports.", ExportAdvanced::kColumn1 + 14,
                   ExportAdvanced::kTop + ExportAdvanced::kHeight + 24, 400, 16, juce::Justification::centredLeft, false);
        return;
    }
    const int pw = getWidth() - 2 * kPad;
    g.setFont(headFont());
    g.setColour(look::textFaint);
    for (const auto &[title, top] : heads_)
        g.drawText(title, kPad, top - 9, pw, 12, juce::Justification::bottomLeft, false);
    g.setFont(look::font(look::fontBody));
    g.setColour(labelColour());
    for (const auto &row : rows_)
        g.drawText(row.label, kPad, row.top, pw - kControlWidth - 8, kControlHeight, juce::Justification::centredLeft, true);
    // The ceiling's note, beside its box.
    g.setFont(look::font(look::fontSmall));
    g.setColour(look::textFaint);
    g.drawText("used with a loudness target", kWidth - kPad - kControlWidth + kBoxWidth + 12, rows_[11].top,
               kControlWidth - kBoxWidth - 12, kControlHeight, juce::Justification::centredLeft, true);
    // Where: the file in a well, and Choose... beside it.
    const juce::Rectangle<float> well(static_cast<float>(kPad), static_cast<float>(whereTop_), static_cast<float>(pw - 90), 22.f);
    g.setColour(look::boxFill);
    g.fillRoundedRectangle(well, look::radiusBox);
    g.setColour(look::boxEdge);
    g.drawRoundedRectangle(well.reduced(0.5f), look::radiusBox, 1.f);
    g.setColour(look::text);
    g.setFont(look::font(look::fontLabel));
    g.drawFittedText(whereText(), well.reduced(8, 0).toNearestInt(), juce::Justification::centredLeft, 1, 0.9f);
    // Before it starts: what stands in the way of Export, each by name.
    int y = boxTop_;
    std::vector<const std::string *> lines;
    for (const auto *list : {&refusals_, &notes_})
        for (const auto &line : *list)
            lines.push_back(&line);
    if (!lines.empty()) {
        const int shown = static_cast<int>(std::min<std::size_t>(lines.size(), 4));
        juce::Rectangle<float> box(static_cast<float>(kPad), static_cast<float>(y), static_cast<float>(pw),
                                   static_cast<float>(38 + 18 * shown));
        g.setColour(cautionFill());
        g.fillRoundedRectangle(box, look::radiusPanel);
        g.setColour(cautionEdge());
        g.drawRoundedRectangle(box.reduced(0.5f), look::radiusPanel, 1.f);
        g.setColour(cautionHead());
        g.setFont(look::font(look::fontBody, true));
        g.drawText("Before it starts", kPad + 12, y + 8, pw - 24, 16, juce::Justification::centredLeft, false);
        g.setColour(look::text);
        g.setFont(look::font(look::fontLabel));
        for (int i = 0; i < shown; ++i) {
            auto line = juce::String::fromUTF8("\xe2\x80\xa2 ") + utf8(*lines[static_cast<std::size_t>(i)]);
            if (i == 3 && lines.size() > 4)
                line << " (and " << juce::String(static_cast<int>(lines.size()) - 4) << " more)";
            g.drawFittedText(line, kPad + 12, y + 28 + 18 * i, pw - 24, 16, juce::Justification::centredLeft, 1, 0.85f);
        }
        y += static_cast<int>(box.getHeight()) + 12;
    }
    g.setColour(look::textDim);
    g.setFont(look::font(look::fontLabel));
    g.drawText(summaryText(), kPad, y, pw, 16, juce::Justification::centredLeft, true);
    g.setColour(look::textFaint);
    g.drawText("Playback stops while ADI exports.", kPad, getHeight() - 40, pw - 220, 16,
               juce::Justification::centredLeft, true);
}
void ExportPage::paintVeil(juce::Graphics &g) {
    // The page dimmed under the running or done state, centred as the sheet's.
    g.fillAll(look::frame.withAlpha(0.95f));
    const int w = getWidth(), cy = getHeight() / 2;
    const auto centred = [&](const juce::String &text, int baseline, float size, juce::Colour colour, bool bold = false) {
        g.setColour(colour);
        g.setFont(look::font(size, bold));
        g.drawFittedText(text, 24, baseline - static_cast<int>(size) - 2, w - 48, static_cast<int>(size) + 6,
                         juce::Justification::centredBottom, 2, 0.9f);
    };
    int warningsAt = cy + 200;
    if (state_ == State::Running) {
        centred(headline_, cy, look::fontTitle, look::text, true);
        const juce::Rectangle<float> track(60.f, static_cast<float>(cy + 26), static_cast<float>(w - 120), 10.f);
        g.setColour(look::display);
        g.fillRoundedRectangle(track, 5.f);
        if (progress_ > 0) {
            g.setColour(look::accent);
            g.fillRoundedRectangle(track.withWidth(std::max(10.f, track.getWidth() * static_cast<float>(progress_))), 5.f);
        }
        g.setColour(look::textDim);
        g.setFont(look::font(look::fontBody));
        g.drawText(progressLeft_, 60, cy + 46, (w - 120) * 2 / 3, 16, juce::Justification::centredLeft, true);
        g.drawText(progressRight_, w / 2, cy + 46, w / 2 - 60, 16, juce::Justification::centredRight, true);
        centred("Playback is stopped and the song cannot be edited until this ends.", cy + 100, look::fontBody, labelColour());
        centred("Cancel leaves no part of a file, and puts back a file it was replacing.", cy + 176, look::fontCaption,
                look::textFaint);
    } else {
        if (written_) {
            const juce::Point<float> c(static_cast<float>(w) / 2, static_cast<float>(cy - 34));
            g.setColour(look::play);
            g.drawEllipse(c.x - 18, c.y - 18, 36, 36, 2.4f);
            juce::Path tick;
            tick.startNewSubPath(c.x - 8, c.y);
            tick.lineTo(c.x - 2, c.y + 6);
            tick.lineTo(c.x + 9, c.y - 6);
            g.strokePath(tick, juce::PathStrokeType(2.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
        centred(headline_, cy + 10, look::fontTitle, look::text, true);
        centred(detail_, cy + 34, look::fontBody, look::textDim);
        if (measure_.isNotEmpty())
            centred(measure_, cy + 56, look::fontBody, look::textDim);
        if (written_)
            centred("The Status Bar keeps this line, with Show in Browser.", cy + 140, look::fontCaption, look::textFaint);
        warningsAt = cy + 164;
    }
    for (std::size_t i = 0; i < warnings_.size() && i < 3; ++i)
        centred(utf8(warnings_[i]), warningsAt + 18 * static_cast<int>(i), look::fontCaption, cautionHead());
}
AudioExportWindow::AudioExportWindow(std::unique_ptr<ExportPage> page, juce::Component *owner, bool native)
    : DialogWindow("Export Audio", look::panel, false, native), owner_(owner), native_(native) {
    if (native) {
        setUsingNativeTitleBar(true);
        setAssociatedComponent(owner);
    }
    setResizable(false, false);
    auto *content = page.release();
    auto scroll = std::make_unique<juce::Viewport>();
    scroll->setScrollBarsShown(true, true);
    scroll->setSingleStepSizes(24, 24);
    scroll->setViewedComponent(content, true);
    viewport_ = scroll.get();
    setContentOwned(scroll.release(), false);
    setContentComponentSize(content->getWidth(), content->getHeight());
    // A child of the page, as a window takes no children but its content; it shows tips only for what is in
    // this window (JUCE matches the pointer's window), so the project window's own tips are unchanged.
    tooltips_ = std::make_unique<juce::TooltipWindow>(content);
    const auto fitOnScreen = [this](juce::Component *anchor) {
        const auto &displays = juce::Desktop::getInstance().getDisplays();
        const auto *display = anchor != nullptr && !anchor->getScreenBounds().isEmpty()
                                  ? displays.getDisplayForRect(anchor->getScreenBounds())
                                  : displays.getDisplayForRect(getScreenBounds());
        if (display == nullptr)
            display = displays.getPrimaryDisplay();
        if (display != nullptr && !display->userBounds.isEmpty())
            fitToArea(display->userBounds.toNearestInt(), anchor);
        else if (viewport_ != nullptr && viewport_->getViewedComponent() != nullptr)
            setContentComponentSize(viewport_->getViewedComponent()->getWidth(),
                                    viewport_->getViewedComponent()->getHeight());
    };
    if (native)
        fitOnScreen(owner);
    content->onSizeChanged = [this, fitOnScreen] {
        if (native_)
            fitOnScreen(owner_.getComponent());
        else if (viewport_ != nullptr && viewport_->getViewedComponent() != nullptr) {
            setResizeLimits(1, 1, 10000, 10000);
            setContentComponentSize(viewport_->getViewedComponent()->getWidth(),
                                    viewport_->getViewedComponent()->getHeight());
        }
    };
}
void AudioExportWindow::fitToArea(juce::Rectangle<int> usableArea, juce::Component *centreOn) {
    auto *page = viewport_ ? viewport_->getViewedComponent() : nullptr;
    if (page == nullptr || usableArea.isEmpty())
        return;
    const auto border = getContentComponentBorder();
    const int pageW = std::max(1, page->getWidth()), pageH = std::max(1, page->getHeight());
    const int maxViewW = std::max(1, usableArea.getWidth() - border.getLeftAndRight());
    const int maxViewH = std::max(1, usableArea.getHeight() - border.getTopAndBottom());
    const int bar = viewport_->getScrollBarThickness();
    const bool needH = pageW > maxViewW, needV = pageH > maxViewH;
    int viewW = pageW, viewH = pageH;
    if (needV && !needH)
        viewW = std::min(maxViewW, pageW + bar);
    else if (needH && !needV)
        viewH = std::min(maxViewH, pageH + bar);
    viewW = std::min(viewW, maxViewW);
    viewH = std::min(viewH, maxViewH);
    const int outerW = std::min(usableArea.getWidth(), viewW + border.getLeftAndRight());
    const int outerH = std::min(usableArea.getHeight(), viewH + border.getTopAndBottom());
    const bool overflows = viewW < pageW || viewH < pageH;
    setResizable(overflows, false);
    if (overflows)
        setResizeLimits(std::min(320, outerW), std::min(240, outerH),
                        std::max(outerW, pageW + border.getLeftAndRight()),
                        std::max(outerH, pageH + border.getTopAndBottom()));
    else {
        setResizeLimits(1, 1, 10000, 10000);
        // Removing the resizer changes the non-native window's content border.
        // Let the window use its new insets when the entire page fits.
        setContentComponentSize(pageW, pageH);
    }
    const auto anchor = centreOn != nullptr && !centreOn->getScreenBounds().isEmpty()
                            ? centreOn->getScreenBounds().getCentre()
                            : usableArea.getCentre();
    auto target = overflows ? juce::Rectangle<int>(0, 0, outerW, outerH) : getBounds();
    target.setCentre(anchor);
    setBounds(target.constrainedWithin(usableArea));
}
void AudioExportWindow::parentSizeChanged() {
    DialogWindow::parentSizeChanged();
    keepReachable(*this, false);
    if (!native_)
        return;
    const auto &displays = juce::Desktop::getInstance().getDisplays();
    const auto *display = displays.getDisplayForRect(getScreenBounds());
    if (display == nullptr)
        display = displays.getPrimaryDisplay();
    if (display != nullptr && !display->userBounds.isEmpty())
        fitToArea(display->userBounds.toNearestInt());
}
void AudioExportWindow::closeButtonPressed() {
    if (onClose)
        onClose();
}
bool AudioExportWindow::keyPressed(const juce::KeyPress &key) {
    if (key == juce::KeyPress::escapeKey) {
        closeButtonPressed();
        return true;
    }
    return DialogWindow::keyPressed(key);
}
} // namespace adi::ui
