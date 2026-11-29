// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/recipe.hpp"

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace adi::foundry {
namespace {

using control::Json;

constexpr std::string_view kRecipeFormat = "adi.foundry.oneshot";
constexpr std::uint32_t kRecipeVersion = 1;

void requireFields(const Json& object, std::initializer_list<const char*> fields) {
    if (!object.is_object() || object.size() != fields.size() ||
        !std::ranges::all_of(fields, [&](const char* field) { return object.contains(field); }))
        throw std::invalid_argument("invalid Foundry recipe fields");
}

const std::string& stringField(const Json& object, const char* name) {
    const auto& value = object.at(name);
    if (!value.is_string()) throw std::invalid_argument("invalid Foundry recipe text");
    return value.get_ref<const std::string&>();
}

template <class Integer>
Integer unsignedField(const Json& object, const char* name) {
    const auto& value = object.at(name);
    if ((!value.is_number_unsigned() && !(value.is_number_integer() && value.get<std::int64_t>() >= 0)) ||
        value.get<std::uint64_t>() > std::numeric_limits<Integer>::max())
        throw std::invalid_argument("invalid Foundry recipe integer");
    return value.get<Integer>();
}

double numberField(const Json& object, const char* name) {
    const auto& value = object.at(name);
    if (!value.is_number()) throw std::invalid_argument("invalid Foundry recipe number");
    return value.get<double>();
}

// Decimal text preserves all 64 seed bits in JSON readers with binary64 numbers.
std::uint64_t readSeed(const std::string& text) {
    std::uint64_t seed = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, seed);
    if (parsed.ec != std::errc{} || parsed.ptr != end || std::to_string(seed) != text)
        throw std::invalid_argument("invalid Foundry recipe seed");
    return seed;
}

void validateRecipe(const Recipe& recipe) {
    if (recipe.version != kRecipeVersion || recipe.instrumentVersion != kInstrumentVersion ||
        recipe.engineBuild.empty() || recipe.engineBuild.size() > 128 ||
        !std::ranges::all_of(recipe.engineBuild, [](unsigned char c) { return c >= 0x20 && c <= 0x7e; }) ||
        recipe.sourceBlake3 != kBundledSampleBlake3)
        throw std::invalid_argument("invalid Foundry recipe metadata");
    detail::validateRenderSpec(recipe.render);
    detail::validateCandidate(recipe.candidate);
}

} // namespace

Recipe makeRecipe(std::uint64_t seed, const Candidate& candidate, const std::filesystem::path& bundledSample,
                  std::string_view engineBuild, std::uint32_t sampleRate) {
    Recipe recipe;
    recipe.seed = seed;
    recipe.candidate = candidate;
    recipe.engineBuild = engineBuild;
    recipe.sourceBlake3 = kBundledSampleBlake3;
    recipe.render = renderSpecForRate(sampleRate);
    validateRecipe(recipe);
    detail::verifyBundledSample(bundledSample);
    return recipe;
}

Json recipeJson(const Recipe& recipe) {
    validateRecipe(recipe);
    Json parameters = Json::array();
    for (const auto& setting : recipe.candidate.settings)
        parameters.push_back({{"id", setting.id}, {"real", setting.value}});
    return {
        {"format", kRecipeFormat}, {"version", recipe.version}, {"seed", std::to_string(recipe.seed)},
        {"instrument", kInstrumentUid}, {"instrumentVersion", recipe.instrumentVersion}, {"engineBuild", recipe.engineBuild},
        {"source", {{"asset", kBundledSample}, {"blake3", recipe.sourceBlake3}}},
        {"audio", {{"sampleRate", recipe.render.sampleRate}, {"channels", recipe.render.channels},
                   {"blockFrames", recipe.render.blockFrames}, {"frames", recipe.render.frames}}},
        {"note", {{"key", recipe.render.note.key}, {"velocity", recipe.render.note.velocity},
                  {"startFrame", recipe.render.note.startFrame}, {"endFrame", recipe.render.note.endFrame}}},
        {"patch", {{"ordinal", recipe.candidate.ordinal}, {"parameters", std::move(parameters)}}},
    };
}

Recipe parseRecipe(const Json& json) {
    requireFields(json, {"format", "version", "seed", "instrument", "instrumentVersion", "engineBuild",
                         "source", "audio", "note", "patch"});
    if (stringField(json, "format") != kRecipeFormat || stringField(json, "instrument") != kInstrumentUid)
        throw std::invalid_argument("unknown Foundry recipe format or instrument");
    const auto& source = json.at("source");
    requireFields(source, {"asset", "blake3"});
    if (stringField(source, "asset") != kBundledSample)
        throw std::invalid_argument("unknown Foundry bundled sample");
    const auto& audio = json.at("audio");
    requireFields(audio, {"sampleRate", "channels", "blockFrames", "frames"});
    const auto& note = json.at("note");
    requireFields(note, {"key", "velocity", "startFrame", "endFrame"});
    const auto& patch = json.at("patch");
    requireFields(patch, {"ordinal", "parameters"});
    const auto& parameters = patch.at("parameters");
    if (!parameters.is_array() || parameters.size() > 64)
        throw std::invalid_argument("invalid Foundry recipe parameter list");

    Recipe recipe;
    recipe.version = unsignedField<std::uint32_t>(json, "version");
    recipe.seed = readSeed(stringField(json, "seed"));
    recipe.instrumentVersion = stringField(json, "instrumentVersion");
    recipe.engineBuild = stringField(json, "engineBuild");
    recipe.sourceBlake3 = stringField(source, "blake3");
    recipe.render.sampleRate = unsignedField<std::uint32_t>(audio, "sampleRate");
    recipe.render.channels = unsignedField<std::uint16_t>(audio, "channels");
    recipe.render.blockFrames = unsignedField<std::uint32_t>(audio, "blockFrames");
    recipe.render.frames = unsignedField<std::uint32_t>(audio, "frames");
    recipe.render.note = {unsignedField<std::uint8_t>(note, "key"), numberField(note, "velocity"),
                   unsignedField<std::uint32_t>(note, "startFrame"), unsignedField<std::uint32_t>(note, "endFrame")};
    recipe.candidate.ordinal = unsignedField<std::uint32_t>(patch, "ordinal");
    for (const auto& parameter : parameters) {
        requireFields(parameter, {"id", "real"});
        recipe.candidate.settings.push_back({stringField(parameter, "id"), numberField(parameter, "real")});
    }
    validateRecipe(recipe);
    return recipe;
}

Pcm renderOneShot(const Recipe& recipe, const std::filesystem::path& bundledSample, std::stop_token stop) {
    if (stop.stop_requested()) throw RenderCancelled();
    validateRecipe(recipe);
    return renderOneShot(recipe.candidate, recipe.render, bundledSample, stop);
}

} // namespace adi::foundry
