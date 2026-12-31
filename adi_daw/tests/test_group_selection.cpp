// SPDX-License-Identifier: AGPL-3.0-or-later
#include "test_groups.hpp"
#include "wait_for_event.hpp"

#include <cstdio>

namespace {
bool exercise(const char *secondPart, const char *secondName, int argc, char **argv, int expected) {
    int checks = 0;
    adi::test::Groups groups(argc, argv, checks);
    groups.run("first", "a", [&] { ++checks; });
    groups.run(secondPart, secondName, [&] { checks += 2; });
    const bool valid = groups.complete();
    return expected < 0 ? !valid : valid && checks == expected;
}
} // namespace

int main() {
    char app[] = "test", option[] = "--part", first[] = "first", second[] = "second";
    char *args[] = {app, option, first, first, second};
    if (!exercise(second, "b", 1, args, 3) || !exercise(second, "b", 5, args, 1) ||
        !exercise("unregistered", "b", 5, args, -1) || !exercise(second, "a", 5, args, -1) ||
        !exercise(first, "b", 5, args, -1) || !exercise(second, "b", 2, args, -1))
        return 1;
    int polls = 0;
    if (!adi::test::waitForEvent("third publication", [&] { return ++polls == 3; }) ||
        !adi::test::waitForEvent("published at deadline", [] { return true; }, std::chrono::milliseconds(0)) ||
        adi::test::waitForEvent("absent event", [] { return false; }, std::chrono::milliseconds(0)))
        return 1;
    args[2] = second;
    return exercise(second, "b", 5, args, 2) ? 0 : 1;
}
