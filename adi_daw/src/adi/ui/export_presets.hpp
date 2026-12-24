// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Export page's presets (sheet 2's Preset, Save, Save as new...; ADR-0205 d9: "export presets per project
// and per user"). A preset is the advanced side's recipe: which lines and parts are ticked (by name, so it
// carries from one song to another), the format cards, the name, what happens if a file exists, and the
// switches. It is no project state: the user's presets live in one file of the app's data, as JSON. The folder
// is the song's and is not kept. No JUCE: the page uses it and the tests read and write it.
#pragma once
#include "adi/ui/export_choices.hpp"
#include "adi/json_reader.hpp"
#include <nlohmann/json.hpp>
#include <map>
#include <optional>
#include <string>
#include <vector>
namespace adi::ui {
class ExportPresets {
  public:
    static constexpr int kVersion = 1;
    // A batch as a preset: the names of its ticked sources (`names` gives each id's) and parts.
    static nlohmann::json toJson(const ExportBatch &b, const ExportChoices &c,
                                 const std::vector<ExportTrack> &tracks) {
        using json = nlohmann::json;
        json sources = json::array(), parts = json::array(), formats = json::array(), pattern = json::array();
        for (const auto id : b.sources)
            for (const auto &t : tracks)
                if (t.id == id)
                    sources.push_back(id == 0 ? std::string("Main") : t.name);
        for (const auto &p : b.parts)
            if (p.on)
                parts.push_back(p.name);
        for (const auto &f : b.formats)
            formats.push_back({{"name", f.name},
                               {"container", f.container},
                               {"sampleRate", f.sampleRate},
                               {"bitDepth", f.bitDepth},
                               {"dither", f.dither},
                               {"normalize", f.normalize},
                               {"mode", f.normalization.mode == render::NormalizeMode::Loudness ? "loudness" : "peak"},
                               {"targetLufs", f.normalization.targetLufs},
                               {"truePeakCeilingDb", f.normalization.truePeakCeilingDb},
                               {"on", f.on}});
        for (const auto &p : b.pattern)
            pattern.push_back(p.kind == ExportNamePart::Kind::Text ? json{{"text", p.text}}
                                                                   : json{{"token", exportTokenName(p.kind)}});
        return {{"version", kVersion},
                {"sources", sources},
                {"parts", parts},
                {"formats", formats},
                {"pattern", pattern},
                {"addNumber", b.addNumber},
                {"throughMix", b.throughMix},
                {"dry", b.dry},
                {"returnsPrinted", b.returnsPrinted},
                {"frozenAsTheyAre", b.frozenAsTheyAre},
                {"countIn", b.countIn},
                {"monoBeside", b.monoBeside},
                {"listFile", b.listFile},
                {"includeTail", c.includeTail},
                {"renderAsLoop", c.renderAsLoop}};
    }
    // A preset put on a batch: its lines and parts ticked where this song has them by name; its cards, name
    // and switches as saved. False, and nothing changed, when it is not a preset this version reads.
    static bool apply(const nlohmann::json &preset, ExportBatch &b, ExportChoices &c,
                      const std::vector<ExportTrack> &tracks) {
        try {
            if (!preset.is_object() || preset.value("version", 0) != kVersion)
                return false;
            ExportBatch next = b;
            next.sources.clear();
            for (const auto &name : preset.at("sources"))
                for (const auto &t : tracks)
                    if (t.hasAudio && (t.id == 0 ? name == "Main" : name == t.name))
                        next.sources.push_back(t.id);
            for (auto &p : next.parts) {
                p.on = false;
                for (const auto &name : preset.at("parts"))
                    p.on = p.on || name == p.name;
            }
            next.formats.clear();
            for (const auto &f : preset.at("formats")) {
                ExportFormat format;
                format.name = f.at("name").get<std::string>();
                format.container = f.at("container").get<std::string>();
                format.sampleRate = f.at("sampleRate").get<int>();
                format.bitDepth = f.at("bitDepth").get<int>();
                format.dither = f.at("dither").get<std::string>();
                format.normalize = f.at("normalize").get<bool>();
                format.normalization.mode = f.at("mode") == "loudness" ? render::NormalizeMode::Loudness
                                                                       : render::NormalizeMode::Peak;
                format.normalization.targetLufs = f.at("targetLufs").get<double>();
                format.normalization.truePeakCeilingDb = f.at("truePeakCeilingDb").get<double>();
                format.on = f.at("on").get<bool>();
                next.formats.push_back(std::move(format));
            }
            next.pattern.clear();
            using K = ExportNamePart::Kind;
            for (const auto &p : preset.at("pattern")) {
                if (p.contains("text")) {
                    next.pattern.push_back({K::Text, p.at("text").get<std::string>()});
                    continue;
                }
                const auto token = p.at("token").get<std::string>();
                for (const auto kind : {K::Song, K::Part, K::Track, K::Tempo, K::Number, K::Format, K::Date, K::Key, K::Preset})
                    if (token == exportTokenName(kind))
                        next.pattern.push_back({kind, {}});
            }
            next.addNumber = preset.at("addNumber").get<bool>();
            next.throughMix = preset.at("throughMix").get<bool>();
            next.dry = preset.at("dry").get<bool>();
            next.returnsPrinted = preset.at("returnsPrinted").get<bool>();
            next.frozenAsTheyAre = preset.at("frozenAsTheyAre").get<bool>();
            next.countIn = preset.at("countIn").get<bool>();
            next.monoBeside = preset.at("monoBeside").get<bool>();
            next.listFile = preset.at("listFile").get<bool>();
            const bool tail = preset.at("includeTail").get<bool>(), loop = preset.at("renderAsLoop").get<bool>();
            b = std::move(next);
            c.includeTail = tail;
            c.renderAsLoop = loop;
            return true;
        } catch (const nlohmann::json::exception &) {
            return false;
        }
    }
    // The user's presets, by name, in their file's text (empty: no file yet). A file that cannot be read gives
    // none and is marked unreadable, so that a save does not overwrite the presets it may still hold.
    void load(const std::string &text) {
        presets_.clear();
        unreadable_ = false;
        if (text.empty())
            return;
        try {
            const auto file = json_reader::parse(text);
            if (file.is_object() && file.contains("presets") && file.at("presets").is_object())
                for (const auto &[name, preset] : file.at("presets").items())
                    presets_[name] = preset;
            else
                unreadable_ = true;
        } catch (const nlohmann::json::exception &) {
            presets_.clear();
            unreadable_ = true;
        }
    }
    // The file is there but could not be read (or opened): its owner must not write over it.
    bool unreadable() const noexcept { return unreadable_; }
    void markUnreadable() noexcept { unreadable_ = true; }
    // What the page and its owner say when a save is refused for that.
    static constexpr const char *kUnreadableRefusal =
        "The export presets file could not be read, so it is left as it is and this preset was not saved. "
        "Move the file aside or mend it, then open Export again.";
    std::string dump() const {
        nlohmann::json presets = nlohmann::json::object();
        for (const auto &[name, preset] : presets_)
            presets[name] = preset;
        return nlohmann::json{{"version", kVersion}, {"presets", presets}}.dump(2);
    }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto &entry : presets_)
            out.push_back(entry.first);
        return out;
    }
    const nlohmann::json *find(const std::string &name) const {
        const auto at = presets_.find(name);
        return at == presets_.end() ? nullptr : &at->second;
    }
    void put(const std::string &name, nlohmann::json preset) { presets_[name] = std::move(preset); }

  private:
    std::map<std::string, nlohmann::json> presets_;
    bool unreadable_ = false;
};
} // namespace adi::ui
