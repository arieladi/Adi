// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The fade editor's presets (sheet fades-1, 3: "Presets", Save, Delete, "Make this the fade new fades start
// from"). A preset is a saved fade: its curve's points, and its length in the unit it was typed in. Like the
// Export page's presets (export_presets.hpp) it is no project state: the user's fades live in one file of the
// app's data, as JSON, never in the settings registry. The fade new fades start from is kept in the same file.
// No JUCE: the editor uses it and the tests read and write it.
#pragma once
#include "adi/clip_fade_shapes.hpp"
#include "adi/json_reader.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <vector>
namespace adi::ui {
struct FadePreset {
    engine::FadeShape shape;
    double length = 0; // 0: the preset keeps the fade's length as it is
    std::string unit = "ms";
    bool operator==(const FadePreset &) const = default;
};
class FadePresets {
  public:
    static constexpr int kVersion = 1;
    static nlohmann::json toJson(const FadePreset &preset) {
        auto points = nlohmann::json::array();
        for (const auto &point : preset.shape)
            points.push_back({{"position", point.position}, {"gain", point.gain}, {"tension", point.tension}});
        return {{"shape", points}, {"length", preset.length}, {"unit", preset.unit}};
    }
    // A preset as saved; none when it is not one this version reads, or its curve is not a valid fade.
    static std::optional<FadePreset> fromJson(const nlohmann::json &saved) {
        try {
            if (!saved.is_object())
                return std::nullopt;
            FadePreset preset;
            // Read as a clip's own curve is: a list of points of exactly a position, a gain and a tension, each a
            // number, in order between fixed ends (an object of points is not a list, and is no curve).
            preset.shape = clip_fade_shapes::parse(saved.at("shape"));
            if (preset.shape.size() < 2)
                return std::nullopt;
            preset.length = saved.value("length", 0.);
            preset.unit = saved.value("unit", std::string("ms"));
            if (!std::isfinite(preset.length) || preset.length < 0 || (preset.unit != "ms" && preset.unit != "beats"))
                return std::nullopt;
            return preset;
        } catch (const std::exception &) {
            return std::nullopt;
        }
    }
    // The user's fades in their file's text (empty: no file yet). A file that cannot be read, or one written by
    // a newer version, gives none and is marked unreadable, so that a save never writes over the fades it may
    // still hold (as the Export page's presets are kept).
    void load(const std::string &text) {
        presets_.clear();
        start_.reset();
        unreadable_ = false;
        if (text.empty())
            return;
        try {
            const auto file = json_reader::parse(text);
            if (!file.is_object() || !file.contains("version") || !file.at("version").is_number_integer() ||
                file.at("version").get<int>() != kVersion) {
                unreadable_ = true;
                return;
            }
            // Any part this build cannot read makes the whole file unreadable: a save would drop that part.
            if (file.contains("presets")) {
                if (!file.at("presets").is_object()) {
                    unreadable_ = true;
                } else {
                    for (const auto &[name, saved] : file.at("presets").items()) {
                        auto preset = fromJson(saved);
                        if (!preset || name.empty()) {
                            unreadable_ = true;
                            continue;
                        }
                        presets_[name] = std::move(*preset);
                    }
                }
            }
            if (file.contains("start")) {
                start_ = fromJson(file.at("start"));
                if (!start_)
                    unreadable_ = true;
            }
            if (unreadable_) {
                presets_.clear();
                start_.reset();
            }
        } catch (const nlohmann::json::exception &) {
            presets_.clear();
            start_.reset();
            unreadable_ = true;
        }
    }
    // The file is there but could not be read (or opened, or is a newer version's): it is never written over.
    bool unreadable() const noexcept { return unreadable_; }
    void markUnreadable() noexcept { unreadable_ = true; }
    // What the editor and the application say when a change is refused for that.
    static constexpr const char *kUnreadableRefusal =
        "The fade presets file could not be read, so it is left as it is and nothing was saved. "
        "Move the file aside or mend it, then open the fade editor again.";
    std::string dump() const {
        nlohmann::json saved = nlohmann::json::object();
        for (const auto &[name, preset] : presets_)
            saved[name] = toJson(preset);
        nlohmann::json file{{"version", kVersion}, {"presets", saved}};
        if (start_)
            file["start"] = toJson(*start_);
        return file.dump(2);
    }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto &entry : presets_)
            out.push_back(entry.first);
        return out;
    }
    const FadePreset *find(const std::string &name) const {
        const auto at = presets_.find(name);
        return at == presets_.end() ? nullptr : &at->second;
    }
    void put(const std::string &name, FadePreset preset) { presets_[name] = std::move(preset); }
    bool erase(const std::string &name) { return presets_.erase(name) > 0; }
    // The fade a new fade starts from: its curve is given to a fade made where a clip had none.
    const std::optional<FadePreset> &start() const noexcept { return start_; }
    void setStart(std::optional<FadePreset> preset) { start_ = std::move(preset); }

  private:
    std::map<std::string, FadePreset> presets_;
    std::optional<FadePreset> start_;
    bool unreadable_ = false;
};
} // namespace adi::ui
