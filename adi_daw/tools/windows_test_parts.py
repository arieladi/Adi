#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Build disjoint Windows targets, then check the real CTest selections.

windows_test_seconds.json holds mean seconds per executable in runs
52534367334 and 52474935961. Add times for registrations using one binary.
Costs only order the work. CTest, including new registrations without a
measurement, is always the source of membership.
"""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import subprocess


SCRIPT_ONLY = "adi_plugin_server_latency_tests"
EXTRA = ("adi_mcp", "adi_clap_probe", "adi_plugin_scanner", "hwy_list_targets", "hwy_test")


def target(name):
    # A fresh CTest JSON listing omits the command for an unbuilt binary.
    # The five Python-wrapped helpers have targets matching their test names.
    if not re.fullmatch(r"[A-Za-z0-9_.+-]+", name) or name.startswith("-"):
        raise ValueError(f"invalid test name {name!r}")
    if name in ("adi_undo_walk_tests", "adi_undo_walk_budget_tests"):
        return "adi_undo_sequence_tests"
    if name.startswith("adi_undo_declared_reads_"):
        return "adi_undo_declared_reads_tests"
    if name == "adi_plugin_server_discovery_tests":
        return "adi_plugin_server_catalogue_tests"
    part = re.fullmatch(r"(adi_.+_tests)_[a-zA-Z0-9]+", name)
    return part[1] if part else name


def check_cover(names, halves):
    if not all(halves) or len(halves) != 2:
        raise ValueError("each Windows half must select tests")
    if len(set(names)) != len(names):
        raise ValueError("duplicate CTest registration")
    expected = Counter(names)
    found = Counter(halves[0] + halves[1])
    if found != expected:
        raise ValueError(f"missing {sorted(expected - found)}, repeated or unknown {sorted(found - expected)}")
    shared = set(map(target, halves[0])) & set(map(target, halves[1]))
    if shared:
        raise ValueError(f"both halves would compile {sorted(shared)}")


def partition(names, costs):
    grouped = defaultdict(list)
    for name in names:
        grouped[target(name)].append(name)
    halves, totals = [[], []], [0, 0]

    def seconds(binary):
        # Integer centiseconds keep assignment identical on both runners.
        return max(1, round(100 * costs.get(binary, 1.0)))

    ordered = sorted(grouped, key=lambda b: (-seconds(b), b))
    # Assign the longest remaining program to the lighter half. Cap the
    # program count too, so a long suite cannot move all small builds.
    counts = [0, 0]
    limit = (len(ordered) + 1) // 2
    for binary in ordered:
        side = min((i for i in range(2) if counts[i] < limit),
                   key=lambda i: (totals[i], counts[i], i))
        counts[side] += 1
        totals[side] += seconds(binary)
        halves[side].extend(sorted(grouped[binary]))
    check_cover(names, halves)
    return halves, totals


def listing(build, selection=None):
    args = ["ctest", "--test-dir", str(build), "-C", "Debug", "--show-only=json-v1"]
    if selection is not None:
        args.extend(["--tests-from-file", str(selection)])
    return json.loads(subprocess.check_output(args))["tests"]


def write_lines(path, lines):
    path.write_bytes(("".join(line + "\n" for line in lines)).encode("utf-8"))


def link_times(lines, binaries):
    # One clean Ninja run per hosted job. Report the sum of elapsed times
    # separately from the union of intervals where any test was linking.
    wanted = set(binaries)
    latest = {}
    for line in lines:
        fields = line.split("\t")
        if len(fields) < 5:
            continue
        base = fields[3].replace("\\", "/").split("/")[-1]
        name = base[:-4] if base.endswith(".exe") else base
        if name in wanted:
            latest[name] = int(fields[0]), int(fields[1])
    total = busy = end = 0
    for start, stop in sorted(latest.values()):
        total += stop - start
        busy += max(0, stop - max(start, end))
        end = max(end, stop)
    return len(latest), total, busy


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("plan", "verify"))
    parser.add_argument("build", type=Path)
    parser.add_argument("part", type=int, choices=(1, 2))
    args = parser.parse_args()
    build = args.build.resolve(strict=True)
    costs = json.loads(Path(__file__).with_name("windows_test_seconds.json").read_bytes())
    names = [t["name"] for t in listing(build)]
    halves, totals = partition(names, costs)
    actual = []
    for i, half in enumerate(halves, 1):
        selection = build / f"ci-tests-{i}.txt"
        binaries = sorted(set(map(target, half)) - {SCRIPT_ONLY})
        if args.action == "plan":
            write_lines(selection, half)
            # The layout check after the suites needs the tool in both jobs.
            tools = ["adi_tool"] + (list(EXTRA) if i == 1 else [])
            write_lines(build / f"ci-targets-{i}.txt", tools + binaries)
        selected = listing(build, selection)
        seen = [t["name"] for t in selected]
        if sorted(seen) != sorted(half):
            raise ValueError(f"CTest did not select part {i} exactly (requires --tests-from-file)")
        actual.append(seen)
        if args.action == "verify" and i == args.part:
            log = build / ".ninja_log"
            if log.is_file():
                count, total, busy = link_times(log.read_text(errors="replace").splitlines(), binaries)
                print(f"test links: {count}/{len(binaries)}, summed {total / 1000:.1f}s, "
                      f"active {busy / 1000:.1f}s including overlap with compilations")
            missing = [t["name"] for t in selected if not t.get("command")]
            if missing:
                raise ValueError(f"missing commands after build: {missing}")
        digest = hashlib.sha256(selection.read_bytes()).hexdigest()[:16]
        print(f"part {i}: {len(half)} tests, {len(binaries)} test targets, "
              f"{totals[i - 1] / 100:.2f} measured seconds, list {digest}")
    check_cover(names, actual)
    print(f"verified all {len(names)} registrations exactly once")


if __name__ == "__main__":
    main()
