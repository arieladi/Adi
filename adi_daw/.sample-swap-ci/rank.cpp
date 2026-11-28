#include "adi/library/sample_query.hpp"
#include "adi/library/sample_swap.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

using namespace adi::library;
namespace fs = std::filesystem;

struct Entry {
    std::string relativePath;
    std::string hash;
};

void mark(const char *name) {
    std::puts(name);
    std::fflush(stdout);
}

int main() {
#ifdef _MSC_VER
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    std::printf("MSVC %d iterator debug level %d\n", _MSC_VER, _ITERATOR_DEBUG_LEVEL);
#endif
    const auto root = fs::temp_directory_path() / "adi_sample_swap_ci" / "samples";
    static constexpr std::array names{"reference.wav", "similar.wav", "other.wav", "new.wav"};
    std::array<SampleAnalysis, names.size()> analysis{};
    constexpr std::array energy{1.f, 0.95f, 0.7f, 0.99f};
    for (std::size_t i = 0; i < analysis.size(); ++i) {
        analysis[i].lengthSeconds = 0.008;
        analysis[i].descriptors.spectralEnergy[0] = energy[i];
        analysis[i].descriptors.spectralEnergy[1] = 1.f - energy[i];
    }
    const std::vector<Entry> entries{
        {"other.wav", std::string(64, 'a')},
        {"reference.wav", std::string(64, 'b')},
        {"similar.wav", std::string(64, 'c')}};
    const auto rescanAndRank = [&] {
        std::vector<SimilarSampleCandidate> candidates;
        std::vector<const SampleAnalysis *> measurements;
        for (const auto &entry : entries) {
            mark("find");
            const auto name = std::ranges::find(names, entry.relativePath);
            if (name != names.end()) {
                mark("path");
                candidates.push_back({root / *name, entry.hash});
                mark("measurement");
                measurements.push_back(&analysis[static_cast<std::size_t>(name - names.begin())]);
            }
        }
        mark("query");
        SampleQuery query;
        query.rank = SampleQueryRank::Similar;
        query.reference = &analysis[0];
        std::vector<SampleQueryMatch> matches;
        querySamples(measurements, query, matches);
        mark("collect");
        std::vector<SimilarSampleCandidate> ranked;
        for (const auto &match : matches)
            ranked.push_back(candidates[match.row]);
        std::printf("ranked %zu of %zu indexed samples\n", ranked.size(), entries.size());
        mark("compare");
        return ranked;
    };
    const auto ranked = rescanAndRank();
    if (ranked.size() != 2 || ranked.front().file.filename() != names[1])
        return 1;

    mark("missing, empty and non-finite candidates");
    SampleAnalysis empty{};
    auto invalid = analysis[2];
    invalid.descriptors.spectralEnergy[0] = std::numeric_limits<float>::quiet_NaN();
    const std::array<const SampleAnalysis *, 5> incomplete{nullptr, &empty, &analysis[1], &invalid, &analysis[0]};
    SampleQuery query;
    query.rank = SampleQueryRank::Similar;
    query.reference = &analysis[0];
    std::vector<SampleQueryMatch> matches;
    querySamples(incomplete, query, matches);
    if (matches.size() != 1 || matches.front().row != 2)
        return 2;
    query.limit = 1;
    querySamples(incomplete, query, matches);
    if (matches.size() != 1 || matches.front().row != 2)
        return 3;
    return 0;
}
