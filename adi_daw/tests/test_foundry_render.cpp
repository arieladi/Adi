// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/render.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace {

using namespace adi::foundry;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

int run(const std::filesystem::path& sample) {
    auto candidate = walkOneShot(29, 1).front();
    auto spec = renderSpecForRate(44100);
    spec.note.startFrame = 77;
    const auto rendered = renderOneShot(candidate, spec, sample);
    require(rendered.sampleRate == 44100 && rendered.channels == 2 && rendered.interleaved.size() == 2 * 44100,
            "honour the project rate including its short final block");
    const auto onset = rendered.interleaved.begin() + 2 * spec.note.startFrame;
    require(std::all_of(rendered.interleaved.begin(), onset, [](float value) { return value == 0; }),
            "the graph is silent until the explicit note event");
    require(std::ranges::all_of(rendered.interleaved, [](float value) { return std::isfinite(value); }) &&
                std::any_of(onset, onset + 512, [](float value) { return std::abs(value) > 0.01f; }),
            "the actual instrument produces finite nontrivial audio after the note");

    const auto filter = std::ranges::find(candidate.settings, "30", &Setting::id);
    require(filter != candidate.settings.end(), "the walk includes its low-pass control");
    filter->value = 3600;
    const auto dark = renderOneShot(candidate, spec, sample);
    filter->value = 15800;
    const auto bright = renderOneShot(candidate, spec, sample);
    require(dark.interleaved != bright.interleaved, "logarithmic cutoff values reach the real host distinctly");

    std::stop_source stopped;
    stopped.request_stop();
    try {
        (void)renderOneShot(candidate, spec, sample, stopped.get_token());
        throw std::runtime_error("a cancelled render returned audio");
    } catch (const RenderCancelled&) {}

    std::puts("PASS: Foundry offline audio at the project rate");
    return 0;
}

} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    try {
        if (argc != 2) throw std::invalid_argument("supply the bundled Snare Dry fixture path");
        return run(argv[1]);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
