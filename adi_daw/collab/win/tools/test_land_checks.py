#!/usr/bin/env python3
"""land_checks.py and land_read.py on sample answers, no GitHub involved.

    python -I adi_daw/collab/win/tools/test_land_checks.py

Each case is a rollup shaped like `gh pr view N --json statusCheckRollup`
prints it, and the verdict land_top.sh must reach from it. After them: the
names and paths land_checks.py holds against ci.yml and ui.yml, main's own run
judged leg by leg, the failing tests read from a job's log, and land_read.py
run on canned `gh` answers. test_land_top.py beside this file drives the two
shell scripts themselves.
"""

from __future__ import annotations

import contextlib
import io
import json
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import land_checks  # noqa: E402
import land_read  # noqa: E402

ADI = "adi_daw"
UI = "Step 7 UI"
HEAVY = list(land_checks.HEAVY_LEGS)
PD_LEG = land_checks.PD_LEG
# A pull request's run without the label full-ci: every leg but the heavy two and the Pd leg.
LEGS = [
    "which legs run",
    "validators (py3.9 · ubuntu-24.04)", "validators (py3.11 · ubuntu-latest)",
    "validators (py3.13 · ubuntu-latest)", "validators (py3.13 · macos-latest)",
    "validators (py3.13 · windows-latest)",
    "ubuntu i386 · gcc · ILP32 (32-bit size_t)", "big-endian guard actually fires (s390x)",
    "dependency provenance", "fuzz StreamReader (clang · ASan + UBSan)",
    "JUCE on · macos arm64 · apple clang", "JUCE on · windows x86_64 · msvc",
    "ubuntu x86_64 · gcc · libstdc++", "ubuntu x86_64 · clang · libstdc++",
    "ubuntu arm64 · gcc · libstdc++", "windows x86_64 · msvc · ms stl · suites 1 of 2",
    "windows x86_64 · msvc · ms stl · suites 2 of 2",
    "zero warnings + hardened libstdc++ (gcc)", "zero warnings + hardened libstdc++ (clang)",
]
GUI = ["GUI shell / windows-latest", "GUI shell / macos-latest", "GUI shell / ubuntu-latest"]
UI_PLAN = "ui: which jobs run"
MEMORY = "GUI memory check"
UI_BUILDS = GUI + [MEMORY]
CODE = ["adi_daw/src/adi/core/store.cpp"]          # a file both workflows watch
COLLAB = ["adi_daw/collab/win.md"]                 # a file neither watches
DOCS = ["adi_daw/docs/PLAN.md"] + COLLAB           # a records pull request
_job = [1000]


def check(name, conclusion="SUCCESS", workflow=ADI, run=500, started="2026-11-19T10:00:00Z"):
    _job[0] += 1
    return {
        "__typename": "CheckRun",
        "name": name,
        "status": "COMPLETED" if conclusion else "IN_PROGRESS",
        "conclusion": conclusion or "",
        "startedAt": started,
        "completedAt": started if conclusion else None,
        "detailsUrl": f"https://github.com/arieladi/Adi/actions/runs/{run}/job/{_job[0]}",
        "workflowName": workflow,
    }


def full_run(run=500, ui_run=600, gate="SUCCESS", ui=True, heavy=True, **over):
    """Every leg of a pull request run that carries the label full-ci, the
    gate, and Step 7 UI's run: its 'ui: which jobs run', the three GUI shells
    and the memory check. heavy=False skips the extra jobs.
    ui=False: Step 7 UI never ran."""
    names = LEGS + (HEAVY + [PD_LEG] if heavy else [])
    out = [check(n, over.get(n, "SUCCESS"), ADI, run) for n in names]
    if gate is not False:
        out.append(check("gate", gate, ADI, run, "2026-11-19T11:00:00Z"))
    if ui:
        out.append(check(UI_PLAN, "SUCCESS", UI, ui_run, "2026-11-19T09:00:00Z"))
        out += [check(n, over.get(n, "SUCCESS"), UI, ui_run) for n in GUI]
        out.append(check(MEMORY, over.get(MEMORY, "SUCCESS" if heavy else "SKIPPED"), UI, ui_run))
    return out


def without(rollup, *names):
    return [c for c in rollup if c["name"] not in names]


def markdown_only_run(run=500, ui_run=600):
    """The validators ran; every leg and the GUI shell skipped before expanding."""
    out = [check(n, "SUCCESS", ADI, run) for n in LEGS[:6]]
    out += [check(n, "SKIPPED", ADI, run) for n in LEGS[6:10]]
    out += [check("matrix.name", "SKIPPED", ADI, run),
            check("JUCE on · ${{ matrix.name }}", "SKIPPED", ADI, run),
            check("gate", "SUCCESS", ADI, run, "2026-11-19T11:00:00Z"),
            check(UI_PLAN, "SUCCESS", UI, ui_run),
            check(MEMORY, "SKIPPED", UI, ui_run),
            check("GUI shell / ${{ matrix.os }}", "SKIPPED", UI, ui_run)]
    return out


def fork_run(run=500, ui_run=600):
    """A pull request from a fork, whatever it changes: no leg runs, and the
    skipped matrices leave the same marks a Markdown-only run leaves."""
    return [check(LEGS[0], "SUCCESS", ADI, run),
            check("validators (py${{ matrix.python }} · ${{ matrix.os }})", "SKIPPED", ADI, run),
            check("matrix.name", "SKIPPED", ADI, run),
            check(LEGS[9], "SUCCESS", ADI, run),
            check("gate", "SUCCESS", ADI, run, "2026-11-19T11:00:00Z"),
            check(UI_PLAN, "SUCCESS", UI, ui_run),
            check(MEMORY, "SKIPPED", UI, ui_run),
            check("GUI shell / ${{ matrix.os }}", "SKIPPED", UI, ui_run)]


def draft_run(run=400, ui_run=450):
    """A draft's run: plan, validators and the gate all skipped."""
    return [check("which legs run", "SKIPPED", ADI, run),
            check("validators (py${{ matrix.python }} · ${{ matrix.os }})", "SKIPPED", ADI, run),
            check("matrix.name", "SKIPPED", ADI, run),
            check("gate", "SKIPPED", ADI, run),
            check(UI_PLAN, "SKIPPED", UI, ui_run),
            check(MEMORY, "SKIPPED", UI, ui_run),
            check("GUI shell / ${{ matrix.os }}", "SKIPPED", UI, ui_run)]


def legacy_run(n_ok=None, run=300, heavy=True):
    """A run of the workflow before the gate existed: no gate check at all.
    The heavy legs come first, so a shorter run still has them. n_ok None:
    every check passed."""
    out = [check(n, "SUCCESS", ADI, run) for n in (HEAVY if heavy else []) + LEGS]
    out += [check(n, "SUCCESS", UI, run + 1) for n in UI_BUILDS]
    return out[:n_ok]


STACK = "window/stack-below"   # a stack top's base: the branch of the pull request below
HEAD = "5" * 40                # the pull request's head commit


def ui_job(name, conclusion="success", run=900):
    """One job of a run, as `gh run view --json jobs` prints it: lower case,
    and a job still running has an empty conclusion."""
    _job[0] += 1
    return {"name": name, "status": "completed" if conclusion else "in_progress",
            "conclusion": conclusion or "", "startedAt": "2026-11-19T12:00:00Z",
            "completedAt": "2026-11-19T12:20:00Z" if conclusion else "0001-01-01T00:00:00Z",
            "url": f"https://github.com/arieladi/Adi/actions/runs/{run}/job/{_job[0]}"}


def dispatched(jobs, status="completed", conclusion="success", run=900, sha=HEAD):
    """A run as `gh run view` prints it: the newest workflow_dispatch run of
    ui.yml on the head commit, or a push run on main."""
    return {"databaseId": run, "headSha": sha, "status": status, "conclusion": conclusion,
            "attempt": 1, "url": f"https://github.com/arieladi/Adi/actions/runs/{run}", "jobs": jobs}


def stack_cases():
    """Review of 19 November: a stack top that changes only what ui.yml does
    not watch starts no Step 7 UI run, the runs below it are cancelled, and
    "never ran" landed the stack with its GUI code unbuilt."""
    top = {"base": STACK, "head_sha": HEAD}
    yield "stack top, Step 7 UI never ran: dispatch it", full_run(ui=False), "UI", top
    yield "stack top, Step 7 UI never ran, its own files unwatched: dispatch all the same", \
        full_run(ui=False), "UI", dict(top, files=COLLAB)
    legacy = [check(n, "SUCCESS", ADI, 300) for n in HEAVY + LEGS + ["extra leg 1", "extra leg 2", "extra leg 3"]]
    yield "stack top, old run without a gate, Step 7 UI never ran", legacy, "UI", top
    yield "stack top, its own Step 7 UI run green", full_run(), "LAND", top
    yield "stack top, the gate still running: no dispatch yet", full_run(gate=None, ui=False), "WAIT", top
    yield "stack top without the label: the heavy legs are owed before anything else", \
        full_run(heavy=False, ui=False), "HEAVY", top

    every = [ui_job(UI_PLAN)] + [ui_job(n) for n in UI_BUILDS]
    yield "stack top, dispatched, no job created yet", full_run(ui=False), "WAIT", \
        dict(top, ui_run=dispatched([], status="queued", conclusion=""))
    yield "stack top, dispatched, planned, no shell created yet", full_run(ui=False), "WAIT", \
        dict(top, ui_run=dispatched([ui_job(UI_PLAN)], status="in_progress", conclusion=""))
    yield "stack top, dispatched run green", full_run(ui=False), "LAND", \
        dict(top, ui_run=dispatched(every))
    yield "stack top, dispatched with only the three shells", full_run(ui=False), "WAIT", \
        dict(top, ui_run=dispatched(every[:-1]))
    yield "stack top, a dispatched shell still running", full_run(ui=False), "WAIT", \
        dict(top, ui_run=dispatched(every[:3] + [ui_job(GUI[2], None)], "in_progress", ""))
    yield "stack top, a dispatched shell failed", full_run(ui=False), "FAILED", \
        dict(top, ui_run=dispatched(every[:2] + [ui_job(GUI[1], "failure"), every[3]], conclusion="failure"))
    yield "stack top, a dispatched shell cancelled", full_run(ui=False), "CANCELLED", \
        dict(top, ui_run=dispatched(every[:3] + [ui_job(GUI[2], "cancelled")], conclusion="cancelled"))
    yield "stack top, dispatched run ended with no job", full_run(ui=False), "FAILED", \
        dict(top, ui_run=dispatched([], conclusion="startup_failure"))
    yield "stack top, the dispatched run is on another head", full_run(ui=False), "WAIT", \
        dict(top, ui_run=dispatched(every, sha="6" * 40))


def heavy_cases():
    """30 November: #856 landed on a run without the two heavy macOS legs (no
    full-ci label), and main's own run was the first to try them: both red."""
    yield "code built, no heavy macOS leg (no full-ci label)", full_run(heavy=False), "HEAVY"
    yield "the same while the gate still runs: said at once", full_run(heavy=False, gate=None), "HEAVY"
    yield "the same while a light leg still runs", \
        full_run(heavy=False, gate=False, **{LEGS[14]: None}), "HEAVY"
    yield "the same with a light leg failed: still the heavy legs first", \
        full_run(heavy=False, gate="FAILURE", **{LEGS[13]: "FAILURE"}), "HEAVY"
    yield "one heavy leg of the two", without(full_run(), HEAVY[1]), "HEAVY"
    yield "the other heavy leg of the two", without(full_run(), HEAVY[0]), "HEAVY"
    yield "a heavy leg still running", full_run(gate=None, **{HEAVY[0]: None}), "WAIT"
    yield "a heavy leg failed: a failure like any other", \
        full_run(gate="FAILURE", **{HEAVY[1]: "FAILURE"}), "FAILED"
    yield "a heavy leg cancelled: rerun it", full_run(gate="FAILURE", **{HEAVY[0]: "CANCELLED"}), "CANCELLED"
    yield "a heavy leg there but skipped, the gate green: not a pass", \
        full_run(**{HEAVY[0]: "SKIPPED"}), "HEAVY"
    yield "Markdown only: no heavy leg is owed", markdown_only_run(), "LAND", {"files": DOCS}
    # 23 December: a fork's run skips the same matrices, so the mark alone is no excuse.
    yield "a fork's pull request that changes C++: no leg built it", fork_run(), "HEAVY", {"files": CODE}
    yield "a fork's pull request of a document and C++", fork_run(), "HEAVY", {"files": DOCS + CODE}
    yield "a fork's pull request that changes docs/format, which tests open", fork_run(), "HEAVY", \
        {"files": ["adi_daw/docs/format/SPEC.md"]}
    yield "a fork's pull request, its files unknown", fork_run(), "HEAVY", {"files": None}
    # 24 December: nor is "documents alone". On a fork the validators skip too, and
    # some documents are read by a leg or by a validator.
    for doc in ("docs/OPS.md", "docs/SETTINGS-CATALOGUE.md", "docs/EXTERNAL-CODE.md",
                "docs/PLAN.md", "docs/parity-settings.md"):
        yield f"a fork's pull request of {doc} alone: not even the validators ran", fork_run(), "HEAVY", \
            {"files": ["adi_daw/" + doc]}
    yield "a stacked fork's pull request of documents alone", fork_run(), "HEAVY", \
        {"files": DOCS, "base": STACK}
    yield "a stack top with a run of documents alone, from before its base changed", \
        markdown_only_run(), "HEAVY", {"files": DOCS, "base": STACK}
    r = [dict(c, conclusion="SKIPPED") if c["name"].startswith("validators") else c for c in markdown_only_run()]
    yield "documents alone, and every validators job skipped", r, "HEAVY", {"files": DOCS}
    r = [dict(c, workflowName="another workflow") if c["name"].startswith("validators") else c
         for c in markdown_only_run()]
    yield "documents alone, and only another workflow's validators passed", r, "HEAVY", {"files": DOCS}
    yield "the matrices skipped, and code in the change", markdown_only_run(), "HEAVY", {"files": CODE}
    r = markdown_only_run()
    yield "Markdown only whose plan has not skipped the matrices yet", \
        without(r, "matrix.name", "gate"), "WAIT"
    # The plan succeeded, the matrices never appeared and the gate is green:
    # no run looks like this, and nothing says the code was not built.
    yield "a green gate with no matrix leg and no skipped matrix either", \
        without(markdown_only_run(), "matrix.name"), "HEAVY"
    yield "an old run without a gate and without the heavy legs", legacy_run(heavy=False), "HEAVY"
    # The newest run alone counts: an older labelled run's heavy legs are not this run's.
    yield "an older run had the heavy legs, the newest has not", \
        full_run(run=500) + full_run(run=700, ui_run=701, heavy=False), "HEAVY"
    yield "an older run lacked them, the newest has them", \
        full_run(run=500, heavy=False) + full_run(run=700, ui_run=701), "LAND"


def pd_cases():
    """24 December: the Pd leg is one of a full run's legs. It is read like any
    other, and a full run from before that day, which skipped it, still lands."""
    yield "the Pd leg still running", full_run(gate=None, **{PD_LEG: None}), "WAIT"
    yield "the Pd leg failed", full_run(gate="FAILURE", **{PD_LEG: "FAILURE"}), "FAILED"
    yield "the Pd leg cancelled: rerun it", full_run(gate="FAILURE", **{PD_LEG: "CANCELLED"}), "CANCELLED"
    yield "a full run from before the change, its Pd leg skipped: main builds it", \
        full_run(**{PD_LEG: "SKIPPED"}), "LAND"
    yield "a full run without a Pd leg at all: main builds it", without(full_run(), PD_LEG), "LAND"
    yield "a light run, its Pd leg skipped: the heavy legs are what it lacks", \
        full_run(heavy=False) + [check(PD_LEG, "SKIPPED")], "HEAVY"


def missing_ui_cases():
    """30 November: "Step 7 UI never ran" landed any pull request into main.
    It is a pass only when ui.yml's paths filter is the reason."""
    none = full_run(ui=False)
    yield "into main, no Step 7 UI run, files unknown: build it", none, "UI", {}
    yield "into main, no Step 7 UI run, a file ui.yml watches: build it", none, "UI", {"files": CODE}
    yield "into main, no Step 7 UI run, only ci.yml changed: the filter explains it", none, "LAND", \
        {"files": [".github/workflows/ci.yml"]}
    yield "into main, no Step 7 UI run, collab/README.md (ci.yml watches it, ui.yml does not)", \
        none, "LAND", {"files": ["adi_daw/collab/README.md"]}
    yield "into main, no Step 7 UI run, ci.yml and a source file", none, "UI", \
        {"files": [".github/workflows/ci.yml"] + CODE}
    yield "into main, Step 7 UI green: the files do not matter", full_run(), "LAND", {"files": CODE}

    # A pull request no workflow watches gets no check at all.
    yield "no check, every file unwatched", [], "UNWATCHED", {"files": COLLAB}
    yield "no check, files unknown", [], "WAIT", {}
    yield "no check, a watched file: the run has not been created yet", [], "WAIT", {"files": CODE}
    yield "no check, a watched and an unwatched file", [], "WAIT", {"files": COLLAB + CODE}
    yield "no check, unwatched files, a stack top: what it carries is unknown", [], "WAIT", \
        {"files": COLLAB, "base": STACK}
    other = [check("build (windows-latest)", "SUCCESS", "console-plugin", 800)]
    yield "only another workflow's check, passed, files unwatched", other, "UNWATCHED", {"files": COLLAB}
    other = [check("build (windows-latest)", "FAILURE", "console-plugin", 800)]
    yield "only another workflow's check, failed", other, "FAILED", {"files": COLLAB}
    other = [check("build (windows-latest)", None, "console-plugin", 800)]
    yield "only another workflow's check, still running", other, "WAIT", {"files": COLLAB}
    other = [check("build (windows-latest)", "CANCELLED", "console-plugin", 800)]
    yield "only another workflow's check, cancelled", other, "CANCELLED", {"files": COLLAB}


def cases():
    yield "all green", full_run(), "LAND"
    yield "Markdown only: validators and the gate", markdown_only_run(), "LAND", {"files": DOCS}
    yield "gate still running", full_run(gate=None), "WAIT"
    yield "a leg still running", full_run(**{"windows x86_64 · msvc · ms stl · suites 1 of 2": None}), "WAIT"
    r = full_run(gate="FAILURE", **{"windows x86_64 · msvc · ms stl · suites 2 of 2": "FAILURE"})
    yield "one half of the Windows suites failed: that half is named", r, "FAILED"
    yield "all three shells but no memory check yet", without(full_run(), MEMORY), "WAIT"
    stale = without(full_run(), MEMORY) + [check(MEMORY, "SUCCESS", UI, 599)]
    yield "an older run passed the memory check", stale, "WAIT"
    other = without(full_run(), MEMORY) + [check(MEMORY, "SUCCESS", "another workflow", 600)]
    yield "an unrelated workflow passed a job with the same name", other, "WAIT"
    yield "the memory check still running", full_run(**{MEMORY: None}), "WAIT"
    yield "the memory check skipped", full_run(**{MEMORY: "SKIPPED"}), "WAIT"
    yield "the memory check failed", full_run(**{MEMORY: "FAILURE"}), "FAILED"
    yield "the memory check cancelled", full_run(**{MEMORY: "CANCELLED"}), "CANCELLED"
    yield "a GUI shell still running", full_run(**{GUI[1]: None}), "WAIT"

    r = full_run(gate="FAILURE", **{"ubuntu x86_64 · gcc · libstdc++": "FAILURE"})
    yield "a leg failed: the leg is named, not the gate", r, "FAILED"

    r = full_run(gate="FAILURE", **{"JUCE on · macos arm64 · apple clang": "CANCELLED"})
    yield "a leg cancelled: rerun it, the gate's failure is its echo", r, "CANCELLED"

    yield "the gate failed and nothing says why", full_run(gate="FAILURE"), "GATE"
    yield "gate green, a GUI shell failed", full_run(**{GUI[0]: "FAILURE"}), "FAILED"
    yield "gate green, a GUI shell cancelled", full_run(**{GUI[2]: "CANCELLED"}), "CANCELLED"
    yield "gate green, a GUI shell neutral", full_run(**{GUI[2]: "NEUTRAL"}), "WAIT"

    # Review of 19 November: Step 7 UI has no gate, and a check GitHub has not
    # created yet is absent, not pending. "Every GUI shell check passed" is
    # true of none, so these landed with the GUI shell never built.
    yield "Step 7 UI planned, no GUI shell check created yet", without(full_run(), *GUI), "WAIT"
    yield "one GUI shell check of three", without(full_run(), GUI[0], GUI[1]), "WAIT"
    yield "two GUI shell checks of three", without(full_run(), GUI[2]), "WAIT"
    r = without(full_run(), *GUI) + [check(n, "SKIPPED", UI, 600) for n in GUI]
    yield "three GUI shell checks, all skipped", r, "LAND"
    r = without(full_run(), *GUI) + [check("GUI shell / ${{ matrix.os }}", "SKIPPED", UI, 600)]
    yield "Markdown only on Step 7 UI, the legs built on adi_daw", r, "LAND"
    r = without(full_run(), UI_PLAN, *GUI) + [check("GUI shell / ${{ matrix.os }}", "SKIPPED", UI, 600)]
    yield "a skipped placeholder with no 'ui: which jobs run' beside it", r, "WAIT"
    r = without(full_run(), *GUI) + [check("GUI shell / ${{ matrix.os }}", "CANCELLED", UI, 600)]
    yield "a cancelled placeholder is not the Markdown answer", r, "WAIT"
    # Marked ready: adi_daw's ready run is green, but Step 7 UI's newest run is
    # still the draft's (every job skipped). That run says nothing about this one.
    r = full_run(run=700, ui=False) + [
        check(UI_PLAN, "SKIPPED", UI, 450),
        check("GUI shell / ${{ matrix.os }}", "SKIPPED", UI, 450)]
    yield "adi_daw ready and green, Step 7 UI's newest run still the draft's", r, "WAIT"
    r = without(full_run(), UI_PLAN)
    yield "a Step 7 UI run from before 'ui: which jobs run' existed", r, "LAND"

    # Review of 19 November: console-plugin.yml and midi-helper.yml both name
    # their jobs "build (<os>)". Keyed by name, the later pass hid the failure.
    r = full_run() + [
        check("build (windows-latest)", "FAILURE", "console-plugin", 800, "2026-11-19T10:00:00Z"),
        check("build (windows-latest)", "SUCCESS", "midi-helper", 810, "2026-11-19T10:30:00Z")]
    yield "one workflow's build failed, another's of the same name passed later", r, "FAILED"
    r = full_run() + [
        check("build (macos-latest)", "CANCELLED", "midi-helper", 810, "2026-11-19T10:00:00Z"),
        check("build (macos-latest)", "SUCCESS", "console-plugin", 800, "2026-11-19T10:30:00Z")]
    yield "one workflow's build cancelled, another's of the same name passed later", r, "CANCELLED"
    r = full_run() + [
        check("build (ubuntu-latest)", None, "console-plugin", 800, "2026-11-19T10:00:00Z"),
        check("build (ubuntu-latest)", "SUCCESS", "midi-helper", 810, "2026-11-19T10:30:00Z")]
    yield "one workflow's build still running, another's of the same name passed", r, "WAIT"
    r = full_run() + [
        check("build (windows-latest)", "SUCCESS", "console-plugin", 800),
        check("build (windows-latest)", "SUCCESS", "midi-helper", 810)]
    yield "both workflows' builds of the same name passed", r, "LAND"

    yield "a draft's run is never a pass", draft_run(), "WAIT"
    r = full_run(run=500, ui_run=600) + draft_run(run=800, ui_run=801)
    yield "an open pull request with a newer skipped close run still waits", r, "WAIT"
    yield "a merged pull request ignores its newer all-skipped close run", r, "LAND", {"merged": True}
    yield "a merged pull request with only a skipped run still waits", draft_run(run=800, ui_run=801), "WAIT", {"merged": True}
    green = full_run(run=500, ui_run=600)
    incomplete = [check("gate", "SKIPPED", ADI, 800)]
    yield "a lone skipped gate cannot reveal an older pass", green + incomplete, "WAIT", {"merged": True}
    pending = r + [check("unfinished", None, ADI, 800)]
    yield "close with another job pending", pending, "WAIT", {"merged": True}
    red = full_run(run=650, ui_run=651, gate="FAILURE", **{LEGS[12]: "FAILURE"})
    yield ("a merged pull request's close run does not hide a newer red run",
           green + red + draft_run(run=800, ui_run=801), "FAILED", {"merged": True})
    r = draft_run() + [check("which legs run", None, ADI, 700, "2026-11-19T12:00:00Z")]
    yield "marked ready: the new run is the one that counts", r, "WAIT"
    r = draft_run() + full_run(run=700, ui_run=701)
    yield "marked ready and green", r, "LAND"

    # land_queue.sh's refresh: run 500 was green, run 700 has finished every leg
    # but its gate has not been created yet. The old green gate must not count.
    r = full_run(run=500) + full_run(run=700, ui_run=701, gate=False)
    yield "a refresh whose gate has not appeared", r, "LEGACY"
    r = full_run(run=500, gate="FAILURE", **{"dependency provenance": "FAILURE"}) \
        + full_run(run=700, ui_run=701)
    yield "an older run's failure is not this run's", r, "LAND"

    r = full_run(gate="FAILURE", **{"ubuntu arm64 · gcc · libstdc++": "FAILURE"})
    r.append(check("ubuntu arm64 · gcc · libstdc++", "SUCCESS", ADI, 500, "2026-11-19T12:00:00Z"))
    r.append(check("gate", "SUCCESS", ADI, 500, "2026-11-19T12:05:00Z"))
    yield "a rerun attempt replaces the failed one", r, "LAND"
    r = full_run(gate="FAILURE", **{"ubuntu arm64 · gcc · libstdc++": "FAILURE"})
    q = check("ubuntu arm64 · gcc · libstdc++", None, ADI, 500, None)
    r.append(q)
    yield "a queued rerun with no start time still waits", r, "WAIT"

    r = full_run() + [check("matrix.name", "CANCELLED", ADI, 500, "2026-11-19T09:00:00Z")]
    yield "an unexpanded name is not a cancellation", r, "LAND"

    yield "an old run without a gate, every check passed", legacy_run(), "LEGACY"
    yield "an old run without a gate, 18 passed", legacy_run(18), "WAIT"
    r = legacy_run()
    r[5]["conclusion"] = "FAILURE"
    yield "an old run without a gate, one failed", r, "FAILED"
    # Review of 19 November: the old count is no answer about the GUI shell.
    # 23 passed legs, Step 7 UI planned, and not one GUI shell check created
    # yet: LEGACY landed it with the shell unbuilt.
    r = [check(n, "SUCCESS", ADI, 300) for n in HEAVY + LEGS + ["extra leg 1", "extra leg 2", "extra leg 3"]]
    r.append(check(UI_PLAN, "SUCCESS", UI, 301))
    yield "an old run without a gate, 24 passed, Step 7 UI planned, no GUI shell yet", r, "WAIT"
    yield "no checks at all", [], "WAIT"


# ---------------------------------------------------------------------------
# The workflow files
# ---------------------------------------------------------------------------

def event_block(txt: str, event: str) -> str:
    """The lines under `  <event>:` in a workflow's `on:`."""
    m = re.search(rf"^  {event}:[ \t]*\n((?:    .*\n|[ \t]*\n)*)", txt, re.M)
    return m.group(1) if m else ""


def event_paths(txt: str, event: str) -> list[str] | None:
    """An event's `paths` list, written on one line or as a block."""
    block = event_block(txt, event)
    m = re.search(r"^    paths:[ \t]*(\[.*\])?[ \t]*\n((?:      .*\n|[ \t]*\n)*)", block, re.M)
    if not m:
        return None
    if m.group(1):
        return [a or b for a, b in re.findall(r"'([^']*)'|\"([^\"]*)\"", m.group(1))]
    return [a or b or c for a, b, c in
            re.findall(r"^      - (?:'([^']*)'|\"([^\"]*)\"|(\S+))[ \t]*$", m.group(2), re.M)]


def event_types(txt: str, event: str) -> list[str]:
    m = re.search(r"^    types:[ \t]*\[([^\]]*)\]", event_block(txt, event), re.M)
    return [s.strip() for s in m.group(1).split(",")] if m else []


def plan_legs(ci: str) -> dict[str, bool]:
    """Every leg the plan job writes into its matrices, and whether it is heavy."""
    m = re.search(r"^ {10}build = \[\n(.*?)^ {10}def keep", ci, re.M | re.S)
    legs = {}
    for d in re.findall(r"\{[^{}]*\}", m.group(1) if m else ""):
        name = re.search(r'"name":\s*"([^"]+)"', d)
        if name:
            legs[name.group(1)] = bool(re.search(r'"heavy":\s*True', d))
    return legs


def workflow_names() -> list[tuple[str, bool]]:
    """land_checks.py's names against the workflow files that produce them. A
    renamed workflow or job, a fourth GUI shell, a new heavy leg or a changed
    paths filter would otherwise make every landing WAIT forever, or worse,
    stop looking."""
    root = HERE.parents[3]
    ci = (root / ".github/workflows/ci.yml").read_text(encoding="utf-8")
    ui = (root / ".github/workflows/ui.yml").read_text(encoding="utf-8")
    proven = (root / ".github/scripts/already_proven.py").read_text(encoding="utf-8")
    pd_job = re.search(r"^  pd-double:\n((?:    .*\n)*)", ci, re.M)

    def top_name(txt):
        m = re.search(r"^name:\s*['\"]?(.+?)['\"]?\s*$", txt, re.M)
        return m.group(1) if m else None

    def job_names(txt):
        return [m.group(1) for m in re.finditer(r"^    name:\s*['\"]?(.+?)['\"]?\s*$", txt, re.M)]

    shell = re.search(r"^  shell:\n(?:    .*\n|\s*\n)*?\s+os:\s*\[([^\]]*)\]", ui, re.M)
    oses = [s.strip() for s in shell.group(1).split(",") if s.strip()] if shell else []
    legs = plan_legs(ci)
    heavy = [n for n, h in legs.items() if h]
    light = [n for n, h in legs.items() if not h]
    full = re.search(r"^\s+FULL: \$\{\{(.*)\}\}\s*$", ci, re.M)
    types = [event_types(ci, "pull_request"), event_types(ui, "pull_request")]
    matrix_jobs = re.findall(r"^  (build|strict):\n    name: '?\$\{\{ matrix\.name \}\}'?\s*$", ci, re.M)
    return [
        (f"ci.yml is the workflow {land_checks.GATE_WORKFLOW!r}",
         top_name(ci) == land_checks.GATE_WORKFLOW),
        (f"ci.yml has a job named {land_checks.GATE!r}", land_checks.GATE in job_names(ci)),
        (f"ui.yml is the workflow {land_checks.GUI_WORKFLOW!r}",
         top_name(ui) == land_checks.GUI_WORKFLOW),
        (f"ui.yml has a job named {land_checks.GUI_PLAN!r}", land_checks.GUI_PLAN in job_names(ui)),
        ("ui.yml has exactly one window memory check under the expected name",
         job_names(ui).count(MEMORY) == 1 and land_checks.GUI_MEMORY == MEMORY),
        (f"ui.yml's shell job is named {land_checks.GUI_PREFIX!r}...",
         any(n.startswith(land_checks.GUI_PREFIX) for n in job_names(ui))),
        (f"ui.yml's shell matrix has GUI_SHELLS = {land_checks.GUI_SHELLS} systems "
         f"(found {oses})", len(oses) == land_checks.GUI_SHELLS),
        (f"ci.yml's plan job marks as heavy exactly HEAVY_LEGS (found {heavy})",
         len(heavy) == 2 and sorted(heavy) == sorted(land_checks.HEAVY_LEGS)),
        (f"ci.yml's plan job writes exactly LIGHT_LEGS as its other legs (found {len(light)})",
         bool(light) and sorted(light) == sorted(land_checks.LIGHT_LEGS)),
        ("ci.yml's plan runs the heavy legs off a pull request, or for the label full-ci",
         bool(full) and "github.event_name != 'pull_request'" in full.group(1)
         and "contains(github.event.pull_request.labels.*.name, 'full-ci')" in full.group(1)),
        ("ci.yml's build and strict jobs are named by their matrix alone, so a skipped one "
         f"is the check {land_checks.MATRIX_PLACEHOLDER!r}",
         sorted(matrix_jobs) == ["build", "strict"]),
        # land_top.sh says "a label alone starts no run", and merge_stack.sh
        # says a retarget starts none: true while neither event type is listed.
        (f"neither workflow runs on a label or on a changed base (types {types[0]})",
         all(t and "labeled" not in t and "edited" not in t for t in types)),
        ("ci.yml's paths for a pull request are CI_PR_PATHS (None: no filter)",
         event_paths(ci, "pull_request") == as_list(land_checks.CI_PR_PATHS)),
        ("ci.yml's paths for a push are CI_PUSH_PATHS",
         event_paths(ci, "push") == as_list(land_checks.CI_PUSH_PATHS)),
        ("ui.yml's paths for a pull request are UI_PR_PATHS",
         event_paths(ui, "pull_request") == as_list(land_checks.UI_PR_PATHS)),
        ("ui.yml's paths for a push are UI_PUSH_PATHS",
         event_paths(ui, "push") == as_list(land_checks.UI_PUSH_PATHS)),
        # The proof that lets main skip its legs hangs on names and on one notice.
        (f"the first jobs are named {land_checks.PLAN!r} and {land_checks.GUI_PLAN!r}, where "
         "already_proven.py looks for the tree",
         job_names(ci)[:1] == [land_checks.PLAN] and job_names(ui)[:1] == [land_checks.GUI_PLAN]),
        ("both first jobs write down the tree they check out, under the title already_proven.py reads",
         all(re.search(r"""tree=\$\(git rev-parse 'HEAD\^\{tree\}'\)\n\s+echo "::notice title="""
                       + re.search(r'^NOTICE = "(.+)"$', proven, re.M).group(1) + r'::\$tree"', w)
             for w in (ci, ui))),
        (f"both workflows have the job {land_checks.PROOF_PREFIX!r}, named by the proof alone",
         all(re.search(rf"^  already-proven:\n    name: '{land_checks.PROOF_PREFIX}: "
                       r"\$\{\{ needs\.(?:plan|changes)\.outputs\.proof \}\}'$", w, re.M) for w in (ci, ui))),
        ("both ask already_proven.py about their own file, on a push alone, and build when it fails",
         all(re.search(rf"id: proof\n\s+if: github\.event_name == 'push'\n(?:.*\n){{1,5}}?\s+out=\$\(python3 -I "
                       rf"\.github/scripts/already_proven\.py {f}\) \|\| out='mode='\n", w)
             for f, w in (("ci.yml", ci), ("ui.yml", ui)))),
        (f"ci.yml has one job named {land_checks.VALIDATORS_PREFIX!r}..., a matrix",
         sum(n.startswith(land_checks.VALIDATORS_PREFIX) and "${{ matrix." in n for n in job_names(ci)) == 1),
        ("ci.yml's job pd-double is named PD_LEG, and only plan's list of skips leaves it out",
         bool(pd_job) and f"    name: '{PD_LEG}'\n" in pd_job.group(1)
         and "    if: ${{ !contains(needs.plan.outputs.skips, 'pd-double') }}\n" in pd_job.group(1)),
        ("both workflows still run on a pull request and on a push to main",
         all(event_block(w, e) for w in (ci, ui) for e in ("pull_request", "push"))),
    ]


def as_list(paths):
    return None if paths is None else list(paths)


def path_checks() -> list[tuple[str, bool]]:
    ci, ui = land_checks.CI_PATHS, land_checks.UI_PATHS
    w = land_checks.watched
    table = [
        ("adi_daw/src/adi/core/store.cpp", True, True),
        ("adi_daw/CMakeLists.txt", True, True),
        ("adi_daw/docs/PLAN.md", True, True),
        ("adi_daw/collab/win.md", False, False),
        ("adi_daw/collab/win/tools/land_top.sh", True, False),   # the landing tools start ci.yml since 30 November
        ("adi_daw/collab/window/parity-floors.json", True, False),
        ("adi_daw/collab/README.md", True, False),     # put back after the exclusion, in ci.yml only
        (".github/workflows/ci.yml", True, False),
        (".github/workflows/ui.yml", False, True),
        (".github/scripts/markdown_only.sh", True, True),
        (".github/scripts/test_markdown_only.sh", True, False),
        (".github/scripts/already_proven.py", True, True),
        (".github/scripts/test_already_proven.py", True, False),
        (".github/workflows/console-plugin.yml", False, False),
        ("adi_daw", False, False),                     # the folder's name alone is not a file in it
        ("adi_daw_other/x.cpp", False, False),
        ("README.md", False, False),
    ]
    out = [(f"paths: {p} is {'watched' if a else 'not watched'} by ci.yml, "
            f"{'watched' if b else 'not watched'} by ui.yml", w(p, ci) == a and w(p, ui) == b)
           for p, a, b in table]
    out.append(("paths: one watched file among unwatched ones starts the run",
                land_checks.starts_run(COLLAB + CODE, ci) and not land_checks.starts_run(COLLAB, ci)
                and not land_checks.starts_run([], ci)))
    try:
        land_checks.watched("a.cpp", ["src/[ab]*.cpp"])
        refused = False
    except ValueError:
        refused = True
    out.append(("paths: a pattern this does not understand raises, never guesses", refused))
    out.append(("paths: no filter at all (None) watches every file and starts on any change",
                w("README.md", None) and land_checks.starts_run([], None)
                and land_checks.starts_run(COLLAB, None)))
    doc = land_checks.is_document
    out.append(("documents: Markdown under docs and collab, and nothing else",
                all(map(doc, ("adi_daw/docs/PLAN.md", "adi_daw/collab/win.md", "adi_daw/docs/review/x.md")))
                and not any(map(doc, ("adi_daw/docs/format/SPEC.md", "adi_daw/docs/a.png", "adi_daw/README.md",
                                      "adi_daw/src/x.md", "docs/x.md", "adi_daw/docs.md")))))
    cf = land_checks.changed_files
    out.append(("files: a whole list is read", cf({"files": [{"path": "a"}, {"path": "b"}],
                                                   "changedFiles": 2}) == ["a", "b"]))
    out.append(("files: a list cut short (gh lists 100) is unknown, not short",
                cf({"files": [{"path": "a"}], "changedFiles": 143}) is None))
    out.append(("files: no list, or no count, is unknown",
                cf({"statusCheckRollup": []}) is None and cf({"files": [{"path": "a"}]}) is None
                and cf([]) is None))
    out.append(("files: no file at all is a whole, empty list", cf({"files": [], "changedFiles": 0}) == []))
    return out


# ---------------------------------------------------------------------------
# Main's own run
# ---------------------------------------------------------------------------

MAIN_LEGS = LEGS + HEAVY + [PD_LEG, "gate"]
SHA_A, SHA_B, SHA_C = "a" * 40, "b" * 40, "c" * 40


def main_run(run=7000, sha=SHA_B, status="completed", conclusion="success", drop=(), **over):
    """A push run of ci.yml on main as `gh run view` prints it. over: a leg's
    conclusion; None for one still running."""
    jobs = [ui_job(n, over.get(n, "success"), run) for n in MAIN_LEGS if n not in drop]
    return dispatched(jobs, status, conclusion, run, sha)


def main_ui_run(run=7001, sha=SHA_B, status="completed", conclusion="success", drop=(), **over):
    jobs = [ui_job(n, over.get(n, "success"), run) for n in [UI_PLAN] + UI_BUILDS if n not in drop]
    return dispatched(jobs, status, conclusion, run, sha)


def skipped_run(mode, proof=500, run=7000, sha=SHA_B, wf=ADI, record="success", drop=(), **over):
    """A push run on main that skipped its legs, the Pd leg too, because run
    `proof` proved them."""
    name = land_checks.proof_name(mode, proof)
    if wf == UI:
        jobs = [ui_job(UI_PLAN, "success", run), ui_job(name, record, run),
                ui_job(MEMORY, "skipped", run), ui_job("GUI shell / ${{ matrix.os }}", "skipped", run)]
    else:
        ran = {LEGS[0], "gate", *(LEGS[1:6] if mode == land_checks.DOCUMENTS else [])}
        legs = [n for n in MAIN_LEGS if n not in HEAVY and n not in LEGS[12:]] + ["matrix.name"]
        jobs = [ui_job(n, over.get(n, "success" if n in ran else "skipped"), run) for n in legs]
        jobs.append(ui_job(name, record, run))
    return dispatched([j for j in jobs if j["name"] not in drop], "completed",
                      over.get("conclusion", "success"), run, sha)


def proof_run(run=500, sha=SHA_A, wf=ADI, heavy=True, **over):
    """The pull request's run that is named as the proof, as land_read.py reads it."""
    names = [UI_PLAN] + UI_BUILDS if wf == UI else LEGS + (HEAVY if heavy else []) + [PD_LEG, "gate"]
    jobs = [ui_job(n, over.get(n, "success"), run) for n in names]
    jobs.append(ui_job("already proven:", "skipped", run))
    return dict(dispatched(jobs, over.get("status", "completed"), over.get("conclusion", "success"), run, sha),
                event="pull_request", workflowName=wf)


def proof_checks() -> list[tuple[str, bool]]:
    """proof_problems: what may stand for the legs main did not run."""
    pp, same, docs = land_checks.proof_problems, land_checks.SAME_TREE, land_checks.DOCUMENTS
    ok, old = proof_run(), proof_run(**{PD_LEG: "skipped"})
    none = dict(old, jobs=[j for j in old["jobs"] if j["name"] != PD_LEG])
    bad = [
        ("a heavy macOS leg missing", same, proof_run(heavy=False), ADI, []),
        ("a heavy macOS leg skipped", same, proof_run(**{HEAVY[0]: "skipped"}), ADI, []),
        ("a light leg skipped", same, proof_run(**{LEGS[15]: "skipped"}), ADI, []),
        ("red", same, proof_run(conclusion="failure", gate="failure"), ADI, []),
        ("cancelled", same, proof_run(conclusion="cancelled"), ADI, []),
        ("still running", same, proof_run(status="in_progress", conclusion=""), ADI, []),
        ("not there", same, {}, ADI, []),
        ("a run of the other workflow", same, proof_run(wf=UI), ADI, []),
        ("the main workflow's run named by the GUI workflow", same, ok, UI, []),
        ("a tree that differs from main's by one file", same, ok, ADI, CODE),
        ("a tree that could not be compared", same, ok, ADI, None),
        ("documents, but a source file changed too", docs, ok, ADI, ["adi_daw/docs/PLAN.md"] + CODE),
        ("documents, but docs/format changed", docs, ok, ADI, ["adi_daw/docs/format/SPEC.md"]),
        ("documents, but the comparison was cut short", docs, ok, ADI, None),
        ("a push run of main that skipped its Pd leg", docs, dict(old, event="push"), ADI, []),
        ("a push run of main without a Pd leg", docs, dict(none, event="push"), ADI, []),
        ("the Pd leg failed", same, proof_run(**{PD_LEG: "failure"}), ADI, []),
        ("the Pd leg cancelled", same, proof_run(**{PD_LEG: "cancelled"}), ADI, []),
        ("the Pd leg still running", same, proof_run(**{PD_LEG: None}), ADI, []),
        ("the window memory check skipped", same, proof_run(wf=UI, **{MEMORY: "skipped"}), UI, []),
        ("two GUI shells of three", same, proof_run(wf=UI, **{GUI[2]: "skipped"}), UI, []),
    ]
    out = [(f"proof refused: {label}", bool(pp(m, r, wf, f))) for label, m, r, wf, f in bad]
    out += [("proof taken: the pull request's whole run, the same tree", pp(same, ok, ADI, []) == []),
            ("proof taken: Step 7 UI's whole run, the same tree", pp(same, proof_run(wf=UI), UI, []) == []),
            ("proof taken: only documents, and files nobody watches, changed since",
             pp(docs, ok, ADI, ["adi_daw/docs/PLAN.md", "adi_daw/collab/win.md", "tools/x.json"]) == []),
            ("proof taken for the rest: a pull request's whole run without a Pd leg, or with a skipped one",
             not any(pp(m, r, ADI, []) for m in (same, docs) for r in (old, none))),
            ("the Pd leg is proven where it passed, and nowhere else", land_checks.pd_passed(ok)
             and not any(map(land_checks.pd_passed, (old, none, {}, proof_run(wf=UI), *(
                 proof_run(**{PD_LEG: c}) for c in (None, "failure", "cancelled", "timed_out", "neutral"))))))]
    for label, name, want in [
            ("no number", "already proven: same tree as run ", None),
            ("the job skipped, its name never filled in", "already proven: ${{ needs.plan.outputs.proof }}", None),
            ("words after the number", "already proven: same tree as run 5 or so", None),
            ("another reason", "already proven: by the lead's word, run 5", None),
            ("the real one", "already proven: same tree as run 5", (same, 5))]:
        got = land_checks.recorded_proof({"jobs": [ui_job(name)]})
        out.append((f"proof's name: {label}: {got}", got == want))
    return out


def main_state_cases():
    st = land_checks.main_run_state
    same, docs = land_checks.SAME_TREE, land_checks.DOCUMENTS
    yield "main: the legs skipped, the proof read and it holds", st(skipped_run(same), ADI, [], True), "GREEN", []
    # 24 December: the run named may have no green Pd leg. Main then owes that one leg.
    built = {PD_LEG: "success"}
    yield "main: the run named lacks the Pd leg, and main built it", \
        st(skipped_run(same, **built), ADI, [], False), "GREEN", []
    yield "main: the run named has the Pd leg, and main built it all the same", \
        st(skipped_run(same, **built), ADI, [], True), "GREEN", []
    yield "main: the run named lacks the Pd leg, and main skipped it too", \
        st(skipped_run(same), ADI, [], False), "RED", []
    yield "main: the same, and nobody said whether that run has it", st(skipped_run(same), ADI, []), "RED", []
    yield "main: the run named lacks the Pd leg, and main has no such job", \
        st(skipped_run(same, drop=(PD_LEG,)), ADI, [], False), "RED", []
    yield "main: the run named lacks the Pd leg, which still runs on main", \
        st(dict(skipped_run(same, drop=("gate",), **{PD_LEG: None}), status="in_progress", conclusion=""),
           ADI, [], False), "WAIT", []
    yield "main: the Pd leg failed on main, though the run named has it", \
        st(skipped_run(same, conclusion="failure", gate="failure", **{PD_LEG: "failure"}), ADI, [], True), "RED", \
        [PD_LEG, "gate"]
    yield "main: documents alone since a run that built everything", st(skipped_run(docs), ADI, [], True), "GREEN", []
    yield "main: documents alone since a run without the Pd leg, which main built after it", \
        st(skipped_run(docs), ADI, [], False), "GREEN", []
    yield "main: documents alone, but the validators, which read them, did not run", \
        st(skipped_run(docs, **{n: "skipped" for n in LEGS[1:6]}), ADI, []), "RED", []
    yield "main: Step 7 UI skipped, the proof holds", st(skipped_run(same, wf=UI), UI, []), "GREEN", []
    yield "main: the legs skipped and nobody read the proof", st(skipped_run(same, **built), ADI), "RED", []
    yield "main: Step 7 UI skipped and nobody read the proof", st(skipped_run(same, wf=UI), UI), "RED", []
    yield "main: the legs skipped and the proof does not hold", st(skipped_run(same), ADI, ["x"], True), "RED", []
    yield "main: the legs skipped with no job that says why", \
        st(skipped_run(same, drop=(land_checks.proof_name(same, 500),)), ADI, [], True), "RED", []
    yield "main: the job that says why was itself skipped", \
        st(skipped_run(same, record="skipped"), ADI, [], True), "RED", []
    yield "main: Step 7 UI skipped its shells with no job that says why", \
        st(dispatched([ui_job(UI_PLAN), ui_job("GUI shell / ${{ matrix.os }}", "skipped")]), UI, []), "RED", []
    yield "main: proven but for the Pd leg, and that failed", \
        st(skipped_run(same, conclusion="failure", gate="failure", **{PD_LEG: "failure"}), ADI, []), "RED", \
        [PD_LEG, "gate"]
    yield "main: proven, but no gate", st(skipped_run(same, drop=("gate",)), ADI, [], True), "RED", []
    yield "main: every leg success", st(main_run(), ADI), "GREEN", []
    yield "main: a leg failed", \
        st(main_run(conclusion="failure", gate="failure", **{HEAVY[0]: "failure"}), ADI), "RED", \
        [HEAVY[0], "gate"]
    yield "main: a leg failed while others still run: red at once", \
        st(main_run(status="in_progress", conclusion="", drop=("gate",),
                    **{LEGS[17]: "failure", HEAVY[0]: None, HEAVY[1]: None}), ADI), "RED", [LEGS[17]]
    yield "main: nothing red, legs still running", \
        st(main_run(status="in_progress", conclusion="", drop=("gate",), **{HEAVY[0]: None}), ADI), \
        "WAIT", []
    yield "main: every leg finished, the gate not created yet", \
        st(main_run(status="in_progress", conclusion="", drop=("gate",)), ADI), "WAIT", []
    yield "main: a leg cancelled is not green", \
        st(main_run(conclusion="failure", gate="failure", **{LEGS[15]: "cancelled"}), ADI), "RED", \
        [LEGS[15], "gate"]
    yield "main: a leg timed out is not green", \
        st(main_run(conclusion="failure", gate="failure", **{LEGS[12]: "timed_out"}), ADI), "RED", \
        [LEGS[12], "gate"]
    yield "main: a leg skipped, vouched for by a green gate", \
        st(main_run(**{LEGS[8]: "skipped"}), ADI), "GREEN", []
    yield "main: it built everything but the Pd leg, which it skipped", \
        st(main_run(**{PD_LEG: "skipped"}), ADI), "RED", []
    yield "main: it built everything and has no Pd leg", st(main_run(drop=(PD_LEG,)), ADI), "RED", []
    yield "main: ended with no gate leg", st(main_run(drop=("gate",)), ADI), "RED", []
    yield "main: ended without a heavy macOS leg (never started)", \
        st(main_run(drop=(HEAVY[1],)), ADI), "RED", []
    yield "main: a heavy macOS leg skipped", st(main_run(**{HEAVY[0]: "skipped"}), ADI), "RED", []
    yield "main: every leg green but the run concluded cancelled", \
        st(main_run(conclusion="cancelled"), ADI), "RED", []
    yield "main: the run ended with no job", st(dispatched([], "completed", "failure", 7000, SHA_B), ADI), \
        "RED", []
    yield "main: queued, no job yet", st(dispatched([], "queued", "", 7000, SHA_B), ADI), "WAIT", []
    yield "main: the memory check missing", st(main_ui_run(drop=(MEMORY,)), UI), "RED", []
    yield "main: the memory check skipped", st(main_ui_run(**{MEMORY: "skipped"}), UI), "RED", []
    yield "main: the memory check failed", \
        st(main_ui_run(conclusion="failure", **{MEMORY: "failure"}), UI), "RED", [MEMORY]
    yield "main: Step 7 UI, three shells and the memory check green", st(main_ui_run(), UI), "GREEN", []
    yield "main: Step 7 UI, a shell failed", \
        st(main_ui_run(conclusion="failure", **{GUI[0]: "failure"}), UI), "RED", [GUI[0]]
    yield "main: Step 7 UI ended with two shells of three", st(main_ui_run(drop=(GUI[2],)), UI), "RED", []
    yield "main: Step 7 UI, a shell still running", \
        st(main_ui_run(status="in_progress", conclusion="", **{GUI[1]: None}), UI), "WAIT", []
    yield "main: Step 7 UI, a shell cancelled", \
        st(main_ui_run(conclusion="cancelled", **{GUI[1]: "cancelled"}), UI), "RED", [GUI[1]]


# ---------------------------------------------------------------------------
# A failed job's log
# ---------------------------------------------------------------------------

def stamped(text: str) -> str:
    """Lines as a job log has them: GitHub's timestamp before each."""
    return "".join(f"2026-11-30T09:08:{i % 60:02d}.0928124Z {line}\n"
                   for i, line in enumerate(text.splitlines()))


LOG_ONE = stamped("""\
 3/12 Test #228: adi_warp_playback_tests ..........***Failed   33.03 sec
[warp cache]
FAIL a reopened project reuses the complete prepared warp
FAIL -- 41 checks, 1 failure(s)

 4/12 Test #229: adi_other_tests ..................   Passed    0.10 sec

92% tests passed, 1 tests failed out of 12

The following tests FAILED:
\t228 - adi_warp_playback_tests (Failed)
Errors while running CTest
##[error]Process completed with exit code 8.
Post job cleanup.
""")
# Main's run of 30 November: standard error's line landed between the heading and the row.
LOG_INTERLEAVED = stamped("""\
133/370 Test #128: adi_param_live_replay_tests ...............***Failed    3.12 sec
  FAIL  a replayed gesture lands on the same block
294/370 Test #299: adi_loudness_ffmpeg_tests .................***Skipped   0.01 sec

99% tests passed, 1 tests failed out of 370

The following tests did not run:
\t299 - adi_loudness_ffmpeg_tests (Skipped)

The following tests FAILED:
Errors while running CTest
\t128 - adi_param_live_replay_tests (Failed)
##[error]Process completed with exit code 8.
\t999 - not_a_test_row_after_the_step_ended (Failed)
""")
LOG_TWO_LISTS = stamped("""\
The following tests FAILED:
\t 12 - adi_history_tests (Timeout)
\t335 - adi_ui_shell_tests (Failed)
Errors while running CTest
\x1b[36;1mctest --test-dir build -R shell\x1b[0m
22/27 Test #335: adi_ui_shell_tests .................***Failed  166.84 sec
JUCE Assertion failure in test_ui_shell.cpp:30826
FAIL SC-313: the hidden editor starts unowned and desktop-wide topmost
FAIL SC-313: a peerless owner leaves the native state intact for the fallback
FAIL a third line
FAIL a fourth line, more than is kept
The following tests FAILED:
\t335 - adi_ui_shell_tests (Failed)
\t 40 - adi_new_tests (Not Run)
Errors while running CTest
""")
LOG_RUNNER = stamped("""\
[ 52%] Building CXX object CMakeFiles/adi_core.dir/src/adi/core/store.cpp.o
##[error]The runner has received a shutdown signal. This can happen when the runner service is stopped.
##[error]Process completed with exit code 143.
""")
LOG_TESTS_THEN_RUNNER = LOG_ONE + stamped("##[error]The operation was canceled.\n")
LOG_COMPILE = stamped("""\
/home/runner/work/Adi/Adi/adi_daw/src/adi/core/store.cpp:12:5: error: unused variable 'x' [-Werror]
ninja: build stopped: subcommand failed.
##[error]Process completed with exit code 1.
""")
LOST = ("The hosted runner lost communication with the server. Anything in your workflow that "
        "terminates the runner process, starves it for CPU/Memory, or blocks its network access "
        "can cause this error.")


def log_checks() -> list[tuple[str, bool]]:
    ft, rf = land_checks.failing_tests, land_checks.runner_fault
    one, inter, two = ft(LOG_ONE), ft(LOG_INTERLEAVED), ft(LOG_TWO_LISTS)
    return [
        ("log: ctest's list names the failing test and its reason",
         [(t["name"], t["why"]) for t in one] == [("adi_warp_playback_tests", "Failed")]),
        ("log: the test's own FAIL lines follow, without the total",
         bool(one) and one[0]["lines"] == ["FAIL a reopened project reuses the complete prepared warp"]),
        ("log: a row after 'Errors while running CTest' is still read",
         [t["name"] for t in inter] == ["adi_param_live_replay_tests"]),
        ("log: an indented FAIL line is read",
         bool(inter) and inter[0]["lines"] == ["FAIL  a replayed gesture lands on the same block"]),
        ("log: a skipped test is not a failing one, nor a row after the step ended",
         all(t["name"] not in ("adi_loudness_ffmpeg_tests", "not_a_test_row_after_the_step_ended")
             for t in inter)),
        ("log: two ctest lists, each name once, in order",
         [(t["name"], t["why"]) for t in two] == [("adi_history_tests", "Timeout"),
                                                  ("adi_ui_shell_tests", "Failed"),
                                                  ("adi_new_tests", "Not Run")]),
        (f"log: at most {land_checks.CHECK_LINES_MAX} FAIL lines of a test are kept",
         len(two) > 1 and len(two[1]["lines"]) == land_checks.CHECK_LINES_MAX
         and two[1]["lines"][0].startswith("FAIL SC-313: the hidden editor")),
        ("log: no ctest list, no failing test", ft(LOG_RUNNER) == [] and ft(LOG_COMPILE) == [] and ft("") == []),
        ("log: a runner shut down is a runner fault", rf(LOG_RUNNER) == "received a shutdown signal"),
        ("log: a compile error is not a runner fault", rf(LOG_COMPILE) == ""),
        ("log: no log, and an annotation that the runner was lost",
         rf("", [LOST]) == "lost communication with the server"),
        ("log: no log and no annotation is not a runner fault", rf("", []) == ""),
        ("log: a failing test is never excused as a runner fault",
         rf(LOG_TESTS_THEN_RUNNER, [LOST]) == ""),
    ]


# ---------------------------------------------------------------------------
# land_read.py on canned gh answers
# ---------------------------------------------------------------------------

R = "arieladi/Adi"


class FakeGh:
    """Answers `gh` from tables, and keeps every call made."""

    def __init__(self, head=SHA_B):
        self.head = head
        self.runs = {"ci.yml": [], "ui.yml": []}   # newest first, as gh lists them
        self.proofs = []                           # pull requests' runs, seen by id only
        self.compare = {}                          # "base...head" -> answer
        self.jobs, self.logs, self.annotations = {}, {}, {}
        self.calls = []

    def add(self, wf, run):
        self.runs[wf].append(run)
        return self

    def __call__(self, args):
        self.calls.append(list(args))
        a = list(args)
        if a[:2] == ["run", "list"]:
            runs = self.runs[a[a.index("--workflow") + 1]]
            if "--commit" in a:
                runs = [r for r in runs if r["headSha"] == a[a.index("--commit") + 1]]
            limit = int(a[a.index("--limit") + 1])
            return 0, json.dumps([{k: r.get(k) for k in ("databaseId", "headSha", "status", "conclusion")}
                                  for r in runs[:limit]])
        if a[:2] == ["run", "view"]:
            for runs in (*self.runs.values(), self.proofs):
                for r in runs:
                    if str(r["databaseId"]) == a[2]:
                        return 0, json.dumps(r)
            return 1, ""
        if a[0] == "api":
            path = a[-1]
            if path == f"repos/{R}/commits/main":
                return 0, json.dumps({"sha": self.head, "commit": {"message": "Merge pull request #1\n\nbody"}})
            if "/compare/" in path:
                key = path.split("/compare/")[1]
                return (0, json.dumps(self.compare[key])) if key in self.compare else (1, "")
            m = re.search(r"/actions/jobs/(\d+)(/logs)?$", path)
            if m and m.group(2):
                return (0, self.logs[m.group(1)]) if m.group(1) in self.logs else (1, "")
            if m:
                return (0, json.dumps(self.jobs[m.group(1)])) if m.group(1) in self.jobs else (1, "")
            m = re.search(r"/check-runs/(\d+)/annotations$", path)
            if m:
                return 0, json.dumps(self.annotations.get(m.group(1), []))
        return 1, ""

    def job_of(self, run, name, log="", annotations=(), steps=()):
        """Make the named job of a run readable: its record, log and annotations."""
        job = next(j for j in run["jobs"] if j["name"] == name)
        jid = job["url"].rsplit("/", 1)[1]
        self.jobs[jid] = {"name": name, "conclusion": job["conclusion"],
                          "steps": [{"name": s, "conclusion": "failure"} for s in steps]}
        if log:
            self.logs[jid] = log
        self.annotations[jid] = [{"annotation_level": "failure", "message": m} for m in annotations]
        return job["url"]


def only_reads(calls) -> bool:
    """Every call a GET: gh api with no method, field or input; gh run list or view."""
    for a in calls:
        if a[0] == "api":
            if any(x in ("-X", "--method", "-f", "-F", "--field", "--raw-field", "--input") for x in a):
                return False
        elif a[:2] not in (["run", "list"], ["run", "view"]):
            return False
    return True


def read_checks() -> list[tuple[str, bool]]:
    out = []

    def main_of(gh, commit=None):
        res = land_read.read_main(gh, R, commit)
        return res, "\n".join(land_read.main_lines(res))

    # Both runs on main's head, green.
    gh = FakeGh().add("ci.yml", main_run()).add("ui.yml", main_ui_run())
    res, text = main_of(gh)
    out.append(("read main: both runs on the head commit, green", res["verdict"] == "GREEN"
                and text.splitlines()[0] == f"MAIN\tGREEN\t{SHA_B}\t0"))
    out.append(("read main: every leg is printed by name with its conclusion",
                all(re.search(rf"^    success +{re.escape(n)}$", text, re.M) for n in MAIN_LEGS + UI_BUILDS)))

    # Main skipped its legs because the pull request's runs proved its tree. The runs
    # named are read, and the account says which they were.
    def proven(files=(), ci=None, ui=None, main=None, **cmp):
        gh = FakeGh().add("ci.yml", main or skipped_run(land_checks.SAME_TREE, 500))
        gh.add("ui.yml", skipped_run(land_checks.SAME_TREE, 501, run=7001, wf=UI))
        gh.proofs = [ci or proof_run(500), ui or proof_run(501, wf=UI)]
        gh.compare[f"{SHA_A}...{SHA_B}"] = {"status": "ahead", "ahead_by": 1,
                                            "files": [{"filename": f} for f in files], **cmp}
        res, text = main_of(gh)
        out.append(("read main, proven: only reads", only_reads(gh.calls)))
        return res["verdict"], text

    verdict, text = proven()
    out.append(("read main: legs skipped, the runs named hold: green, and both are named", verdict == "GREEN"
                and f"note: run 500 on {SHA_A[:9]} proved the same tree" in text
                and f"note: run 501 on {SHA_A[:9]} proved the same tree" in text))
    verdict, text = proven(CODE)
    out.append(("read main: the run named has another tree: red, and it says so", verdict == "RED"
                and "names run 500 as the proof, which does not hold: its commit does not have main's tree" in text
                and "proved the same tree" not in text))
    out.append(("read main: the run named stands on another line of history", proven(status="diverged")[0] == "RED"))
    verdict, text = proven(ci=proof_run(500, heavy=False))
    out.append(("read main: the run named lacks the heavy macOS legs", verdict == "RED"
                and f"it has no green {HEAVY[0]!r}" in text))
    old = proof_run(500, **{PD_LEG: "skipped"})
    verdict, text = proven(ci=old, main=skipped_run(land_checks.SAME_TREE, 500, **{PD_LEG: "success"}))
    out.append(("read main: the run named is from before pull requests had the Pd leg, and main built it",
                verdict == "GREEN" and re.search(rf"^    success +{re.escape(PD_LEG)}$", text, re.M) is not None))
    verdict, text = proven(ci=old)
    out.append(("read main: the run named lacks the Pd leg and main skipped it too: red, and it says so",
                verdict == "RED" and f"does not hold: {PD_LEG!r} is green neither there nor here" in text))
    out.append(("read main: the Pd leg failed in the run named", proven(
        ci=proof_run(500, conclusion="failure", **{PD_LEG: "failure"}))[0] == "RED"))
    out.append(("read main: the run named by Step 7 UI is red",
                proven(ui=proof_run(501, wf=UI, conclusion="failure", **{GUI[0]: "failure"}))[0] == "RED"))
    gh = FakeGh().add("ci.yml", skipped_run(land_checks.SAME_TREE, 500)).add("ui.yml", main_ui_run())
    try:
        main_of(gh)
        unread = False
    except land_read.GhError:
        unread = True
    out.append(("read main: the run named cannot be read: no answer, never green", unread))

    # The newest run is green but belongs to the commit before: by SHA, never by "newest".
    gh = FakeGh().add("ci.yml", main_run(sha=SHA_A)).add("ui.yml", main_ui_run(sha=SHA_A))
    gh.compare[f"{SHA_A}...{SHA_B}"] = {"status": "ahead", "ahead_by": 2,
                                        "files": [{"filename": "adi_daw/src/a.cpp"}]}
    res, text = main_of(gh)
    out.append(("read main: a green run on an older commit is not the head's run",
                res["verdict"] == "MISSING" and "is owed one: adi_daw/src/a.cpp" in text))

    # The head changed only files neither workflow watches: the older run stands for it.
    gh.compare[f"{SHA_A}...{SHA_B}"] = {"status": "ahead", "ahead_by": 1,
                                        "files": [{"filename": "adi_daw/collab/win.md"}]}
    res, text = main_of(gh)
    out.append(("read main: a head that changed only unwatched files is stood for by the run before",
                res["verdict"] == "GREEN" and "stands for it" in text))
    gh.compare[f"{SHA_A}...{SHA_B}"] = {"status": "ahead", "ahead_by": 1, "files": [
        {"filename": "adi_daw/collab/notes.md", "previous_filename": "adi_daw/docs/notes.md"}]}
    out.append(("read main: a file renamed out of a watched folder still owes a run",
                main_of(gh)[0]["verdict"] == "MISSING"))
    gh.compare[f"{SHA_A}...{SHA_B}"] = {"status": "ahead", "ahead_by": 9, "files": [
        {"filename": f"adi_daw/collab/{i}.md"} for i in range(land_checks.COMPARE_FILES_MAX)]}
    out.append(("read main: a comparison too long to list owes a run",
                main_of(gh)[0]["verdict"] == "MISSING"))
    gh.compare[f"{SHA_A}...{SHA_B}"] = {"status": "diverged", "files": []}
    out.append(("read main: a run on another line of history is not the head's",
                main_of(gh)[0]["verdict"] == "MISSING"))
    out.append(("read main: no push run at all", main_of(FakeGh())[0]["verdict"] == "MISSING"))

    # Still running, then red while running, then red with what is new.
    gh = FakeGh().add("ci.yml", main_run(status="in_progress", conclusion="", drop=("gate",),
                                         **{HEAVY[0]: None, HEAVY[1]: None}))
    gh.add("ui.yml", main_ui_run())
    res, text = main_of(gh)
    out.append(("read main: nothing red and two legs running is WAIT",
                text.splitlines()[0] == f"MAIN\tWAIT\t{SHA_B}\t2"
                and re.search(rf"^    IN_PROGRESS +{re.escape(HEAVY[0])}$", text, re.M) is not None))

    now = main_run(conclusion="failure", gate="failure", **{HEAVY[0]: "failure", LEGS[17]: "failure"})
    before = main_run(run=6000, sha=SHA_A, conclusion="failure", gate="failure",
                      **{HEAVY[0]: "failure", HEAVY[1]: "failure"})
    cancelled_whole = main_run(run=6500, sha=SHA_C, conclusion="cancelled")
    gh = FakeGh().add("ci.yml", now).add("ci.yml", cancelled_whole).add("ci.yml", before)
    gh.add("ui.yml", main_ui_run())
    gh.job_of(now, HEAVY[0], LOG_ONE, steps=["adi_tests"])
    gh.job_of(now, LEGS[17], "", annotations=[LOST])
    res, text = main_of(gh)
    out.append(("read main: red is said with every leg that is not green, by name",
                res["verdict"] == "RED"
                and f"NOT GREEN (3): {LEGS[17]} (failure); {HEAVY[0]} (failure); gate (failure)" in text
                and re.search(rf"^    FAILURE +{re.escape(HEAVY[0])}$", text, re.M) is not None))
    out.append(("read main: the legs newly red since the run before are named apart (row 31)",
                f"NEW since run 6000 on {SHA_A[:9]}: {LEGS[17]}" in text
                and f"red there too: {HEAVY[0]}" in text
                and f"red there, green here: {HEAVY[1]}" in text))
    out.append(("read main: a red leg's failing test and a lost runner are read from the job",
                "failing test: adi_warp_playback_tests (Failed)" in text
                and "FAIL a reopened project reuses the complete prepared warp" in text
                and 'runner fault: "lost communication with the server"' in text))
    out.append(("read main: one red workflow makes main red though the other is green",
                [w["verdict"] for w in res["workflows"]] == ["RED", "GREEN"]))
    # A run before that built nothing itself is judged with the run IT names, the Pd leg included.
    rested = skipped_run(land_checks.SAME_TREE, 500, run=6000, sha=SHA_A)
    gh2 = FakeGh().add("ci.yml", now).add("ci.yml", rested).add("ui.yml", main_ui_run())
    gh2.proofs, gh2.compare[f"{SHA_C}...{SHA_A}"] = [proof_run(500, sha=SHA_C)], {"status": "ahead", "files": []}
    out.append(("read main: the run before built nothing and rested on another: green, so every red leg is new",
                f"run 6000 on {SHA_A[:9]}, was green: every red leg is new" in main_of(gh2)[1]))
    going = main_run(status="in_progress", conclusion="", drop=("gate", LEGS[16]),
                     **{LEGS[17]: "failure", HEAVY[1]: None})
    earlier = main_run(run=6000, sha=SHA_A, conclusion="failure", gate="failure",
                       **{HEAVY[0]: "failure", HEAVY[1]: "failure", LEGS[16]: "failure"})
    gh2 = FakeGh().add("ci.yml", going).add("ci.yml", earlier).add("ui.yml", main_ui_run())
    gh2.job_of(going, LEGS[17], LOG_ONE)
    said = main_of(gh2)[1]
    out.append(("read main: a leg red before and still running, or absent, is not called green",
                f"red there, green here: {HEAVY[0]}" in said
                and f"red there, still running here: {HEAVY[1]}" in said
                and f"red there, absent here: {LEGS[16]}" in said))

    # After a merge: the merge commit's run was replaced by a newer push while it waited.
    replaced = dispatched([], "completed", "cancelled", 7000, SHA_B)
    gh = FakeGh(head=SHA_C).add("ci.yml", main_run(run=7100, sha=SHA_C)).add("ci.yml", replaced)
    gh.add("ui.yml", main_ui_run(run=7101, sha=SHA_C)).add("ui.yml", main_ui_run(sha=SHA_B))
    gh.compare[f"{SHA_B}...{SHA_C}"] = {"status": "ahead", "ahead_by": 1, "files": []}
    res, text = main_of(gh, SHA_B)
    out.append(("read main: a merge's run replaced by a newer push is read on main's head",
                res["verdict"] == "GREEN" and "replaced by a newer push" in text
                and "run 7100" in text))
    # The same run, cancelled, with main still on that commit: nothing stands for it.
    gh = FakeGh(head=SHA_B).add("ci.yml", replaced).add("ui.yml", main_ui_run())
    out.append(("read main: a cancelled run on main's own head is red, not waited for",
                main_of(gh, SHA_B)[0]["verdict"] == "RED"))
    # A cancelled run whose legs had run was cancelled by hand: red, and not followed.
    half = main_run(conclusion="cancelled", gate="cancelled", **{HEAVY[0]: "cancelled"})
    gh = FakeGh(head=SHA_C).add("ci.yml", main_run(run=7100, sha=SHA_C)).add("ci.yml", half)
    gh.add("ui.yml", main_ui_run(sha=SHA_B))
    gh.compare[f"{SHA_B}...{SHA_C}"] = {"status": "ahead", "ahead_by": 1, "files": []}
    gh.job_of(half, HEAVY[0], "", annotations=["The run was canceled by the lead."])
    res, text = main_of(gh, SHA_B)
    out.append(("read main: a run cancelled after its legs ran is red on its own commit",
                res["workflows"][0]["verdict"] == "RED" and "run 7000" in text))
    out.append(("land_read.py main made only reads", only_reads(gh.calls)))

    # why
    run = main_run(run=8000, conclusion="failure", gate="failure",
                   **{LEGS[15]: "failure", HEAVY[1]: "failure"})
    gh = FakeGh()
    u_test = gh.job_of(run, HEAVY[1], LOG_TWO_LISTS, steps=["adi_tests"])
    u_lost = gh.job_of(run, LEGS[15], "", annotations=[LOST])
    lines, faults = land_read.why(gh, R, "#857", [u_lost], "2026-11-30")
    out.append(("why: one job, its runner lost: a runner fault, and its run to rerun",
                faults and lines[0] == "WHY\t1\t8000"))
    out.append(("why: the row for RERUNS.md names the date, the pull request, the run and the leg",
                lines[-1] == f"ROW\t| 2026-11-30 | #857 | 8000 | {LEGS[15]} | none (runner fault: "
                             f"lost communication with the server) | WHAT WAS DONE |"))
    lines, faults = land_read.why(gh, R, "#857", [u_lost, u_test], "2026-11-30")
    text = "\n".join(lines)
    out.append(("why: a failing test beside a runner fault is not rerun by the tool",
                not faults and lines[0] == "WHY\t0\t8000"))
    out.append(("why: the failing tests are named, with the step and what each printed",
                "step: adi_tests" in text and "failing test: adi_history_tests (Timeout)" in text
                and "FAIL SC-313: the hidden editor starts unowned" in text))
    out.append(("why: the row names every failing test of the leg",
                f"| {HEAVY[1]} | adi_history_tests, adi_ui_shell_tests, adi_new_tests | WHAT WAS DONE |" in text))
    u_none = gh.job_of(run, LEGS[0], LOG_COMPILE)
    lines, faults = land_read.why(gh, R, "main", [u_none], "2026-11-30")
    out.append(("why: a failure with no test named says so, and is not a runner fault",
                not faults and "no failing test could be read" in "\n".join(lines)
                and "| none read |" in lines[-1]))
    lines, faults = land_read.why(gh, R, "#1", ["https://github.com/arieladi/Adi/actions/runs/900"],
                                  "2026-11-30")
    out.append(("why: a run that ended with no job is not a runner fault",
                not faults and lines[0] == "WHY\t0\t900"))
    out.append(("why: no job given is not a runner fault", land_read.why(gh, R, "#1", [], "x")[0][0] == "WHY\t0\t"))
    out.append(("land_read.py why made only reads", only_reads(gh.calls)))

    # Through its command line, as land_top.sh calls it.
    gh = FakeGh().add("ci.yml", main_run()).add("ui.yml", main_ui_run())
    with contextlib.redirect_stdout(io.StringIO()) as said, contextlib.redirect_stderr(io.StringIO()):
        rc_ok = land_read.main(["main", "--repo", R], gh=gh)
        rc_bad = land_read.main(["main", "--repo", R], gh=lambda a: (1, ""))
    out.append(("land_read.py main exits 0 on an answer and 2 when GitHub cannot be read",
                rc_ok == 0 and rc_bad == 2 and said.getvalue().startswith(f"MAIN\tGREEN\t{SHA_B}\t0\n")))
    return out


# ---------------------------------------------------------------------------

def main() -> int:
    land_checks.utf8_stdout()
    fails = ran = 0
    for label, good in [*workflow_names(), *path_checks(), *log_checks(), *proof_checks()]:
        ran += 1
        fails += not good
        print(f"  {'ok  ' if good else 'FAIL'}  {label}")
    for label, rollup, want, *kw in [*cases(), *stack_cases(), *heavy_cases(), *pd_cases(), *missing_ui_cases()]:
        kwargs = dict(kw[0]) if kw else {}
        # The sample rollups say nothing about files; the cases that are about
        # them pass their own. The rest change code, as most pull requests do.
        if "files" not in kwargs and label not in NO_FILES:
            kwargs["files"] = CODE
        try:
            got = land_checks.decide(rollup, **kwargs)[0]
        except TypeError as e:  # a decide() that takes no base, dispatched run or files
            got = f"error: {e}"
        mark = "ok  " if got == want else "FAIL"
        ran += 1
        fails += got != want
        print(f"  {mark}  {label}: {got}" + ("" if got == want else f" (wanted {want})"))
    for label, state, want, red in main_state_cases():
        got = state["verdict"]
        good = got == want and [n for _, n, _ in state["red"]] == red \
            and (want != "RED" or bool(state["red"] or state["problems"]))
        ran += 1
        fails += not good
        print(f"  {'ok  ' if good else 'FAIL'}  {label}: {got}"
              + ("" if good else f" (wanted {want}, red {red}; got red {state['red']}, {state['problems']})"))
    for label, good in read_checks():
        ran += 1
        fails += not good
        print(f"  {'ok  ' if good else 'FAIL'}  {label}")

    # And through stdin, exactly as land_top.sh calls it: the pull request's
    # JSON, then (a stack top's) dispatched Step 7 UI run, if there is one.
    files = {"files": [{"path": p} for p in CODE], "changedFiles": len(CODE)}
    pr_into_main = json.dumps({"statusCheckRollup": full_run(), "headRefOid": HEAD, **files})
    pr_stack_top = json.dumps({"statusCheckRollup": full_run(ui=False),
                               "baseRefName": STACK, "headRefOid": HEAD, **files}, indent=1)
    pr_no_label = json.dumps({"statusCheckRollup": full_run(heavy=False), "headRefOid": HEAD, **files})
    pr_cut_short = json.dumps({"statusCheckRollup": full_run(ui=False), "headRefOid": HEAD,
                               "files": [{"path": ".github/workflows/ci.yml"}], "changedFiles": 143})
    run_green = json.dumps(dispatched([ui_job(UI_PLAN)] + [ui_job(n) for n in UI_BUILDS]), indent=1)
    for label, stdin, want, legs, missing in [
            ("into main", pr_into_main, "LAND", 28, 0),
            ("stack top, Step 7 UI never ran", pr_stack_top, "UI", 23, 0),
            ("stack top, then its dispatched run", pr_stack_top + "\n" + run_green + "\n", "LAND", 28, 0),
            ("no full-ci label", pr_no_label, "HEAVY", 25, 2),
            ("no Step 7 UI run and a file list cut short", pr_cut_short, "UI", 23, 0)]:
        out = subprocess.run([sys.executable, "-I", str(HERE / "land_checks.py")],
                             input=stdin.encode("utf-8"), capture_output=True)
        lines = out.stdout.decode("utf-8").replace("\r", "").rstrip("\n").split("\n")
        fields = lines[0].split("\t")
        rest = [l.split("\t") for l in lines[1:]]
        good = (out.returncode == 0 and len(fields) == 7 and fields[0] == want
                and fields[5] == "SUCCESS" and rest[:1] == [["HEAD", HEAD]]
                and sum(1 for r in rest if r[0] == "LEG" and len(r) == 5) == legs
                and [r[1] for r in rest if r[0] == "MISSING"] == HEAVY[:missing]
                and all(r[0] in ("HEAD", "LEG", "MISSING") for r in rest))
        ran += 1
        if not good:
            print(f"  FAIL  stdin round trip, {label}: rc={out.returncode} {fields!r} "
                  f"{out.stderr.decode('utf-8', 'replace').strip()} (wanted {want}, {legs} legs)")
            fails += 1
        else:
            print(f"  ok    stdin round trip, {label}: seven tab-separated fields, {want} first, "
                  f"then the head and {legs} legs")
    bad = subprocess.run([sys.executable, "-I", str(HERE / "land_checks.py")],
                         input="", capture_output=True, text=True)
    ran += 1
    if bad.returncode == 0:
        print("  FAIL  empty input (gh failed) must exit non-zero so land_top.sh retries")
        fails += 1
    else:
        print("  ok    empty input exits non-zero")

    # Counted, so a run that silently checks less than it did is seen.
    if ran < CHECKS_AT_LEAST:
        print(f"  FAIL  only {ran} checks ran; there were {CHECKS_AT_LEAST} on 2 January")
        fails += 1
    print(f"\n{'FAILED' if fails else 'PASS'} -- {ran} checks, {fails} problem(s)")
    return 1 if fails else 0


CHECKS_AT_LEAST = 305
# Cases whose point is that the file list is NOT known.
NO_FILES = {
    "into main, no Step 7 UI run, files unknown: build it",
    "no check, files unknown",
    "stack top, Step 7 UI never ran: dispatch it",
}


if __name__ == "__main__":
    sys.exit(main())
