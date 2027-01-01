// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/rack_presets.hpp"
#include "adi/json_reader.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include "adi/panel_axes.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/queue.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace adi::preset {
namespace fs = std::filesystem;
namespace {
using Json = nlohmann::json;
constexpr std::string_view kDocument = "adi.device-preset";
constexpr std::string_view kExtension = ".adipreset";
constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
// Large enough for every slot of a 32-slot built-in Sampler, including base64
// expansion. Limit file input before handing it to the JSON parser.
constexpr std::uintmax_t kMaxFileBytes = 2ULL * 1024 * 1024 * 1024;

void requireOwner() {
    if (audio::onAudioThread)
        throw std::runtime_error("Device preset file access belongs off the audio thread");
}
bool validText(std::string_view text) {
    return !text.empty() && text.find('\0') == std::string_view::npos;
}
bool hashText(std::string_view text) {
    return text.size() == 64 && std::ranges::all_of(text, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
Json shellId(const Identity &identity) {
    return identity.shellId ? Json(*identity.shellId) : Json(nullptr);
}
std::string stateDigest(std::span<const std::byte> bytes) {
    const auto hash = media::blake3Bytes(bytes);
    if (!hash)
        throw std::runtime_error("Could not hash the device preset state");
    return hash.hex;
}
void checkName(const Preset &preset) {
    if (!validText(preset.name))
        throw std::runtime_error("A device preset needs a name");
    if (!validText(preset.deviceName))
        throw std::runtime_error("A device preset needs a device name");
}
void checkParameter(std::string_view name, double normalized) {
    if (!validText(name) || !std::isfinite(normalized) || normalized < 0.0 || normalized > 1.0)
        throw std::runtime_error("A device preset holds an invalid normalized parameter");
}
void checkState(std::string_view role, std::span<const std::byte> bytes) {
    if (!validText(role) || bytes.empty() ||
        bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("A device preset holds an invalid state role or byte length");
}
void checkPanel(const std::vector<std::string> &ids) {
    std::set<std::string_view> seen;
    for (const auto &id : ids) {
        if (!validText(id))
            throw std::runtime_error("A device preset holds an invalid panel control ID");
        if (!seen.emplace(id).second)
            throw std::runtime_error("Duplicate device preset panel control ID");
    }
}
std::string encode(std::span<const std::byte> bytes) {
    std::string text;
    text.reserve(((bytes.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const bool second = i + 1 < bytes.size();
        const bool third = i + 2 < bytes.size();
        const auto bits = (std::to_integer<unsigned>(bytes[i]) << 16u) |
                          (second ? std::to_integer<unsigned>(bytes[i + 1]) << 8u : 0u) |
                          (third ? std::to_integer<unsigned>(bytes[i + 2]) : 0u);
        text += kBase64[(bits >> 18u) & 63u];
        text += kBase64[(bits >> 12u) & 63u];
        text += second ? kBase64[(bits >> 6u) & 63u] : '=';
        text += third ? kBase64[bits & 63u] : '=';
    }
    return text;
}
unsigned decodeDigit(char c) {
    const auto digit = kBase64.find(c);
    if (digit == std::string_view::npos)
        throw std::runtime_error("Invalid base64 digit in device preset state");
    return static_cast<unsigned>(digit);
}
std::vector<std::byte> decode(std::string_view text) {
    if (text.empty() || text.size() % 4 != 0)
        throw std::runtime_error("Invalid base64 length in device preset state");
    std::vector<std::byte> bytes;
    bytes.reserve((text.size() / 4) * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        const auto a = decodeDigit(text[i]);
        const auto b = decodeDigit(text[i + 1]);
        const bool padThird = text[i + 2] == '=';
        const bool padFourth = text[i + 3] == '=';
        const auto c = padThird ? 0u : decodeDigit(text[i + 2]);
        const auto d = padFourth ? 0u : decodeDigit(text[i + 3]);
        if ((padThird && (!padFourth || (b & 15u) != 0u)) ||
            (padFourth && (i + 4 != text.size() || (c & 3u) != 0u)))
            throw std::runtime_error("Invalid base64 padding in device preset state");
        const auto bits = (a << 18u) | (b << 12u) | (c << 6u) | d;
        bytes.push_back(static_cast<std::byte>((bits >> 16u) & 255u));
        if (!padThird)
            bytes.push_back(static_cast<std::byte>((bits >> 8u) & 255u));
        if (!padFourth)
            bytes.push_back(static_cast<std::byte>(bits & 255u));
    }
    return bytes;
}
void checkContainer(const Preset &preset, unsigned depth) {
    if (preset.mpeZone && (!preset.mpeZone->valid() ||
        (preset.device.format != "vst3" && preset.device.format != "clap")))
        throw std::runtime_error("Invalid plug-in MPE zone in device preset");
    if (depth > 32) throw std::runtime_error("Too many nested racks in a preset");
    if (preset.axes != panel::Axes{}) {
        if (preset.device.format == "internal")
            throw std::runtime_error("Only hosted plug-ins can have X-Y assignments");
        if (preset.panel)
            for (const auto &id : preset.axes)
                if (!id.empty() && std::ranges::find(*preset.panel, id) == preset.panel->end())
                    throw std::runtime_error("An X-Y parameter is missing from the preset panel");
    }
    const auto *info = preset.device.format == "internal" ? findBrowserDevice(preset.device.uid) : nullptr;
    if (info && !info->rackKind.empty()) {
        if (preset.device.shellId || !preset.state.empty() || !preset.parameters.empty() || preset.panel)
            throw std::runtime_error("A rack cannot hold plug-in state");
        if (preset.chainSelector && (!std::isfinite(*preset.chainSelector) ||
            *preset.chainSelector < 0 || *preset.chainSelector > 1))
            throw std::runtime_error("Invalid Rack Chain Selector.");
    } else if (!preset.chains.empty() || preset.chainSelector) {
        throw std::runtime_error("Only a rack preset can own chains");
    }
    // DEV-02 stores the two fade endpoints inside the inclusive MIDI range.
    for (const auto &chain : preset.chains) {
        const auto gainValid = [](double db) { return db >= -150 && db <= 6; };
        if (!gainValid(chain.volumeDb) || !(chain.pan >= -1 && chain.pan <= 1))
            throw std::runtime_error("Invalid Rack chain mix.");
        if (chain.drum) {
            const auto& pad = *chain.drum;
            if (!info || info->rackKind != "drum" || (pad.isReturn && (pad.receive || chain.sends.size() > 1)) ||
                (!pad.receive && (pad.play || pad.choke)) ||
                (pad.receive && (*pad.receive < 0 || *pad.receive > 127)) ||
                (pad.play && (*pad.play < 0 || *pad.play > 127)) ||
                (pad.choke && (*pad.choke < 1 || *pad.choke > 16)))
                throw std::runtime_error("Invalid Drum Rack mapping.");
        }
        for (const auto& [target, db] : chain.sends) {
            if (!chain.drum || !gainValid(db) || (!chain.drum->isReturn && (target >= preset.chains.size() ||
                !preset.chains[target].drum || !preset.chains[target].drum->isReturn)))
                throw std::runtime_error("Invalid Drum Rack send.");
        }
        for (const auto *zone : {&chain.keyZone, &chain.velZone, &chain.chainZone}) {
            if (!*zone) continue;
            const auto &[low, high, lowFade, highFade] = **zone;
            if (low > lowFade || lowFade > highFade || highFade > high || high > 127)
                throw std::runtime_error("The chain's fade endpoints must be in order inside its zone.");
        }
    }
}
Json encodePreset(const Preset &preset, const std::string &key, unsigned depth = 0) {
    checkContainer(preset, depth);
    auto parameters = Json::array();
    for (const auto &[id, normalized] : preset.parameters) {
        checkParameter(id, normalized);
        parameters.push_back({{"id", id}, {"norm", normalized}});
    }
    auto state = Json::array();
    for (const auto &[role, bytes] : preset.state) {
        checkState(role, bytes);
        state.push_back({{"role", role}, {"blake3", stateDigest(bytes)}, {"base64", encode(bytes)}});
    }
    Json document{{"format", std::string(kDocument)}, {"version", 1}, {"name", preset.name}, {"deviceKey", key},
                  {"device", {{"format", preset.device.format}, {"uid", preset.device.uid},
                              {"shellId", shellId(preset.device)},
                              {"name", builtinDisplayName(preset.device.format, preset.device.uid, preset.deviceName)}}},
                  {"parameters", std::move(parameters)}, {"state", std::move(state)}};
    if (preset.mpeZone) {
        document["mpeZone"] = preset.mpeZone->upper ? "upper" : "lower";
        document["mpeMembers"] = preset.mpeZone->memberCount;
    }
    if (preset.infoText)
        document["infoText"] = *preset.infoText;
    if (preset.chainSelector) document["chainSelector"] = *preset.chainSelector;
    if (const auto encoded = panel::encodeAxes(preset.axes); !encoded.is_null()) {
        (void)panel::readAxes(encoded);
        document["axes"] = encoded;
    }
    if (preset.panel) {
        checkPanel(*preset.panel);
        document["panel"] = *preset.panel;
    }
    for (const auto &chain : preset.chains) {
        Json row{{"name", chain.name}, {"muted", chain.muted}, {"soloed", chain.soloed}, {"devices", Json::array()}};
        if (chain.color) row["color"] = *chain.color;
        if (chain.volumeDb != 0.0) row["volumeDb"] = chain.volumeDb;
        if (chain.pan != 0.0) row["pan"] = chain.pan;
        if (chain.drum) {
            const auto& pad = *chain.drum;
            Json mapping{{"return", pad.isReturn}};
            if (pad.receive) mapping["receive"] = *pad.receive;
            if (pad.play) mapping["play"] = *pad.play;
            if (pad.choke) mapping["choke"] = *pad.choke;
            for (const auto& [target, db] : chain.sends)
                mapping["sends"].push_back({{"target", target}, {"db", db}});
            row["drum"] = std::move(mapping);
        }
        if (chain.infoText) row["infoText"] = *chain.infoText;
        if (chain.keyZone) row["keyZone"] = *chain.keyZone;
        if (chain.velZone) row["velZone"] = *chain.velZone;
        if (chain.chainZone) row["chainZone"] = *chain.chainZone;
        for (const auto &child : chain.devices) {
            checkName(child.preset);
            Json item{{"name", child.name}, {"enabled", child.enabled},
                      {"preset", encodePreset(child.preset, deviceKey(child.preset.device), depth + 1)}};
            if (!child.route.empty()) item["route"] = child.route;
            if (!child.presetName.empty()) item["presetName"] = child.presetName;
            row["devices"].push_back(std::move(item));
        }
        document["chains"].push_back(std::move(row));
    }
    return document;
}
std::optional<Zone> readZone(const Json &row, const char *key) {
    const auto field = row.find(key);
    if (field == row.end()) return {};
    Zone zone{};
    if (!field->is_array() || field->size() != zone.size())
        throw std::runtime_error("A chain zone needs four bytes");
    for (std::size_t i = 0; i < zone.size(); ++i) {
        const auto &byte = field->at(i);
        if (!byte.is_number_integer() || byte < 0 || byte > 255)
            throw std::runtime_error("Invalid chain zone byte");
        zone[i] = byte.get<std::uint8_t>();
    }
    return zone;
}
Preset decodePreset(const Json &json, const fs::path &file, unsigned depth = 0) {
    if (depth > 32) throw std::runtime_error("Too many nested racks in a preset");
    const auto &format = json.at("format");
    if (!format.is_string() || format.get_ref<const std::string &>() != kDocument ||
        !json.at("version").is_number_integer() || json.at("version") != 1)
        throw std::runtime_error("Unsupported ADI device preset version");
    const auto &device = json.at("device");
    Preset preset;
    preset.name = json.at("name").get<std::string>();
    preset.deviceName = device.at("name").get<std::string>();
    preset.device.format = device.at("format").get<std::string>();
    preset.device.uid = device.at("uid").get<std::string>();
    preset.name = builtinDisplayName(preset.device.format, preset.device.uid, preset.name);
    preset.deviceName = builtinDisplayName(preset.device.format, preset.device.uid, preset.deviceName);
    const auto &shell = device.at("shellId");
    if (!shell.is_null()) {
        if (!shell.is_number_integer() ||
            (shell.is_number_unsigned() &&
             shell.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())))
            throw std::runtime_error("Invalid device preset shell identity");
        preset.device.shellId = shell.get<std::int64_t>();
    }
    const auto key = deviceKey(preset.device);
    // A standalone preset can be read from any folder. Under the managed
    // Presets tree it must agree with the key by which the Browser listed it.
    const auto folder = file.parent_path();
    const auto folderKey = media::pathUtf8(folder.filename());
    if (json.at("deviceKey").get<std::string>() != key ||
        (folder.parent_path().filename() == "Presets" && hashText(folderKey) && folderKey != key))
        throw std::runtime_error("The device preset identity does not match its key");
    checkName(preset);
    const auto &parameters = json.at("parameters");
    const auto &state = json.at("state");
    if (!parameters.is_array() || !state.is_array())
        throw std::runtime_error("Invalid parameter or state list in device preset");
    if (json.contains("mpeZone") || json.contains("mpeMembers")) {
        const auto zone = json.at("mpeZone").get<std::string>();
        const auto &members = json.at("mpeMembers");
        if ((zone != "lower" && zone != "upper") || !members.is_number_integer() || members < 1 || members > 15)
            throw std::runtime_error("Invalid MPE zone or member count in device preset");
        preset.mpeZone = engine::MpeOutputZone{zone == "upper", members.get<std::uint8_t>()};
    }
    if (const auto note = json.find("infoText"); note != json.end())
        preset.infoText = note->get<std::string>();
    if (json.contains("axes")) preset.axes = panel::readAxes(json.at("axes"));
    if (const auto panel = json.find("panel"); panel != json.end() && !panel->is_null()) {
        if (!panel->is_array())
            throw std::runtime_error("Invalid panel control list in device preset");
        preset.panel = panel->get<std::vector<std::string>>();
        checkPanel(*preset.panel);
    }
    for (const auto &parameter : parameters) {
        const auto id = parameter.at("id").get<std::string>();
        const auto &value = parameter.at("norm");
        if (!value.is_number())
            throw std::runtime_error("A device preset holds a nonnumeric parameter");
        const auto normalized = value.get<double>();
        checkParameter(id, normalized);
        if (!preset.parameters.emplace(id, normalized).second)
            throw std::runtime_error("Duplicate device preset parameter");
    }
    for (const auto &role : state) {
        const auto name = role.at("role").get<std::string>();
        const auto &text = role.at("base64").get_ref<const std::string &>();
        auto bytes = decode(text);
        checkState(name, bytes);
        if (role.at("blake3").get<std::string>() != stateDigest(bytes))
            throw std::runtime_error("Device preset state hash does not match its bytes");
        if (!preset.state.emplace(name, std::move(bytes)).second)
            throw std::runtime_error("Duplicate device preset state role");
    }
    if (json.contains("chainSelector")) preset.chainSelector = json.at("chainSelector").get<double>();
    if (const auto chains = json.find("chains"); chains != json.end()) {
        if (!chains->is_array()) throw std::runtime_error("Invalid rack chain list");
        for (const auto &row : *chains) {
            auto &chain = preset.chains.emplace_back();
            chain.name = row.at("name").get<std::string>();
            if (const auto note = row.find("infoText"); note != row.end())
                chain.infoText = note->get<std::string>();
            chain.muted = row.at("muted").get<bool>();
            chain.soloed = row.at("soloed").get<bool>();
            if (const auto color = row.find("color"); color != row.end()) {
                if (!color->is_number_integer() || *color < 0 || *color >= 70)
                    throw std::runtime_error("Invalid chain colour");
                chain.color = color->get<std::int64_t>();
            }
            chain.volumeDb = row.value("volumeDb", 0.0);
            chain.pan = row.value("pan", 0.0);
            if (const auto pad = row.find("drum"); pad != row.end()) {
                auto& mapping = chain.drum.emplace();
                mapping.isReturn = pad->at("return").get<bool>();
                const auto number = [&](const char* field) -> std::optional<std::int64_t> {
                    if (!pad->contains(field)) return {};
                    const auto& n = pad->at(field);
                    if (!n.is_number_integer() || n < 0 || n > 127)
                        throw std::runtime_error("Invalid Drum Rack note or choke group.");
                    return n.get<std::int64_t>();
                };
                mapping.receive = number("receive");
                mapping.play = number("play");
                mapping.choke = number("choke");
                if (const auto sends = pad->find("sends"); sends != pad->end()) {
                    if (!sends->is_array()) throw std::runtime_error("Invalid Drum Rack sends.");
                    for (const auto& send : *sends) {
                        const auto& target = send.at("target");
                        if (!target.is_number_unsigned() || target > std::numeric_limits<std::size_t>::max() ||
                            !chain.sends.emplace(target.get<std::size_t>(), send.at("db").get<double>()).second)
                            throw std::runtime_error("Invalid or duplicate Drum Rack send.");
                    }
                }
            }
            chain.keyZone = readZone(row, "keyZone");
            chain.velZone = readZone(row, "velZone");
            chain.chainZone = readZone(row, "chainZone");
            if (!row.at("devices").is_array()) throw std::runtime_error("Invalid chain device list");
            for (const auto &item : row.at("devices")) {
                auto &child = chain.devices.emplace_back();
                child.name = item.at("name").get<std::string>();
                child.enabled = item.at("enabled").get<bool>();
                child.route = item.value("route", std::string{});
                child.presetName = item.value("presetName", std::string{});
                child.preset = decodePreset(item.at("preset"), {}, depth + 1);
            }
        }
    }
    checkContainer(preset, depth);
    return preset;
}
void ensureDirectory(const fs::path &path) {
    fs::create_directory(path);
    if (!fs::is_directory(fs::symlink_status(path)))
        throw std::runtime_error("The preset folder is not an ordinary directory");
}
bool hasExtension(const fs::path &path) {
    auto ext = media::pathUtf8(path.extension());
    for (char &c : ext)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return ext == kExtension;
}
class PresetStage {
  public:
    explicit PresetStage(const fs::path &parent) {
        static std::atomic<std::uint64_t> sequence{0};
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int attempt = 0; attempt < 128; ++attempt) {
            auto candidate = parent / (".adi-preset-" + std::to_string(tick) + "-" +
                                       std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)));
            if (fs::create_directory(candidate)) {
                folder_ = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("Could not reserve a private device preset file");
    }
    ~PresetStage() {
        std::error_code ignored;
        fs::remove_all(folder_, ignored);
    }
    PresetStage(const PresetStage &) = delete;
    PresetStage &operator=(const PresetStage &) = delete;
    fs::path file() const { return folder_ / "preset.tmp"; }

  private:
    fs::path folder_;
};
void writeDocument(const fs::path &file, const Json &document) {
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream << std::setw(2) << document << '\n';
    stream.close();
    if (fs::file_size(file) > kMaxFileBytes)
        throw std::runtime_error("The device preset file is too large to save");
}
fs::path defaultPath(const fs::path &library, const std::string &key) {
    return library / "Defaults" / "Devices" / (key + std::string(kExtension));
}
} // namespace

bool hasFilterLowCut(const Preset &preset) {
    if (preset.parameters.contains("43")) return true;
    const auto state = preset.state.find("state");
    if (state == preset.state.end()) return false;
    return json_reader::fromCbor(state->second).at("params").contains("43");
}

Preset captureChain(const Store &store, const rows::Model &model, std::int64_t rack, std::optional<std::int64_t> chain,
                    const ReadChild &readChild) {
    const bool hasInfo = store.db().tableExists("object_info");
    const auto note = [&](const char *query, std::int64_t id) -> std::optional<std::string> {
        if (!hasInfo) return {};
        SQLite::Statement text(store.db(), query);
        text.bind(1, id);
        if (!text.executeStep()) return {};
        return text.getColumn(0).getString();
    };
    const auto capture = [&](const auto &self, const rows::Device &device, unsigned depth) -> Preset {
        if (depth > 32) throw std::runtime_error("Too many nested racks to save a preset.");
        Preset result;
        if (!device.isRack) {
            const auto ref = std::ranges::find(model.pluginRefs, device.pluginRefId.value_or(0), &rows::PluginRef::id);
            if (ref == model.pluginRefs.end()) throw std::runtime_error("A chain device has no plug-in reference.");
            result.device = {ref->format, ref->uid, ref->shellId};
            result.deviceName = ref->name;
            if (!readChild || !readChild(device.id, result)) {
                for (const auto &param : model.pluginParams)
                    if (param.deviceId == device.id) result.parameters.emplace(param.paramId, param.normalized);
                for (const auto &stream : model.pluginState) {
                    if (stream.deviceId != device.id) continue;
                    auto bytes = store.getStateBlob(stream.hash);
                    if (!bytes || stateDigest(*bytes) != stream.hash)
                        throw std::runtime_error("A chain device's state is missing or damaged.");
                    result.state.emplace(stream.role, std::move(*bytes));
                }
                // A dormant device can have just a Type mirror row. Encode its
                // ordinal on the scale the receiving preset reader will see.
                if (ref->format == "internal" && ref->uid == "org.adidaw.builtin.auto-filter") {
                    const auto type = std::ranges::find_if(model.pluginParams, [&](const auto &param) {
                        return param.deviceId == device.id && param.paramId == "1";
                    });
                    if (type != model.pluginParams.end()) {
                        const double choice = std::round(type->real.value_or(type->normalized * 9));
                        const bool extended = hasFilterLowCut(result);
                        if (!extended && choice == 10) result.parameters["43"] = std::log(120./20) / std::log(20000./20);
                        result.parameters["1"] = choice / (extended || choice == 10 ? 10 : 9);
                    }
                }
                // A parameter-only Utility otherwise looks like v1 to the
                // Channel migrator. Preserve an existing state byte for byte.
                if (ref->format == "internal" && ref->uid == "org.adidaw.builtin.utility" &&
                    !ref->version.empty() && ref->version != "1" && !result.state.contains("state")) {
                    const auto data = Json::to_cbor(Json{{"uid", ref->uid}, {"version", 1},
                                                         {"parameterVersion", 2}, {"params", Json::object()}});
                    const auto bytes = std::as_bytes(std::span(data));
                    result.state["state"].assign(bytes.begin(), bytes.end());
                }
            }
            if (const auto zone = model.deviceMpeZones.find(device.id); zone != model.deviceMpeZones.end())
                result.mpeZone = zone->second;
            for (const auto &panel : model.devicePanels)
                if (panel.deviceId == device.id) result.panel = panel.params;
            if (const auto axes = model.panelAxes.find(device.id); axes != model.panelAxes.end())
                result.axes = axes->second;
        } else {
            const auto entries = browserCatalog();
            const auto info = std::ranges::find(entries, device.rackKind.value_or(""), &BuiltinInfo::rackKind);
            if (info == entries.end() || info->rackKind.empty())
                throw std::runtime_error("This rack has no recognised type.");
            result.device = {"internal", std::string(info->uid), {}};
            result.deviceName = info->name;
            for (const auto& parameter : model.pluginParams)
                if (parameter.deviceId == device.id && parameter.paramId == "chain_selector")
                    result.chainSelector = parameter.normalized;
            std::map<std::int64_t, std::size_t> positions;
            for (const auto& sibling : model.deviceChains)
                if (sibling.parentDeviceId == device.id && (depth != 0 || !chain || sibling.id == *chain))
                    positions.emplace(sibling.id, positions.size());
            for (const auto &row : model.deviceChains) {
                if (row.parentDeviceId != device.id || (depth == 0 && chain && row.id != *chain)) continue;
                auto &saved = result.chains.emplace_back();
                saved.name = row.name;
                saved.color = row.color;
                saved.infoText = note("SELECT text FROM object_info WHERE chain_id=?", row.id);
                saved.muted = row.muted;
                saved.soloed = row.soloed;
                saved.volumeDb = row.volumeDb;
                saved.pan = row.pan;
                saved.drum = row.drum;
                for (const auto& send : row.drumSends) {
                    if (send.returnChain && positions.contains(*send.returnChain)) {
                        saved.sends.emplace(positions.at(*send.returnChain), send.gainDb);
                    } else if (send.returnTrack) {
                        SQLite::Statement returns(store.db(), "SELECT id FROM tracks WHERE kind='return' ORDER BY index_in_parent,id");
                        std::size_t position = 0;
                        bool found = false;
                        while (returns.executeStep()) {
                            if (returns.getColumn(0).getInt64() == *send.returnTrack) { found = true; break; }
                            ++position;
                        }
                        if (!found) throw std::runtime_error("Missing song return for a Drum Rack send.");
                        saved.sends.emplace(position, send.gainDb);
                    } else {
                        throw std::runtime_error("Save the entire Rack to include its drum returns.");
                    }
                }
                SQLite::Statement zones(store.db(), "SELECT key_zone,vel_zone,chain_zone FROM device_chains WHERE id=?");
                zones.bind(1, row.id);
                if (!zones.executeStep()) throw std::runtime_error("The rack chain changed.");
                const auto read = [&](int index) -> std::optional<Zone> {
                    const auto value = zones.getColumn(index);
                    if (value.isNull()) return {};
                    Zone zone{};
                    if (value.getBytes() != static_cast<int>(zone.size()))
                        throw std::runtime_error("Invalid stored chain zone.");
                    std::copy_n(static_cast<const std::uint8_t *>(value.getBlob()), zone.size(), zone.begin());
                    return zone;
                };
                saved.keyZone = read(0);
                saved.velZone = read(1);
                saved.chainZone = read(2);
                for (const auto &child : model.devices) {
                    if (child.chainId != row.id) continue;
                    auto &item = saved.devices.emplace_back();
                    item.name = child.name;
                    item.enabled = child.enabled;
                    item.presetName = child.presetName;
                    item.preset = self(self, child, depth + 1);
                    for (const auto &route : model.deviceRoutes)
                        if (route.deviceId == child.id) item.route = route.route;
                }
            }
        }
        // The enclosing rack is only a container when saving a single chain.
        if (depth != 0 || !chain)
            result.infoText = note("SELECT text FROM object_info WHERE device_id=?", device.id);
        result.name = device.name.empty() ? result.deviceName : device.name;
        return result;
    };
    const auto owner = std::ranges::find(model.devices, rack, &rows::Device::id);
    if (owner == model.devices.end() || !owner->isRack) throw std::runtime_error("Select a rack.");
    auto preset = capture(capture, *owner, 0);
    if (chain && preset.chains.size() != 1) throw std::runtime_error("That chain no longer belongs to this rack.");
    return preset;
}

std::string deviceKey(const Identity &identity) {
    if ((identity.format != "internal" && identity.format != "clap" && identity.format != "vst3") ||
        !validText(identity.uid))
        throw std::runtime_error("Unsupported or missing device preset identity");
    const auto text = Json::array({identity.format, identity.uid, shellId(identity)}).dump();
    return stateDigest(std::as_bytes(std::span(text.data(), text.size())));
}
std::vector<Entry> list(const fs::path &library) {
    requireOwner();
    std::vector<Entry> entries;
    if (library.empty())
        return entries;
    const auto presets = library / "Presets";
    if (!fs::is_directory(fs::symlink_status(presets)))
        return entries;
    const auto eqKey = deviceKey({"internal", std::string(kBuiltinEqUid), {}});
    for (const auto &directory : fs::directory_iterator(presets)) {
        const auto key = media::pathUtf8(directory.path().filename());
        if (!hashText(key) || !fs::is_directory(directory.symlink_status()))
            continue;
        for (const auto &file : fs::directory_iterator(directory.path())) {
            if (!hasExtension(file.path()) || !fs::is_regular_file(file.symlink_status()))
                continue;
            auto name = media::pathUtf8(file.path().stem());
            if (key == eqKey && name == kLegacyBuiltinEqName)
                name = kBuiltinEqName;
            entries.push_back({key, std::move(name), file.path()});
        }
    }
    std::ranges::sort(entries, [](const auto &left, const auto &right) {
        return std::tie(left.deviceKey, left.name, left.path) < std::tie(right.deviceKey, right.name, right.path);
    });
    return entries;
}
static Json readDocument(const fs::path &file) {
    requireOwner();
    if (!hasExtension(file) || !fs::is_regular_file(fs::symlink_status(file)))
        throw std::runtime_error("Choose an ADI device preset file");
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream)
        throw std::runtime_error("Could not open the device preset");
    const auto length = static_cast<std::streamoff>(stream.tellg());
    if (length < 0 || static_cast<std::uintmax_t>(length) > kMaxFileBytes)
        throw std::runtime_error("The device preset file is too large to open");
    stream.seekg(0);
    try {
        return json_reader::parse(json_reader::readAll(stream));
    } catch (const Json::exception &error) {
        throw std::runtime_error(std::string("Invalid ADI device preset: ") + error.what());
    }
}
Preset read(const fs::path &file) {
    try {
        return decodePreset(readDocument(file), file);
    } catch (const Json::exception &error) {
        throw std::runtime_error(std::string("Invalid ADI device preset: ") + error.what());
    }
}
fs::path write(const fs::path &library, const Preset &preset) {
    requireOwner();
    if (library.empty())
        throw std::runtime_error("Set the User Library folder before saving presets");
    checkName(preset);
    const auto key = deviceKey(preset.device);
    render::NameContext names;
    names.project = preset.name;
    const auto stem = render::resolveName("{project}", names);
    const auto targetFor = [&](unsigned index) {
        const auto suffix = index <= 1 ? std::string() : " (" + std::to_string(index) + ")";
        auto name = media::pathFromUtf8(stem + suffix + std::string(kExtension));
        render::validateOutputName(name);
        return name;
    };
    const auto preferred = targetFor(1);
    const auto document = encodePreset(preset, key);
    fs::create_directories(library);
    const auto presets = library / "Presets";
    ensureDirectory(presets);
    const auto directory = presets / key;
    ensureDirectory(directory);
    const PresetStage stage(directory);
    writeDocument(stage.file(), document);
    for (unsigned index = 1; index <= 10000; ++index) {
        const auto target = directory / (index == 1 ? preferred : targetFor(index));
        const auto result = media::publishFile(stage.file(), target, {}, media::PublishPolicy::AtomicOnly);
        if (result.status == media::PublishStatus::published)
            return target;
        if (result.status != media::PublishStatus::exists)
            throw std::runtime_error("Could not save the device preset: " + result.error);
    }
    throw std::runtime_error("No unused name is available for the device preset");
}
std::optional<Preset> readDefault(const fs::path &library, const Identity &identity) {
    requireOwner();
    if (library.empty())
        return std::nullopt;
    const auto file = defaultPath(library, deviceKey(identity));
    const auto directory = file.parent_path();
    for (const auto &folder : {directory.parent_path(), directory}) {
        const auto status = fs::symlink_status(folder);
        if (!fs::exists(status))
            return std::nullopt;
        if (!fs::is_directory(status))
            throw std::runtime_error("The device defaults folder is not an ordinary directory");
    }
    if (!fs::exists(fs::symlink_status(file)))
        return std::nullopt;
    auto loaded = read(file);
    if (loaded.device != identity)
        throw std::runtime_error("The default preset does not match this device");
    return loaded;
}
static void publishDefault(const fs::path &file, const Json &document) {
    const auto directory = file.parent_path();
    const PresetStage stage(directory);
    writeDocument(stage.file(), document);
    auto result = media::publishFile(stage.file(), file, {}, media::PublishPolicy::AtomicOnly);
    if (result.status == media::PublishStatus::exists)
        result = media::replaceFile(stage.file(), file);
    if (result.status != media::PublishStatus::published)
        throw std::runtime_error("Could not save the default device preset: " + result.error);
}
fs::path writeDefault(const fs::path &library, const Preset &preset) {
    requireOwner();
    if (library.empty())
        throw std::runtime_error("Set the User Library folder before saving a device default");
    checkName(preset);
    const auto key = deviceKey(preset.device);
    const auto file = defaultPath(library, key);
    const auto directory = file.parent_path();
    const auto document = encodePreset(preset, key);
    fs::create_directories(library);
    ensureDirectory(directory.parent_path());
    ensureDirectory(directory);
    publishDefault(file, document);
    return file;
}

namespace {
fs::path defaultFolder(const fs::path &library, const char *group, const char *name, bool create) {
    requireOwner();
    if (library.empty()) {
        if (create) throw std::runtime_error("Choose a User Library folder first.");
        return {};
    }
    if (create) fs::create_directories(library);
    auto directory = library;
    for (const auto *component : {"Defaults", group, name}) {
        directory /= component;
        if (create) ensureDirectory(directory);
        else {
            const auto status = fs::symlink_status(directory);
            if (!fs::exists(status)) return {};
            if (!fs::is_directory(status)) throw std::runtime_error("Invalid defaults folder");
        }
    }
    return directory;
}
fs::path trackFile(const fs::path &library, bool midi, bool create) {
    const auto folder = defaultFolder(library, "Creating Tracks", midi ? "MIDI Track" : "Audio Track", create);
    if (folder.empty()) return {};
    return folder / (midi ? "Default MIDI Track.adipreset" : "Default Audio Track.adipreset");
}
fs::path sampleFile(const fs::path &library, bool drumRack, bool create) {
    const auto folder = defaultFolder(library, "Dropping Samples", drumRack ? "On Drum Rack" : "On Device View", create);
    if (folder.empty()) return {};
    fs::path file;
    for (const auto &item : fs::directory_iterator(folder)) {
        if (!hasExtension(item.path())) continue;
        if (!file.empty() || !fs::is_regular_file(item.symlink_status()))
            throw std::runtime_error("Keep one instrument preset in the sample drop folder.");
        file = item.path();
    }
    return create && file.empty() ? folder / "Default.adipreset" : file;
}
void checkSampler(const Identity &device) {
    if (device.format != "internal" || device.shellId ||
        (device.uid != "org.adidaw.builtin.oneshot" && device.uid != "org.adidaw.builtin.sampler"))
        throw std::runtime_error("Choose an empty OneShot or Sampler.");
}
} // namespace

std::optional<TrackDefault> readTrackDefault(const fs::path &library, bool midi) {
    const auto file = trackFile(library, midi, false);
    if (file.empty() || !fs::exists(fs::symlink_status(file))) return std::nullopt;
    const auto doc = readDocument(file);
    if (doc.at("format") != "adi.track-default" || doc.at("version") != 1 ||
        doc.at("midi") != midi || !doc.at("devices").is_array())
        throw std::runtime_error("Invalid track default");
    TrackDefault chain;
    for (const auto &item : doc.at("devices"))
        chain.push_back({decodePreset(item.at("preset"), file), item.at("enabled").get<bool>()});
    return chain;
}
void writeTrackDefault(const fs::path &library, bool midi, const TrackDefault &chain) {
    const auto file = trackFile(library, midi, true);
    Json devices = Json::array();
    for (const auto &item : chain) {
        checkName(item.preset);
        devices.push_back({{"enabled", item.enabled}, {"preset", encodePreset(item.preset, deviceKey(item.preset.device))}});
    }
    publishDefault(file, {{"format", "adi.track-default"}, {"version", 1}, {"midi", midi}, {"devices", std::move(devices)}});
}
std::optional<Preset> readSampleDrop(const fs::path &library, bool drumRack) {
    const auto file = sampleFile(library, drumRack, false);
    if (file.empty()) return std::nullopt;
    auto preset = read(file);
    checkSampler(preset.device);
    return preset;
}
void writeSampleDrop(const fs::path &library, bool drumRack, const Preset &preset) {
    checkSampler(preset.device);
    checkName(preset);
    const auto file = sampleFile(library, drumRack, true);
    publishDefault(file, encodePreset(preset, deviceKey(preset.device)));
}
} // namespace adi::preset
