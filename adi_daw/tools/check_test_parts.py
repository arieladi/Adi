#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Compare each complete test executable with all its CTest parts.

    python3 tools/check_test_parts.py build adi_clip_playback_tests adi_ui_document_tests

Use a build with the requested targets already built. Runs one suite at a time,
first without a filter, then via CTest. The table counts checks inside groups.
Process-wide checks (e.g. callback allocations) still run in every process.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time
import xml.etree.ElementTree as ET


def counts(output):
    groups = {}
    for name, checks, elapsed in re.findall(r"(?m)^\[group\] (\S+) (\d+) checks ([\d.]+) s", output):
        if name in groups:
            raise ValueError(f"duplicate group {name}")
        groups[name] = (int(checks), float(elapsed))
    if not groups:
        raise ValueError("missing group counts")
    return groups


def compare(suite, args):
    if not re.fullmatch(r"adi_\w+_tests", suite):
        raise ValueError(f"expected a test executable name, got {suite}")
    ctest = ["ctest", "--test-dir", str(args.build), "-C", args.config, "-R", f"^{suite}_"]
    tests = json.loads(subprocess.check_output(ctest + ["--show-only=json-v1"]))["tests"]
    if not tests:
        raise ValueError(f"no registered parts for {suite}")
    commands = [t.get("command", []) for t in tests]
    if any(len(c) < 4 or c[1] != "--part" for c in commands):
        raise ValueError(f"missing binary or invalid part command for {suite}")
    exe = commands[0][0]
    selected = sorted(c[2] for c in commands)
    if any(c[0] != exe or sorted(c[3:]) != selected for c in commands):
        raise ValueError(f"registered parts disagree for {suite}")
    with tempfile.TemporaryDirectory(dir=args.build) as temp:
        home = Path(temp) / "home"
        start = time.monotonic()
        full = subprocess.run([exe], cwd=args.build, env=dict(os.environ, ADI_HOME=str(home)),
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=3600,
                              encoding="utf-8", errors="replace")
        serial = time.monotonic() - start
        if full.returncode:
            print(full.stdout)
            full.check_returncode()
        original = counts(full.stdout)
        report = Path(temp) / "parts.xml"
        subprocess.run(ctest + ["--parallel", str(args.jobs), "--no-tests=error",
                               "--output-on-failure", "--timeout", "2400",
                               "--test-output-size-passed", "16777216", "--output-junit", str(report)],
                       check=True)
        cases = ET.parse(report).findall("testcase")
        if sorted(c.get("name") for c in cases) != sorted(t["name"] for t in tests):
            raise ValueError(f"missing or unexpected CTest result in {suite}")
        combined = {}
        for case in cases:
            for name, result in counts(case.findtext("system-out") or "").items():
                if name in combined:
                    raise ValueError(f"multiple parts ran {name}")
                combined[name] = result
        print(f"{suite} full run {serial:.3f} s")
        print("group\tfull checks\tpart checks\tfull seconds\tpart seconds")
        for name in sorted(original.keys() | combined.keys()):
            a, b = original.get(name, (None, None)), combined.get(name, (None, None))
            print(name, a[0], b[0], a[1], b[1], sep="\t")
        if {k: v[0] for k, v in original.items()} != {k: v[0] for k, v in combined.items()}:
            raise ValueError(f"group coverage changed in {suite}")
        print(f"PASS {suite} {len(original)} groups {sum(v[0] for v in original.values())} checks")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("suites", nargs="+")
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--jobs", type=int, default=2)
    options = parser.parse_args()
    if options.jobs < 1:
        parser.error("--jobs must be positive")
    for target in options.suites:
        compare(target, options)
