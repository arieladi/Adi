// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix_preset_file.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/device_presets.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/queue.hpp"
#include <atomic>
#include <chrono>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>

namespace adi::mix {
namespace {
constexpr std::size_t stateLimit = 64u * 1024u * 1024u;
constexpr std::size_t fileLimit = 160u * 1024u * 1024u;
void require(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
void valid(const PresetDocument &document, std::string &error) {
    require(document.scope == PresetScope::Function || document.scope == PresetScope::MixSet,
            "unknown preset scope");
    require(document.scope != PresetScope::Function || document.set.functions.size() == 1,
            "function preset must contain exactly one function");
    if (!validatePreset(document.set, error))
        throw std::runtime_error(error);
}
std::string hex(const std::vector<std::uint8_t> &bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string output(bytes.size() * 2, '0');
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        output[2 * i] = digits[bytes[i] >> 4];
        output[2 * i + 1] = digits[bytes[i] & 15];
    }
    return output;
}
int digit(char value) {
    if (value >= '0' && value <= '9')
        return value - '0';
    if (value >= 'a' && value <= 'f')
        return value - 'a' + 10;
    return -1;
}
struct Stage {
    std::filesystem::path directory, file;
    explicit Stage(const std::filesystem::path &parent) {
        static std::atomic<std::uint64_t> serial{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned i = 0; i < 128; ++i) {
            const auto candidate = parent / (".adi-preset-" + std::to_string(stamp) + "-" +
                                             std::to_string(serial.fetch_add(1)));
            std::error_code error;
            if (std::filesystem::create_directory(candidate, error)) {
                directory = candidate;
                file = directory / "preset.tmp";
                return;
            }
            if (error && error != std::errc::file_exists)
                throw std::filesystem::filesystem_error("create preset stage", candidate, error);
        }
        throw std::runtime_error("cannot reserve preset stage");
    }
    ~Stage() {
        std::error_code ignored;
        // Delete only our known file and now-empty directory, never recursively.
        if (!file.empty())
            std::filesystem::remove(file, ignored);
        if (!directory.empty())
            std::filesystem::remove(directory, ignored);
    }
};
} // namespace
std::optional<std::string> encodePreset(const PresetDocument &document, std::string &error) {
    error.clear();
    try {
        require(!audio::onAudioThread, "preset encoding belongs off audio");
        valid(document, error);
        Payload functions = Payload::array();
        for (const auto &function : document.set.functions) {
            Payload states = Payload::object();
            for (const auto &[role, bytes] : function.states)
                states[role] = hex(bytes);
            Payload entry{{"uid", functionInfo(function.kind)->uid},
                          {"parameters", function.parameters}, {"states", std::move(states)}};
            if (function.enabled)
                entry["enabled"] = *function.enabled;
            functions.push_back(std::move(entry));
        }
        Payload root{{"format", "adi.native-presets"},
                     {"version", 1},
                     {"scope", document.scope == PresetScope::Function ? "function" : "mixset"},
                     {"functions", std::move(functions)}};
        auto output = root.dump(2) + '\n';
        require(output.size() <= fileLimit, "encoded preset is excessive");
        return output;
    } catch (const std::exception &e) {
        error = e.what();
        return {};
    }
}
std::optional<PresetDocument> decodePreset(std::string_view input, std::string &error) {
    error.clear();
    try {
        require(!audio::onAudioThread, "preset decoding belongs off audio");
        require(!input.empty() && input.size() <= fileLimit, "preset file is empty or excessive");
        std::size_t events = 0;
        std::vector<std::set<std::string>> objectKeys;
        const auto filter = [&](int depth, Payload::parse_event_t event, Payload &value) {
            require(depth <= 12 && ++events <= 1000000, "preset structure is excessive");
            if (event == Payload::parse_event_t::object_start)
                objectKeys.emplace_back();
            if (event == Payload::parse_event_t::key) {
                const auto &key = value.get_ref<const std::string &>();
                require(key.size() <= 64 && !objectKeys.empty() &&
                            objectKeys.back().insert(key).second,
                        "preset contains duplicate or excessive keys");
            }
            if (event == Payload::parse_event_t::object_end)
                objectKeys.pop_back();
            return true;
        };
        const auto root = Payload::parse(input.begin(), input.end(), filter);
        require(root.is_object() && root.size() == 4 &&
                    root.value("format", "") == "adi.native-presets" && root.contains("version") &&
                    root["version"].is_number_integer() && root["version"] == 1,
                "unknown preset format/version/fields");
        require(root.contains("scope") && root["scope"].is_string() && root.contains("functions") &&
                    root["functions"].is_array() &&
                    root["functions"].size() <= functionCatalog().size(),
                "invalid preset scope/functions");
        PresetDocument document;
        if (root["scope"] == "function")
            document.scope = PresetScope::Function;
        else if (root["scope"] == "mixset")
            document.scope = PresetScope::MixSet;
        else
            throw std::runtime_error("unknown preset scope");
        std::size_t bytes = 0;
        for (const auto &entry : root["functions"]) {
            const bool hasEnabled = entry.contains("enabled");
            require(entry.is_object() && entry.size() == (hasEnabled ? 4u : 3u) &&
                        (!hasEnabled || entry["enabled"].is_boolean()) && entry.contains("uid") &&
                        entry["uid"].is_string() && entry.contains("parameters") &&
                        entry["parameters"].is_object() && entry.contains("states") &&
                        entry["states"].is_object(),
                    "invalid function preset fields");
            const auto *info = functionForUid(entry["uid"].get_ref<const std::string &>());
            require(info != nullptr, "unknown native preset function");
            FunctionPreset function;
            function.kind = info->kind;
            function.enabled = hasEnabled ? std::optional{entry["enabled"].get<bool>()} : std::nullopt;
            for (const auto &[key, value] : entry["parameters"].items()) {
                require(value.is_number(), "preset parameter is not numeric");
                function.parameters.emplace(key, value.get<double>());
            }
            for (const auto &[role, value] : entry["states"].items()) {
                require(value.is_string(), "preset state must use hexadecimal bytes");
                const auto &text = value.get_ref<const std::string &>();
                require(text.size() % 2 == 0 && text.size() / 2 <= stateLimit - bytes,
                        "preset state is invalid or excessive");
                auto &output = function.states[role];
                output.resize(text.size() / 2);
                bytes += output.size();
                for (std::size_t i = 0; i < output.size(); ++i) {
                    const auto high = digit(text[2 * i]), low = digit(text[2 * i + 1]);
                    require(high >= 0 && low >= 0, "invalid preset hexadecimal byte");
                    output[i] = static_cast<std::uint8_t>((high << 4) | low);
                }
            }
            document.set.functions.push_back(std::move(function));
        }
        valid(document, error);
        return document;
    } catch (const std::exception &e) {
        error = e.what();
        return {};
    }
}
std::optional<PresetDocument> readPreset(const std::filesystem::path &path, std::string &error) {
    error.clear();
    try {
        require(!audio::onAudioThread, "preset reading belongs off audio");
        require(std::filesystem::is_regular_file(std::filesystem::symlink_status(path)),
                "choose a regular preset file");
        const auto size = std::filesystem::file_size(path);
        require(size > 0 && size <= fileLimit, "preset file is empty or excessive");
        std::ifstream stream(path, std::ios::binary);
        require(static_cast<bool>(stream), "cannot open preset file");
        std::string input(static_cast<std::size_t>(size), '\0');
        stream.read(input.data(), static_cast<std::streamsize>(input.size()));
        require(stream.gcount() == static_cast<std::streamsize>(input.size()) &&
                    stream.peek() == std::char_traits<char>::eof(),
                "preset changed or could not be read completely");
        return decodePreset(input, error);
    } catch (const std::exception &e) {
        error = e.what();
        return {};
    }
}
PresetFileResult writePreset(const std::filesystem::path &path, const PresetDocument &document,
                             bool replace) {
    PresetFileResult result;
    try {
        require(!audio::onAudioThread, "preset writing belongs off audio");
        require(!path.empty() && path.has_filename() && path.filename() != "." &&
                    path.filename() != "..",
                "preset destination is missing");
        const auto target = std::filesystem::absolute(path).lexically_normal();
        std::optional<media::FileRevision> existing;
        if (replace && std::filesystem::exists(std::filesystem::symlink_status(target))) {
            std::error_code revisionError;
            existing = media::readFileRevision(target, revisionError);
            require(existing.has_value(), "cannot verify the preset selected for replacement");
        }
        auto encoded = encodePreset(document, result.error);
        if (!encoded)
            return result;
        std::filesystem::create_directories(target.parent_path());
        Stage stage(target.parent_path());
        {
            std::ofstream stream(stage.file, std::ios::binary | std::ios::trunc);
            require(static_cast<bool>(stream), "cannot create preset stage");
            stream.write(encoded->data(), static_cast<std::streamsize>(encoded->size()));
            stream.flush();
            require(static_cast<bool>(stream), "cannot write complete preset stage");
            stream.close();
            require(!stream.fail(), "cannot close preset stage");
        }
        media::ReplaceHooks guards;
        if (existing) {
            guards.expectedTarget = existing->identity;
            guards.validateTarget = [&existing](const std::filesystem::path &candidate) {
                std::error_code revisionError;
                if (media::readFileRevision(candidate, revisionError) != existing)
                    return revisionError ? revisionError : std::make_error_code(std::errc::state_not_recoverable);
                return std::error_code{};
            };
        }
        auto published = existing ? media::replaceFile(stage.file, target, std::move(guards))
                                  : media::publishFile(stage.file, target, {}, media::PublishPolicy::AtomicOnly);
        result.ok = published.status == media::PublishStatus::published;
        result.error = std::move(published.error);
        result.warning = std::move(published.warning);
        if (published.status == media::PublishStatus::exists)
            result.error = "preset already exists";
    } catch (const std::exception &e) {
        result.error = e.what();
    }
    return result;
}
std::filesystem::path presetDirectory(const std::filesystem::path &library, std::optional<Function> function) {
    if (library.empty())
        return {};
    if (!function)
        return library / "Presets" / mixSetCatalogueKey;
    const auto *info = functionInfo(*function);
    if (!info)
        return {};
    return library / "Presets" / preset::deviceKey({"internal", std::string(info->uid), {}});
}
std::optional<PresetScope> presetScopeForFile(const std::filesystem::path &file) {
    auto extension = media::pathUtf8(file.extension());
    for (char &ch : extension)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    if (extension == functionPresetExtension) return PresetScope::Function;
    if (extension == mixSetPresetExtension) return PresetScope::MixSet;
    return {};
}
bool isLibraryPresetFile(const std::filesystem::path &library, std::optional<Function> function,
                         const std::filesystem::path &file) {
    namespace fs = std::filesystem;
    const auto directory = presetDirectory(library, function);
    const auto scope = function ? PresetScope::Function : PresetScope::MixSet;
    if (directory.empty() || file.parent_path() != directory || presetScopeForFile(file) != scope)
        return false;
    std::error_code error;
    return fs::is_directory(fs::symlink_status(directory.parent_path(), error)) &&
           fs::is_directory(fs::symlink_status(directory, error)) &&
           fs::is_regular_file(fs::symlink_status(file, error));
}
std::optional<Function> presetKindForLibraryFile(const std::filesystem::path &library,
                                                 const std::filesystem::path &file) {
    if (presetScopeForFile(file) == PresetScope::Function)
        for (const auto &info : functionCatalog())
            if (isLibraryPresetFile(library, info.kind, file))
                return info.kind;
    return {};
}
std::filesystem::path namedPresetFile(const std::filesystem::path &library, std::optional<Function> function,
                                      std::string_view name) {
    namespace fs = std::filesystem;
    require(!audio::onAudioThread, "preset naming belongs off audio");
    const auto directory = presetDirectory(library, function);
    require(!directory.empty(), "choose a User Library before saving a preset");
    require(!name.empty() && name.find('\0') == std::string_view::npos, "a preset needs a name");
    render::NameContext names;
    names.project = std::string(name);
    const auto stem = render::resolveName("{project}", names);
    const auto filename = media::pathFromUtf8(stem + std::string(function ? functionPresetExtension
                                                                        : mixSetPresetExtension));
    render::validateOutputName(filename);
    fs::create_directories(library);
    for (const auto &folder : {directory.parent_path(), directory}) {
        fs::create_directory(folder);
        require(fs::is_directory(fs::symlink_status(folder)), "the preset folder is not an ordinary directory");
    }
    return directory / filename;
}
} // namespace adi::mix
