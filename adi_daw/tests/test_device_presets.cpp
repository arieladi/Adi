// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/device_presets.hpp"
#include "adi/json_reader.hpp"
#include "adi/media/media_ops.hpp"
#include "temp_directory.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
namespace preset = adi::preset;
using Json = nlohmann::json;
int checks = 0, failures = 0;
void check(bool result, const char *message) {
    ++checks;
    if (!result) {
        ++failures;
        std::printf("FAIL %s\n", message);
    }
}
template <class Action> bool refuses(Action action) {
    try {
        action();
        return false;
    } catch (const std::exception &error) {
        return *error.what() != '\0';
    }
}
void copyJson(const fs::path &output, const Json &document) {
    std::ofstream file(output, std::ios::binary);
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file << document;
    file.close();
}
// SC-308. A chain is listed under its parent rack. Each device carries its
// own portable preset, even when it has no running instance in the song.
void rackChainPreset() {
    const adi::test::TempDirectory temp("device_presets", "rack-chain");
    const auto library = temp.path() / "User Library";
    const auto json = [](const fs::path &path) {
        std::ifstream file(path, std::ios::binary);
        return Json::parse(file);
    };
    preset::Preset leaf;
    leaf.device = {"internal", "org.adidaw.builtin.utility", {}};
    leaf.name = leaf.deviceName = "Utility";
    leaf.parameters = {{"11", .75}};
    leaf.state = {{"state", {std::byte{0}, std::byte{0x42}}}};
    leaf.panel = {"11"};
    const auto device = json(preset::write(library, leaf));
    preset::Preset rack;
    rack.device = {"internal", "org.adidaw.rack.audio-effect", {}};
    rack.name = "Parallel";
    rack.deviceName = "Audio Effect Rack";
    const auto file = preset::write(library, rack);
    auto doc = json(file);
    const Json child{{"name", "Gain"}, {"enabled", false}, {"preset", device}};
    const Json chain{{"name","Parallel"}, {"color",0}, {"muted",true}, {"soloed",false},
                     {"keyZone",{0,65,0,3}}, {"devices",Json::array({child})}};
    doc["chains"] = Json::array({chain});
    copyJson(file, doc);
    const auto restored = json(preset::write(library, preset::read(file)));
    check(restored.contains("chains") && restored.at("chains") == doc.at("chains"),
          "SC-308: a Browser chain preset round-trips the chain and the complete device setting");
    auto broken = doc;
    broken["axes"] = {"a", "b"};
    copyJson(file, broken);
    check(refuses([&] { (void)preset::read(file); }), "SC-326: a rack cannot claim hosted axes");
    broken = doc;
    broken["chains"][0]["devices"][0]["preset"]["state"][0]["blake3"] = "bad";
    copyJson(file, broken);
    check(refuses([&] { (void)preset::read(file); }), "SC-308: a damaged child state is refused");
    broken = doc;
    broken["chains"][0]["keyZone"] = {0, 60};
    copyJson(file, broken);
    check(refuses([&] { (void)preset::read(file); }), "SC-308: an incomplete chain zone is refused");
    broken["chains"][0]["keyZone"] = {36, 72, 48, 30};
    copyJson(file, broken);
    check(refuses([&] { (void)preset::read(file); }), "SC-308: reject crossed chain fades before loading");
    doc["chains"][0]["color"] = 70;
    copyJson(file, doc);
    check(refuses([&] { (void)preset::read(file); }), "SC-308: a colour outside the palette is refused");
}

void portablePreset() {
    const adi::test::TempDirectory temp("device_presets", "files");
    const auto library = temp.path() / "User Library";
    const preset::Identity device{"internal", "org.adidaw.builtin.oneshot", std::nullopt};
    preset::Preset original;
    original.device = device;
    original.deviceName = "OneShot";
    original.name = "AUX .{preset}/" "\xE2\x99\xAB";
    original.parameters = {{"17", .25}, {"33", 1.0}};
    original.state = {{"state", {std::byte{0}, std::byte{0xff}, std::byte{0x23}, std::byte{0x10}}},
                      {"sample:1", {std::byte{0xff}, std::byte{0}}}};
    check(preset::list(library).empty(), "SC-85 an absent User Library has no presets");
    const auto first = preset::write(library, original);
    const auto key = preset::deviceKey(device);
    const auto fileName = adi::media::pathUtf8(first.filename());
    check(first.parent_path() == library / "Presets" / key && first.extension() == ".adipreset" &&
              fileName.starts_with("_AUX .") && fileName.find('_', 1) != std::string::npos &&
              fileName.find("{preset}") != std::string::npos,
          "SC-85 a reserved Windows name and separator are made portable without expanding braces");
    const auto loaded = preset::read(first);
    check(loaded.device == device && loaded.name == original.name && loaded.deviceName == original.deviceName &&
              loaded.parameters == original.parameters && loaded.state == original.state && !loaded.panel,
          "SC-85 readable preset round-trips normalized values, Unicode, and arbitrary state bytes");
    auto altered = original;
    altered.parameters["17"] = .75;
    const auto second = preset::write(library, altered);
    check(second != first && adi::media::pathUtf8(second.stem()).ends_with(" (2)") &&
              preset::read(first).parameters == original.parameters &&
              preset::read(second).parameters == altered.parameters,
          "SC-85 a duplicate name publishes another file and keeps the previous file intact");

    const auto broken = first.parent_path() / "broken.adipreset";
    std::ofstream(broken) << "not a preset";
    std::ofstream(first.parent_path() / ".adi-preset-stage.tmp") << "{}";
    const auto entries = preset::list(library);
    check(entries.size() == 3 && std::ranges::any_of(entries, [&](const auto &entry) {
              return entry.deviceKey == key && entry.name == "broken" && entry.path == broken;
          }),
          "SC-85 listing groups filenames by device without loading their state");
    check(refuses([&] { (void)preset::read(broken); }), "SC-85 malformed listed data refuses on open");
    check(std::ranges::none_of(fs::directory_iterator(first.parent_path()), [](const auto &entry) {
              return entry.is_directory() &&
                     adi::media::pathUtf8(entry.path().filename()).starts_with(".adi-preset-");
          }),
          "SC-85 exclusive publication cleans its own staging directories");
    auto annotated = Json::parse(std::ifstream(first));
    annotated["infoText"] = "Set the level.\nListen in mono.";
    copyJson(first, annotated);
    const auto saved = preset::write(temp.path() / "Export", preset::read(first));
    check(Json::parse(std::ifstream(saved)).value("infoText", "") == annotated["infoText"].get<std::string>(),
          "SC-367: device Info Text survives loading and saving a preset");
    auto invalid = original;
    invalid.parameters["17"] = std::numeric_limits<double>::quiet_NaN();
    check(refuses([&] { (void)preset::write(library, invalid); }) && preset::list(library).size() == entries.size(),
          "SC-85 an invalid parameter cannot publish a partial preset");
}
void externalPreset() {
    const adi::test::TempDirectory temp("device_presets", "validation");
    const auto library = temp.path() / "User Library";
    preset::Preset plug;
    plug.device = {"vst3", "0123456789ABCDEF0123456789ABCDEF", std::numeric_limits<std::int64_t>::max()};
    plug.deviceName = "Example device";
    plug.name = "Example preset";
    plug.mpeZone = adi::engine::MpeOutputZone{true, 3};
    plug.parameters.emplace("12", .5);
    plug.state.emplace("chunk", std::vector{std::byte{0xff}});
    const auto file = preset::write(library, plug);
    check(preset::read(file).device == plug.device && preset::read(file).state == plug.state,
          "SC-85 opaque VST3 state and full signed shell identity round-trip");
    check(preset::read(file).mpeZone == plug.mpeZone, "SC-406: a device preset retains its upper MPE zone");
    auto clap = plug;
    clap.device.format = "clap";
    clap.device.shellId.reset();
    check(preset::deviceKey(clap.device) != preset::deviceKey(plug.device) &&
              preset::read(preset::write(library, clap)).device == clap.device,
          "SC-85 the plug-in format distinguishes otherwise equal identities");
    auto unshelled = plug.device;
    unshelled.shellId.reset();
    check(preset::deviceKey(unshelled) != preset::deviceKey(plug.device),
          "SC-85 shell identifiers distinguish devices with the same UID");

    Json baseline;
    {
        std::ifstream source(file, std::ios::binary);
        source >> baseline;
    }
    const auto copy = temp.path() / "standalone.adipreset";
    copyJson(copy, baseline);
    check(preset::read(copy).state == plug.state, "SC-85 the file opens independently of its User Library");
    const auto test = [&](auto edit, const char *message) {
        auto document = baseline;
        edit(document);
        copyJson(copy, document);
        check(refuses([&] { (void)preset::read(copy); }), message);
    };
    test([](Json &j) { j["version"] = 2; }, "SC-85 an unknown file version refuses");
    test([](Json &j) { j["device"]["uid"] = "another-device"; }, "SC-85 the key must match the device identity");
    test([](Json &j) { j["parameters"][0]["norm"] = 1.5; }, "SC-85 non-normalized data refuses");
    test([](Json &j) { const auto parameter = j["parameters"][0]; j["parameters"].push_back(parameter); },
         "SC-85 repeated parameter identities refuse");
    test([](Json &j) { const auto role = j["state"][0]; j["state"].push_back(role); },
         "SC-85 repeated state roles refuse");
    test([](Json &j) { j["state"][0]["base64"] = "AA=="; }, "SC-85 state bytes must match the BLAKE3");
    test([](Json &j) { j["state"][0]["base64"] = "/x=="; }, "SC-85 noncanonical base64 padding refuses");
    test([](Json &j) { j["panel"] = "12"; }, "SC-299 a panel must list its controls in an array");
    test([](Json &j) { j["panel"] = Json::array({12}); }, "SC-299 a numeric panel ID is refused");
    test([](Json &j) { j["panel"] = Json::array({""}); }, "SC-299 an empty panel ID is refused");
    test([](Json &j) { j["panel"] = Json::array({std::string("x\0y", 3)}); }, "SC-299 a panel ID with a NUL is refused");
    test([](Json &j) { j["panel"] = Json::array({"12", "17", "12"}); }, "SC-299 duplicate panel IDs are refused");
    test([](Json &j) { j["axes"] = Json::array({"12", "12"}); }, "SC-326 duplicate X-Y axes are refused");
    test([](Json &j) { j["axes"] = Json::array({nullptr, 12}); }, "SC-326 a numeric axis ID is refused");
    test([](Json &j) { j["axes"] = {"12", "99"}; j["panel"] = {"12"}; },
         "SC-326: assigned axes must be on a configured panel");
    auto withAxes = baseline;
    withAxes["axes"] = Json::array({nullptr, "12"});
    copyJson(copy, withAxes);
    const auto saved = preset::write(library, preset::read(copy));
    Json again;
    std::ifstream(saved, std::ios::binary) >> again;
    check(again.contains("axes") && again.at("axes") == withAxes.at("axes") && !again.contains("panel"),
          "SC-326: the Y assignment survives a preset round trip independently of Configure");
    const auto wrongFolder = library / "Presets" / preset::deviceKey(clap.device) / "wrong.adipreset";
    copyJson(wrongFolder, baseline);
    check(refuses([&] { (void)preset::read(wrongFolder); }),
          "SC-85 a preset listed under a different device is refused on open");
}
void renamedBuiltinPreset() {
    const adi::test::TempDirectory temp("device_presets", "legacy-eq");
    const auto library = temp.path() / "User Library";
    const preset::Identity eq{"internal", "org.adidaw.builtin.eq-eight", {}};
    const auto key = preset::deviceKey(eq);
    const auto folder = library / "Presets" / key;
    fs::create_directories(folder);
    const auto path = folder / "EQ Eight.adipreset";
    const Json old{{"format", "adi.device-preset"}, {"version", 1}, {"name", "EQ Eight"}, {"deviceKey", key},
                   {"device", {{"format", eq.format}, {"uid", eq.uid}, {"shellId", nullptr}, {"name", "EQ Eight"}}},
                   {"parameters", Json::array({{{"id", "4"}, {"norm", .75}}})}, {"state", Json::array()}};
    copyJson(path, old);
    const auto loaded = preset::read(path);
    const auto paths = preset::list(library);
    check(loaded.device == eq && loaded.name == "EQ" && loaded.deviceName == "EQ" && loaded.parameters.at("4") == .75,
          "DEV-36: a legacy preset shows EQ and keeps its identity and parameter values");
    check(paths.size() == 1 && paths.front().deviceKey == key && paths.front().name == "EQ" && paths.front().path == path,
          "DEV-36: the Browser shows EQ while keeping the old preset path");

    auto custom = old;
    custom["name"] = "Bass repair";
    const auto customPath = folder / "Bass repair.adipreset";
    copyJson(customPath, custom);
    check(preset::read(customPath).name == "Bass repair", "DEV-36: the built-in's custom preset name is preserved");
    auto hosted = loaded;
    hosted.device.format = "clap";
    hosted.name = "EQ Eight";
    hosted.deviceName = "EQ Eight";
    const auto hostedRead = preset::read(preset::write(library, hosted));
    check(hostedRead.name == hosted.name && hostedRead.deviceName == hosted.deviceName,
          "DEV-36: a hosted plug-in with the same name and UID keeps its own labels");
}
void defaultPreset() {
    const adi::test::TempDirectory temp("device_presets", "defaults");
    const auto library = temp.path() / "User Library";
    preset::Preset values;
    values.device = {"vst3", "0123456789ABCDEF0123456789ABCDEF", 1};
    values.deviceName = "Example device";
    values.name = "Example Default";
    values.parameters = {{"3", .5}, {"22", .75}};
    values.state = {{"chunk", {std::byte{0xff}, std::byte{0}, std::byte{0x12}}}};
    values.panel = std::vector<std::string>{"22", "3", "13"};
    values.axes = {"3", "22"};
    const auto originalPanel = values.panel;
    check(!preset::readTrackDefault(library, true), "SC-281: no initial MIDI default");
    preset::writeTrackDefault(library, true, {{values, false}, {values, true}});
    const auto chain = preset::readTrackDefault(library, true);
    check(chain && chain->size() == 2 && !chain->front().enabled && chain->back().enabled &&
              chain->front().preset.state == values.state && chain->back().preset.panel == values.panel &&
              !preset::readTrackDefault(library, false), "SC-281: ordered track devices, independent of the audio default");
    check(chain && !chain->empty() && chain->front().preset.axes == values.axes,
          "SC-326: track defaults preserve hosted X-Y choices");
    values.axes = {};
    preset::writeTrackDefault(library, true, {});
    const auto empty = preset::readTrackDefault(library, true);
    check(empty && empty->empty(), "SC-281: an explicitly empty track replaces an earlier default");
    check(refuses([&] { preset::writeSampleDrop(library, false, values); }),
          "SC-281: only a sample instrument can become the drop default");
    auto sampler = values;
    sampler.device = {"internal", "org.adidaw.builtin.sampler", {}};
    sampler.state.clear();
    preset::writeSampleDrop(library, false, sampler);
    check(preset::readSampleDrop(library, false)->device == sampler.device &&
              !preset::readSampleDrop(library, true), "SC-281: independent Device View and pad defaults");

    check(!preset::readDefault(library, values.device), "SC-299 a missing User Library has no default");
    const auto namedFile = preset::write(library, values);
    check(!preset::readDefault(library, values.device) && preset::read(namedFile).panel == values.panel,
          "SC-299 a named preset retains panel order and is independent of the default");

    const auto defaultFile = preset::writeDefault(library, values);
    const auto stored = preset::readDefault(library, values.device);
    check(defaultFile == library / "Defaults" / "Devices" / (preset::deviceKey(values.device) + ".adipreset") &&
              stored && stored->device == values.device && stored->parameters == values.parameters &&
              stored->state == values.state && stored->panel == values.panel,
          "SC-299 the stable default retains parameters, opaque state and ordered panel controls");

    auto neighbor = values;
    neighbor.device.shellId = 2;
    check(!preset::readDefault(library, neighbor.device), "SC-299 equal plug-in UIDs with different shells have different defaults");
    const auto neighborFile = preset::writeDefault(library, neighbor);
    const auto otherStored = preset::readDefault(library, neighbor.device);
    check(neighborFile != defaultFile && otherStored && otherStored->device == neighbor.device,
          "SC-299 a second shell writes an independent default");
    const auto entries = preset::list(library);
    check(entries.size() == 1 && entries.front().path == namedFile, "SC-299 defaults do not enter the Browser's named list");

    values.name = "A different default name";
    values.parameters["22"] = .125;
    values.panel = std::vector<std::string>{};
    const auto replacement = preset::writeDefault(library, values);
    const auto updated = preset::readDefault(library, values.device);
    check(replacement == defaultFile && updated && updated->name == values.name && updated->parameters == values.parameters &&
              updated->panel && updated->panel->empty() && preset::read(namedFile).panel == originalPanel,
          "SC-299 resaving atomically replaces the same file and records an intentionally empty panel");
    auto invalid = values;
    invalid.panel = std::vector<std::string>{"12", "12"};
    check(refuses([&] { (void)preset::writeDefault(library, invalid); }) && preset::read(defaultFile).panel == values.panel,
          "SC-299 an invalid save leaves the prior default intact");

    fs::copy_file(neighborFile, defaultFile, fs::copy_options::overwrite_existing);
    check(refuses([&] { (void)preset::readDefault(library, values.device); }),
          "SC-299 a valid preset at another device's path is refused by exact identity");
    check(preset::writeDefault(library, values) == defaultFile && preset::read(defaultFile).device == values.device,
          "SC-299 saving again repairs a misfiled default");
}
// The deepest document ADI writes: racks inside racks, as many as a preset may hold. It must read back, with
// room to spare below the reader's limit; a file nested without end is refused like any damaged preset.
void deepestPreset() {
    const adi::test::TempDirectory temp("device_presets", "deepest");
    const auto library = temp.path() / "User Library";
    const auto rack = [](std::vector<preset::RackChain> chains) {
        preset::Preset value;
        value.device = {"internal", "org.adidaw.rack.audio-effect", {}};
        value.name = value.deviceName = "Audio Effect Rack";
        value.chains = std::move(chains);
        return value;
    };
    preset::RackChain last;
    last.name = "Innermost";
    last.keyZone = preset::Zone{0, 127, 0, 127};
    auto nested = rack({last});
    for (int i = 0; i < 32; ++i) {
        preset::RackChain chain;
        chain.name = "Chain";
        chain.devices.push_back({"Rack", true, std::move(nested), {}, {}});
        nested = rack({std::move(chain)});
    }
    const auto depthOf = [](const fs::path &path) {
        std::ifstream stream(path, std::ios::binary);
        return adi::json_reader::textDepth(adi::json_reader::readAll(stream), 100000);
    };
    const auto file = preset::write(library, nested);
    auto loaded = preset::read(file);
    int racks = 1;
    for (const auto *at = &loaded; !at->chains.at(0).devices.empty(); ++racks) at = &at->chains.at(0).devices.at(0).preset;
    check(racks == 33, "the deepest rack preset reads back whole");
    preset::writeTrackDefault(library, false, {{nested, true}});
    check(preset::readTrackDefault(library, false).has_value(), "the deepest track default reads back");
    std::size_t deepest = 0;
    for (const auto &entry : fs::recursive_directory_iterator(library))
        if (entry.is_regular_file()) deepest = std::max(deepest, depthOf(entry.path()));
    std::printf("deepest document: %zu levels of %zu\n", deepest, adi::json_reader::kMaximumDepth);
    check(deepest == 167 && deepest + 64 < adi::json_reader::kMaximumDepth, "the reader's limit is well above the deepest document");
    preset::RackChain more;
    more.name = "Chain";
    more.devices.push_back({"Rack", true, std::move(nested), {}, {}});
    check(refuses([&] { (void)preset::write(library, rack({more})); }), "one rack more is refused by the writer");
    const auto endless = file.parent_path() / "endless.adipreset";
    std::ofstream(endless, std::ios::binary) << std::string(4000000, '[');
    check(refuses([&] { (void)preset::read(endless); }), "a preset nested without end is refused as damaged");
}
} // namespace

int main() {
    try {
        portablePreset();
        rackChainPreset();
        deepestPreset();
        externalPreset();
        renamedBuiltinPreset();
        defaultPreset();
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::printf("device presets: %d checks, %d failures\n", checks, failures);
    return failures != 0 ? 1 : 0;
}
