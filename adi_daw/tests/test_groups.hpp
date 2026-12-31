// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <chrono>
#include <cstdio>
#include <functional>
#include <set>
#include <string>
#include <string_view>

namespace adi::test {
// CTest passes --part <selection> <all registered parts...>. Every invocation
// walks the same declarations, even for the groups it skips. A misspelt part,
// an empty part or a second owner for a group therefore fails the suite.
class Groups {
  public:
    Groups(int argc, char **argv, const int &checks, std::string_view filter = {})
        : checks_(checks), filter_(filter) {
        if (argc < 2 || std::string_view(argv[1]) != "--part")
            return;
        filter_ = {};
        for (int i = 3; i < argc; ++i)
            if (!parts_.insert(argv[i]).second)
                error("duplicate part", argv[i]);
        if (argc > 2)
            selected_ = argv[2];
        if (selected_.empty() || !parts_.contains(selected_))
            error("unknown part", selected_);
    }

    bool begin(std::string_view part, std::string_view name) {
        end();
        if (part.empty() || (!parts_.empty() && !parts_.contains(part)))
            error("unregistered part", part);
        if (name.empty() || !names_.emplace(name).second)
            error("empty or duplicate group", name);
        used_.emplace(part);
        if ((!selected_.empty() && selected_ != part) ||
            (!filter_.empty() && filter_ != "all" && filter_ != name))
            return false;
        current_ = name;
        before_ = checks_;
        start_ = Clock::now();
        return true;
    }

    template <class Fixture>
    void run(std::string_view part, std::string_view name, const Fixture &fixture) {
        if (begin(part, name)) {
            fixture();
            end();
        }
    }

    [[nodiscard]] bool complete() {
        end();
        for (const auto part : parts_)
            if (!used_.contains(part))
                error("empty part", part);
        return valid_ && !names_.empty();
    }

  private:
    using Clock = std::chrono::steady_clock;
    void end() {
        if (current_.empty())
            return;
        const std::chrono::duration<double> elapsed = Clock::now() - start_;
        // Keep group records in order with the fixtures' buffered stdout.
        std::printf("[group] %s %d checks %.3f s\n", current_.c_str(),
                    checks_ - before_, elapsed.count());
        std::fflush(stdout);
        current_.clear();
    }
    void error(const char *what, std::string_view value) {
        std::fprintf(stderr, "Invalid test partition (%s) '%s'\n", what, std::string(value).c_str());
        valid_ = false;
    }

    const int &checks_;
    std::string_view filter_, selected_;
    std::set<std::string_view> parts_;
    std::set<std::string, std::less<>> names_, used_;
    std::string current_;
    Clock::time_point start_{};
    int before_ = 0;
    bool valid_ = true;
};
} // namespace adi::test
