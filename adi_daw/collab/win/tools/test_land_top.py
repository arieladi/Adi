#!/usr/bin/env python3
"""land_top.sh and merge_stack.sh themselves, run against a stand-in for gh.

    python -I adi_daw/collab/win/tools/test_land_top.py

The real scripts run, under sh (and under dash where there is one, which is
the plainest POSIX shell around). `gh` on their PATH is land_fake_gh.py: it
answers from a file, changes the file as GitHub would change (a merge, a
retarget, a rerun), and logs every call. `sleep` on their PATH returns at
once. So each case says what the scripts DID: which calls, in which order,
what they printed and how they ended. Nothing here touches GitHub.

What it holds the scripts to (the landing rules of 30 November):
  - main is read before anything lands, and a red main stops the landing with
    no call that changes anything; --fixes-main lands, in capitals;
  - a merge is `gh pr merge --match-head-commit <the head whose checks were read>`;
  - after the merge main's own run is waited for, and red there is exit 1;
  - a stack top is merged only after its base reads back as main;
  - a run without the heavy macOS legs is refused, with what to do;
  - a failing test is named and never rerun; a runner fault is rerun once and
    leaves a row for RERUNS.md;
  - a dry run of every case makes no call that changes anything.
"""

from __future__ import annotations

import concurrent.futures
import copy
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import land_checks  # noqa: E402
import land_fake_gh as fake  # noqa: E402
import test_land_checks as t  # noqa: E402

R = "arieladi/Adi"
N = "900"
HEAD, MC = t.HEAD, fake.MERGE_COMMIT
HEAVY, LEGS, PD_LEG = t.HEAVY, t.LEGS, t.PD_LEG
MERGE = ["pr", "merge", N, "--repo", R, "--merge", "--delete-branch=false",
         "--match-head-commit", HEAD]
SCRIPT_TIMEOUT = 600


def after(ci=None, ui=None) -> dict:
    """What a merge puts on main: the push runs on the merge commit."""
    return {"runs": {"ci.yml": ci or t.main_run(run=7500, sha=MC),
                     "ui.yml": ui or t.main_ui_run(run=7501, sha=MC)}}


def state(**over) -> dict:
    """An open, green, labelled pull request into a green main."""
    st = {
        "pr": {"state": "OPEN", "isDraft": False, "baseRefName": "main",
               "headRefName": "win/topic", "headRefOid": HEAD, "mergeable": "MERGEABLE",
               "mergeCommit": None, "statusCheckRollup": t.full_run(),
               "files": [{"path": p} for p in t.CODE], "changedFiles": len(t.CODE)},
        "main": t.SHA_B,
        "runs": {"ci.yml": [t.main_run()], "ui.yml": [t.main_ui_run()]},
        "dispatched": [],
        "on_merge": after(),
        "jobs": {}, "logs": {}, "annotations": {},
    }
    pr = over.pop("pr", {})
    st.update(copy.deepcopy(over))
    st["pr"].update(copy.deepcopy(pr))
    return st


def explain(st: dict, url: str, name: str, log: str = "", annotations=(), steps=()) -> None:
    """Make a job readable to land_read.py why: its record, log and annotations."""
    jid = url.rsplit("/", 1)[1]
    st["jobs"][jid] = {"name": name, "conclusion": "failure",
                       "steps": [{"name": s, "conclusion": "failure"} for s in steps]}
    if log:
        st["logs"][jid] = log
    st["annotations"][jid] = [{"annotation_level": "failure", "message": m} for m in annotations]


def url_of(rollup: list, name: str) -> str:
    return next(c["detailsUrl"] for c in rollup if c["name"] == name)


def job_url(run: dict, name: str) -> str:
    return next(j["url"] for j in run["jobs"] if j["name"] == name)


def files(paths) -> dict:
    return {"files": [{"path": p} for p in paths], "changedFiles": len(paths)}


class Result:
    def __init__(self, rc, out, calls, st):
        self.rc, self.out, self.calls, self.st = rc, out, calls, st
        self.writes = [c for c in calls if fake.is_write(c)]
        self.unknown = [c for c in calls if c[:1] == ["UNKNOWN"]]

    def index(self, *head) -> list[int]:
        return [i for i, c in enumerate(self.calls) if c[:len(head)] == list(head)]


def run(shell: str, script: str, args: list[str], st: dict, work: pathlib.Path) -> Result:
    """Run one script under one shell against one state."""
    d = pathlib.Path(tempfile.mkdtemp(dir=work))
    bin_dir = d / "bin"
    bin_dir.mkdir()
    (d / "state.json").write_text(json.dumps(st), encoding="utf-8")
    (d / "calls.jsonl").write_text("", encoding="utf-8")
    scripts = {
        "gh": '#!/bin/sh\nexec "$LAND_FAKE_PY" -I "$LAND_FAKE_GH" "$@"\n',
        "sleep": "#!/bin/sh\nexit 0\n",
        # Python on Windows starts a program by its full name; land_read.py finds this one.
        "gh.cmd": '@"%LAND_FAKE_PY%" -I "%LAND_FAKE_GH%" %*\r\n',
    }
    for name, body in scripts.items():
        p = bin_dir / name
        p.write_bytes(body.encode("ascii"))
        p.chmod(0o755)
    env = dict(os.environ)
    env.update(PATH=str(bin_dir) + os.pathsep + env.get("PATH", ""),
               LAND_FAKE_PY=sys.executable, LAND_FAKE_GH=str(HERE / "land_fake_gh.py"),
               LAND_FAKE_STATE=str(d / "state.json"), LAND_FAKE_LOG=str(d / "calls.jsonl"))
    p = subprocess.run([shell, (HERE / script).as_posix(), *args], env=env, capture_output=True,
                       timeout=SCRIPT_TIMEOUT)
    out = (p.stdout + p.stderr).decode("utf-8", "replace").replace("\r", "")
    calls = [json.loads(l) for l in (d / "calls.jsonl").read_text(encoding="utf-8").splitlines()]
    return Result(p.returncode, out, calls, json.loads((d / "state.json").read_text(encoding="utf-8")))


# ---------------------------------------------------------------------------
# The cases: name, script, arguments, state, and what must be true afterwards.
# Each is also run once more with --dry-run, which must change nothing.
# ---------------------------------------------------------------------------

def cases():
    # --- main first ---------------------------------------------------------
    going = dict(t.main_run(run=7500, sha=MC, status="in_progress", conclusion="", drop=("gate",),
                            **{HEAVY[0]: None}), _views=2, _then=t.main_run(run=7500, sha=MC))
    yield ("green pull request, green main: lands on the commit read, then waits for main's run",
           "land_top.sh", [N], state(on_merge=after(ci=going)), lambda r: [
               ("exit 0", r.rc == 0),
               ("one call changed anything, the merge of the head whose checks were read",
                r.writes == [MERGE]),
               ("main was read before the merge", r.index("run", "view", "7000")[0] < r.index("pr", "merge")[0]),
               ("main's run on the merge commit was read after it, until it ended",
                len([i for i in r.index("run", "view", "7500") if i > r.index("pr", "merge")[0]]) >= 3),
               ("main is printed leg by leg at the start, at the landing and after the merge",
                r.out.count("    success     gate") == 3 and f"main is GREEN on {MC}" in r.out
                and r.out.count(f"main, read before #{N} lands:") == 2),
               ("the pull request's own checks are printed by name",
                f"    SUCCESS     adi_daw: {HEAVY[0]}" in r.out),
           ], 0)

    red = t.main_run(conclusion="failure", gate="failure", **{HEAVY[0]: "failure"})
    st = state(runs={"ci.yml": [red], "ui.yml": [t.main_ui_run()]})
    explain(st, job_url(red, HEAVY[0]), HEAVY[0], t.LOG_ONE, steps=["adi_tests"])
    yield ("red main: stops at once, every red leg by name, nothing changed",
           "land_top.sh", [N], st, lambda r: [
               ("exit 1", r.rc == 1),
               ("no call changed anything", r.writes == []),
               ("the pull request was not even read", r.index("pr", "view") == []),
               ("the red leg is named, and its failing test",
                f"NOT GREEN (2): {HEAVY[0]} (failure); gate (failure)" in r.out
                and "failing test: adi_warp_playback_tests (Failed)" in r.out),
               ("it says STOP and how the repair lands", "STOP: main is RED" in r.out
                and "--fixes-main" in r.out),
           ], 1)
    yield ("red main and --fixes-main: lands, said in capitals, red legs still printed",
           "land_top.sh", ["--fixes-main", N], copy.deepcopy(st), lambda r: [
               ("exit 0: main's run on the merge is green", r.rc == 0),
               ("merged at the head read", r.writes == [MERGE]),
               ("said in capitals", f"LANDING #{N} ON A RED MAIN, BY THE LEAD'S WORD (--fixes-main)." in r.out),
               ("the red legs are still printed", f"NOT GREEN (2): {HEAVY[0]} (failure)" in r.out),
           ], 0)
    busy = copy.deepcopy(st)
    busy["pr"]["statusCheckRollup"] = t.full_run(gate=None, **{LEGS[12]: None})
    yield ("red main and a pull request whose checks still run: stops, and a dry run says stop, not wait",
           "land_top.sh", [N], busy, lambda r: [
               ("exit 1", r.rc == 1),
               ("no call changed anything", r.writes == []),
               ("the pull request was not even read", r.index("pr", "view") == []),
           ], 1)

    slow = dict(t.main_run(status="in_progress", conclusion="", drop=("gate",), **{HEAVY[1]: None}),
                _views=3, _then=t.main_run())
    yield ("main's own run still going: waits for it, lands when it is green",
           "land_top.sh", [N], state(runs={"ci.yml": [slow], "ui.yml": [t.main_ui_run()]}), lambda r: [
               ("exit 0", r.rc == 0),
               ("main's run was read four times before the merge: three while it ran",
                len([i for i in r.index("run", "view", "7000") if i < r.index("pr", "merge")[0]]) == 4),
               ("merged once", r.writes == [MERGE]),
           ], 3)
    yield ("main's own run still going and --fixes-main: not waited for, said in capitals",
           "land_top.sh", ["--fixes-main", N],
           state(runs={"ci.yml": [slow], "ui.yml": [t.main_ui_run()]}), lambda r: [
               ("exit 0", r.rc == 0),
               ("said in capitals", "MAIN'S OWN RUN IS STILL GOING AND IS NOT WAITED FOR" in r.out),
               ("merged once", r.writes == [MERGE]),
           ], 0)

    older = t.main_run(sha=t.SHA_A)
    st = state(runs={"ci.yml": [older], "ui.yml": [t.main_ui_run()]},
               compare={f"{t.SHA_A}...{t.SHA_B}": {"status": "ahead", "ahead_by": 1,
                                                   "files": [{"filename": "adi_daw/src/a.cpp"}]}})
    yield ("main's head has no run of its own though its change is watched: stops, never lands on the newest green",
           "land_top.sh", [N], st, lambda r: [
               ("exit 1", r.rc == 1),
               ("no call changed anything", r.writes == []),
               ("it says which commit lacks a run, and why one is owed",
                "it is owed one: adi_daw/src/a.cpp" in r.out and "could not be read (MISSING)" in r.out),
           ], 3)

    # --- after the merge ----------------------------------------------------
    bad = t.main_run(run=7500, sha=MC, conclusion="failure", gate="failure", **{LEGS[15]: "failure"})
    st = state(on_merge=after(ci=bad))
    explain(st, job_url(bad, LEGS[15]), LEGS[15], t.LOG_INTERLEAVED, steps=["adi_tests"])
    yield ("merged, and main's own run on the merge is red: exit 1",
           "land_top.sh", [N], st, lambda r: [
               ("exit 1 though it merged", r.rc == 1 and r.st["pr"]["state"] == "MERGED"),
               ("the red leg and its failing test are named",
                f"STOP: main is RED on {MC}" in r.out and f"    FAILURE     {LEGS[15]}" in r.out
                and "failing test: adi_param_live_replay_tests (Failed)" in r.out),
           ], 0)
    gone = t.main_run(run=7500, sha=MC, conclusion="cancelled", gate="failure", **{HEAVY[0]: "cancelled"})
    yield ("merged, and a leg of main's run was cancelled: not green, exit 1",
           "land_top.sh", [N], state(on_merge=after(ci=gone)), lambda r: [
               ("exit 1", r.rc == 1),
               ("the cancelled leg is named", f"    CANCELLED   {HEAVY[0]}" in r.out
                and f"{HEAVY[0]} (cancelled)" in r.out),
           ], 0)
    never = t.main_run(run=7500, sha=MC, drop=(HEAVY[1],))
    yield ("merged, and a heavy leg of main's run never started: not green, exit 1",
           "land_top.sh", [N], state(on_merge=after(ci=never)), lambda r: [
               ("exit 1", r.rc == 1),
               ("it says which leg is owed", f"no green '{HEAVY[1]}'" in r.out),
           ], 0)
    half = dict(t.main_run(run=7500, sha=MC, status="in_progress", conclusion="", drop=("gate",),
                           **{LEGS[12]: "failure", HEAVY[0]: None}),
                _views=2, _then=t.main_run(run=7500, sha=MC, conclusion="failure", gate="failure",
                                           **{LEGS[12]: "failure"}))
    yield ("merged, main red while legs still run: says so, waits for the rest, exit 1",
           "land_top.sh", [N], state(on_merge=after(ci=half)), lambda r: [
               ("exit 1", r.rc == 1),
               ("red is said early, and the whole run is printed at the end",
                "main is RED already" in r.out and f"    success     {HEAVY[0]}" in r.out
                and "    FAILURE     gate" in r.out),
           ], 0)
    bad_ui = t.main_ui_run(run=7501, sha=MC, conclusion="failure", **{t.GUI[0]: "failure"})
    yield ("merged, and main's Step 7 UI run is red: exit 1",
           "land_top.sh", [N], state(on_merge=after(ui=bad_ui)), lambda r: [
               ("exit 1", r.rc == 1),
               ("the shell is named", f"    FAILURE     {t.GUI[0]}" in r.out),
           ], 0)

    same = t.land_checks.SAME_TREE
    proven = after(ci=t.skipped_run(same, 500, run=7500, sha=MC),
                   ui=t.skipped_run(same, 501, run=7501, sha=MC, wf=t.UI))
    proofs = [t.proof_run(500, sha=HEAD), t.proof_run(501, sha=HEAD, wf=t.UI)]
    ahead = {f"{HEAD}...{MC}": {"status": "ahead", "ahead_by": 1, "files": []}}
    yield ("merged, and main skipped its legs because the pull request's run proved the tree: green",
           "land_top.sh", [N], state(on_merge=proven, proofs=proofs, compare=ahead), lambda r: [
               ("exit 0", r.rc == 0 and f"main is GREEN on {MC}" in r.out),
               ("merged at the head read", r.writes == [MERGE]),
               ("the run that proved it is named", "note: run 500 on " in r.out and "proved the same tree" in r.out),
               ("main did not build the Pd leg again", f"    skipped     {PD_LEG}" in r.out),
           ], 0)
    # A pull request's run from before 24 December has no green Pd leg: main owes that one.
    lacks = [t.proof_run(500, sha=HEAD, **{PD_LEG: "skipped"}), proofs[1]]
    built = after(ci=t.skipped_run(same, 500, run=7500, sha=MC, **{PD_LEG: "success"}),
                  ui=proven["runs"]["ui.yml"])
    yield ("merged, the run that proved the tree lacks the Pd leg, and main built it: green",
           "land_top.sh", [N], state(on_merge=built, proofs=lacks, compare=ahead), lambda r: [
               ("exit 0", r.rc == 0 and f"main is GREEN on {MC}" in r.out),
               ("the leg main built is printed", f"    success     {PD_LEG}" in r.out),
           ], 0)
    yield ("merged, the run that proved the tree lacks the Pd leg, and main skipped it too: exit 1",
           "land_top.sh", [N], state(on_merge=proven, proofs=lacks, compare=ahead), lambda r: [
               ("exit 1", r.rc == 1),
               ("it names the leg nobody built", f"{PD_LEG!r} is green neither there nor here" in r.out),
           ], 0)
    yield ("merged, and main skipped its legs for a run that lacks the heavy macOS legs: exit 1",
           "land_top.sh", [N], state(on_merge=proven, proofs=[t.proof_run(500, sha=HEAD, heavy=False), proofs[1]],
                                     compare=ahead), lambda r: [
               ("exit 1", r.rc == 1),
               ("it says why the proof does not hold", "names run 500 as the proof, which does not hold" in r.out),
           ], 0)

    # --- the pull request's own checks ---------------------------------------
    yield ("no heavy macOS legs on a run that built code: refused, with what to do",
           "land_top.sh", [N], state(pr={"statusCheckRollup": t.full_run(heavy=False)}), lambda r: [
               ("exit 1", r.rc == 1),
               ("no call changed anything", r.writes == []),
               ("both legs are named", all(f"    {n}\n" in r.out for n in HEAVY)),
               ("it says what to do", "the label full-ci" in r.out
                and "push an empty commit to win/topic" in r.out),
           ], 1)

    rollup = t.full_run(gate="FAILURE", **{PD_LEG: "FAILURE"})
    st = state(pr={"statusCheckRollup": rollup})
    explain(st, url_of(rollup, PD_LEG), PD_LEG, t.LOG_ONE, steps=["Every suite, at 64"])
    yield ("the Pd leg failed in the pull request's own run: stops before the merge, and names the test",
           "land_top.sh", [N], st, lambda r: [
               ("exit 1", r.rc == 1), ("no call changed anything", r.writes == []),
               ("the leg and its failing test are named", f"failure: {PD_LEG}" in r.out
                and "failing test: adi_warp_playback_tests (Failed)" in r.out),
           ], 1)

    yield ("a fork's pull request that changes C++, its gate green: refused, no leg built it",
           "land_top.sh", [N], state(pr={"statusCheckRollup": t.fork_run()}), lambda r: [
               ("exit 1", r.rc == 1),
               ("no call changed anything", r.writes == []),
               ("it says that the label does not help here", "comes from a fork" in r.out),
           ], 1)

    yield ("a fork's pull request of documents alone: refused, not even the validators ran",
           "land_top.sh", [N], state(pr={"statusCheckRollup": t.fork_run(), **files(t.DOCS)}), lambda r: [
               ("exit 1", r.rc == 1),
               ("no call changed anything", r.writes == []),
               ("it says that the label does not help here", "comes from a fork" in r.out),
           ], 1)

    rollup = t.full_run(gate="FAILURE", **{LEGS[12]: "FAILURE"})
    st = state(pr={"statusCheckRollup": rollup})
    explain(st, url_of(rollup, LEGS[12]), LEGS[12], t.LOG_ONE, steps=["adi_tests"])
    yield ("a failing test: stops, names it, prints the row; never reruns",
           "land_top.sh", [N], st, lambda r: [
               ("exit 1", r.rc == 1),
               ("no call changed anything: a failing test is not rerun", r.writes == []),
               ("the test and what it printed are named",
                "failing test: adi_warp_playback_tests (Failed)" in r.out
                and "FAIL a reopened project reuses the complete prepared warp" in r.out),
               ("the row for RERUNS.md is printed, its last cell for the lead",
                f"| #{N} | 500 | {LEGS[12]} | adi_warp_playback_tests | WHAT WAS DONE |" in r.out),
           ], 1)

    rollup = t.full_run(gate="FAILURE", **{LEGS[15]: "FAILURE"})
    st = state(pr={"statusCheckRollup": rollup}, on_rerun=t.full_run())
    explain(st, url_of(rollup, LEGS[15]), LEGS[15], "", annotations=[t.LOST])
    yield ("a runner fault: rerun once, a row for RERUNS.md, then lands",
           "land_top.sh", [N], st, lambda r: [
               ("exit 0", r.rc == 0),
               ("the run was rerun once, then the merge",
                r.writes == [["run", "rerun", "500", "--repo", R, "--failed"], MERGE]),
               ("the row says what was done",
                f"| #{N} | 500 | {LEGS[15]} | none (runner fault: lost communication with the server) "
                f"| land_top.sh reran the failed jobs once (runner fault) |" in r.out),
           ], 3)
    st = copy.deepcopy(st)
    del st["on_rerun"]
    yield ("a runner fault twice: the second time it stops",
           "land_top.sh", [N], st, lambda r: [
               ("exit 1", r.rc == 1),
               ("rerun once and no more, nothing merged",
                r.writes == [["run", "rerun", "500", "--repo", R, "--failed"]]),
           ], 3)

    rollup = t.full_run(gate="FAILURE", **{t.GUI[1]: "CANCELLED"})
    st = state(pr={"statusCheckRollup": rollup})
    explain(st, url_of(rollup, t.GUI[1]), t.GUI[1], "", annotations=["The operation was canceled."])
    yield ("a cancelled check: rerun once with its row, then stop on the second",
           "land_top.sh", [N], st, lambda r: [
               ("exit 1", r.rc == 1),
               ("rerun once, nothing merged", r.writes == [["run", "rerun", "600", "--repo", R, "--failed"]]),
               ("the row is printed", f"| #{N} | 600 | {t.GUI[1]} | none (runner fault: The operation was "
                                      f"canceled) | land_top.sh reran the cancelled jobs once |" in r.out),
           ], 3)

    yield ("a draft: marked ready first, then landed",
           "land_top.sh", [N], state(pr={"isDraft": True}), lambda r: [
               ("exit 0", r.rc == 0),
               ("ready, then the merge", r.writes == [["pr", "ready", N, "--repo", R], MERGE]),
           ], 3)

    green_ui = t.dispatched([t.ui_job(t.UI_PLAN, run=9100)] + [t.ui_job(n, run=9100) for n in t.GUI],
                            run=9100, sha=HEAD)
    yield ("no Step 7 UI run though a watched file changed: dispatched, waited for, landed",
           "land_top.sh", [N], state(pr={"statusCheckRollup": t.full_run(ui=False)}, on_dispatch=green_ui),
           lambda r: [
               ("exit 0", r.rc == 0),
               ("dispatched on the head branch, then the merge",
                r.writes == [["workflow", "run", "ui.yml", "--repo", R, "--ref", "win/topic"], MERGE]),
           ], 3)
    yield ("no Step 7 UI run and only ci.yml changed: the paths filter explains it, lands",
           "land_top.sh", [N],
           state(pr=dict(statusCheckRollup=t.full_run(ui=False), **files([".github/workflows/ci.yml"]))),
           lambda r: [("exit 0", r.rc == 0), ("merged, nothing dispatched", r.writes == [MERGE])], 0)

    st = state(pr=dict(statusCheckRollup=[], **files(t.COLLAB)), on_merge={"runs": {}},
               compare={f"{t.SHA_B}...{MC}": {"status": "ahead", "ahead_by": 1,
                                              "files": [{"filename": t.COLLAB[0]}]}})
    yield ("only files no workflow watches: lands on the second poll, said in capitals",
           "land_top.sh", [N], st, lambda r: [
               ("exit 0: main's last run stands for the merge", r.rc == 0 and "stands for it" in r.out),
               ("said in capitals", f"#{N} LANDS WITH NO BUILD AND NO TEST" in r.out),
               ("its checks were read twice before the merge",
                len([i for i in r.index("pr", "view", N, "--repo", R, "--json",
                                        "statusCheckRollup,baseRefName,headRefOid,files,changedFiles")
                     if i < r.index("pr", "merge")[0]]) == 2),
           ], 0)
    yield ("no check at all and a watched file: never lands, stops after ten polls",
           "land_top.sh", [N], state(pr={"statusCheckRollup": []}), lambda r: [
               ("exit 1", r.rc == 1), ("no call changed anything", r.writes == []),
               ("it says so", "has had no check at all for 10 polls" in r.out),
           ], 3)

    ui_only = [c for c in t.full_run() if c["workflowName"] == t.UI]
    yield ("only ui.yml changed, so Step 7 UI passed and no gate will come: stops after ten polls",
           "land_top.sh", [N],
           state(pr=dict(statusCheckRollup=ui_only, **files([".github/workflows/ui.yml"]))), lambda r: [
               ("exit 1", r.rc == 1), ("no call changed anything", r.writes == []),
               ("its checks were read ten times and no more",
                len(r.index("pr", "view", N, "--repo", R, "--json",
                            "statusCheckRollup,baseRefName,headRefOid,files,changedFiles")) == 10),
               ("it says why, and names the checks it has",
                "its 4 checks have all ended and do not decide it (WAIT, gate none), 10 polls in a row" in r.out
                and f"    SUCCESS     {t.UI}: {t.GUI[0]}" in r.out),
           ], 3)
    running = t.full_run(gate=None, **{LEGS[12]: None})
    yield ("a check still running: waited for, however many polls it takes",
           "land_top.sh", [N], state(pr={"statusCheckRollup": running}, polls_then=[14, t.full_run()]),
           lambda r: [
               ("exit 0", r.rc == 0), ("merged once, after the wait", r.writes == [MERGE]),
               ("its checks were read fifteen times before the merge",
                len([i for i in r.index("pr", "view", N, "--repo", R, "--json",
                                        "statusCheckRollup,baseRefName,headRefOid,files,changedFiles")
                     if i < r.index("pr", "merge")[0]]) == 15),
           ], 3)

    # --- a stack top ---------------------------------------------------------
    top = {"baseRefName": t.STACK}
    yield ("stack top: retargeted, its base read back as main, then merged into main",
           "land_top.sh", [N], state(pr=top), lambda r: [
               ("exit 0", r.rc == 0),
               ("retarget, then the merge", r.writes == [["pr", "edit", N, "--repo", R, "--base", "main"], MERGE]),
               ("the base was read back between the two",
                any(r.index("pr", "edit")[0] < i < r.index("pr", "merge")[0]
                    for i in r.index("pr", "view", N, "--repo", R, "--json", "baseRefName"))),
               ("it landed in main", r.st.get("merged_into") == "main"),
               ("it says what the checks ran against", f"its checks ran while the base was {t.STACK}" in r.out),
           ], 0)
    yield ("stack top whose retarget does not happen: stops, nothing merged",
           "land_top.sh", [N], state(pr=top, on_retarget=False), lambda r: [
               ("exit 1", r.rc == 1),
               ("the retarget was tried and nothing else", r.writes == [["pr", "edit", N, "--repo", R, "--base", "main"]]),
               ("still open", r.st["pr"]["state"] == "OPEN"),
               ("it says why", "the retarget to main did not happen" in r.out and f"STOP: {N} did not merge (OPEN)" in r.out),
           ], 0)
    yield ("stack top with no Step 7 UI run of its own: dispatched before anything lands",
           "land_top.sh", [N],
           state(pr=dict(top, statusCheckRollup=t.full_run(ui=False), **files(t.COLLAB)), on_dispatch=green_ui),
           lambda r: [("exit 0", r.rc == 0),
                      ("dispatch, retarget, merge",
                       [c[:2] for c in r.writes] == [["workflow", "run"], ["pr", "edit"], ["pr", "merge"]])], 3)

    # --- the exact commit ----------------------------------------------------
    yield ("the head moved after its checks were read: GitHub refuses the merge, nothing lands",
           "land_top.sh", [N], state(on_merge={"head_moved": True}), lambda r: [
               ("exit 1", r.rc == 1),
               ("the merge was asked for the head that was read, and refused", r.writes == [MERGE]),
               ("still open", r.st["pr"]["state"] == "OPEN" and f"STOP: {N} did not merge (OPEN)" in r.out),
           ], 0)
    yield ("merge_stack.sh without --sha: refuses, and makes no call at all",
           "merge_stack.sh", [N], state(), lambda r: [
               ("exit 1", r.rc == 1), ("no call to gh", r.calls == []),
               ("it says how to land", "land_top.sh N" in r.out and "--checks-not-read" in r.out),
           ], None)
    yield ("merge_stack.sh --sha of another commit: stops, nothing merged",
           "merge_stack.sh", ["--sha", "6" * 40, N], state(), lambda r: [
               ("exit 1", r.rc == 1), ("no call changed anything", r.writes == []),
               ("it names both commits", f"read on {'6' * 40}, and its head is now {HEAD}" in r.out),
           ], None)
    yield ("merge_stack.sh --sha with two pull requests, or a short id: refused before any call",
           "merge_stack.sh", ["--sha", HEAD, N, "901"], state(), lambda r: [
               ("exit 2", r.rc == 2), ("no call to gh", r.calls == [])], None)
    yield ("merge_stack.sh --sha abc: refused before any call",
           "merge_stack.sh", ["--sha", "abc", N], state(), lambda r: [
               ("exit 2", r.rc == 2), ("no call to gh", r.calls == [])], None)
    yield ("merge_stack.sh --checks-not-read: the lead's override, in capitals, still pinned to a commit",
           "merge_stack.sh", ["--checks-not-read", N], state(), lambda r: [
               ("exit 0", r.rc == 0), ("merged at the head it read", r.writes == [MERGE]),
               ("said in capitals", f"MERGING #{N} AT {HEAD} WITH NO CHECK READ, BY THE LEAD'S WORD" in r.out),
           ], None)
    yield ("merge_stack.sh --dry-run --checks-not-read on a stack top: says what it would do, changes nothing",
           "merge_stack.sh", ["--dry-run", "--checks-not-read", N], state(pr=top), lambda r: [
               ("exit 0", r.rc == 0), ("no call changed anything", r.writes == []),
               ("it says the retarget and the merge it would make",
                f"would retarget {N} from {t.STACK} to main" in r.out
                and f"--match-head-commit {HEAD}" in r.out),
           ], None)
    clash = {"mergeable": "CONFLICTING"}
    yield ("merge_stack.sh on a pull request that conflicts with main: stops, and its dry run says stop",
           "merge_stack.sh", ["--sha", HEAD, N], state(pr=clash), lambda r: [
               ("exit 1", r.rc == 1), ("no call changed anything", r.writes == []),
               ("it says why", f"STOP: {N} is CONFLICTING" in r.out),
           ], 1)
    yield ("green checks on a pull request that conflicts with main: nothing merges, and a dry run "
           "does not answer 'would land'",
           "land_top.sh", [N], state(pr=clash), lambda r: [
               ("exit 1", r.rc == 1), ("no call changed anything", r.writes == []),
               ("it says why", f"STOP: {N} is CONFLICTING" in r.out
                and f"STOP: {N} did not merge (OPEN)" in r.out),
           ], 1)
    yield ("a stack top that reads CONFLICTING against the branch below: a dry run cannot tell, and "
           "does not say stop",
           "merge_stack.sh", ["--dry-run", "--sha", HEAD, N], state(pr=dict(top, **clash)), lambda r: [
               ("exit 0", r.rc == 0), ("no call changed anything", r.writes == []),
               ("it says what it read, and the retarget it would make",
                f"reads CONFLICTING against its base {t.STACK}" in r.out
                and f"would retarget {N} from {t.STACK} to main" in r.out),
           ], None)

    # --- already merged, and usage -------------------------------------------
    merged = state(pr={"state": "MERGED", "mergeCommit": {"oid": t.SHA_B},
                       "statusCheckRollup": t.full_run() + t.draft_run(run=800, ui_run=801)})
    yield ("already merged: reads main's run on its merge commit once, changes nothing",
           "land_top.sh", [N], merged, lambda r: [
               ("exit 0: that run is green", r.rc == 0 and f"main is GREEN on {t.SHA_B}" in r.out),
               ("no call changed anything", r.writes == []),
           ], 0)
    yield ("a closed pull request: stops", "land_top.sh", [N], state(pr={"state": "CLOSED"}), lambda r: [
        ("exit 1", r.rc == 1), ("no call changed anything", r.writes == [])], 1)
    no_pr = state()
    no_pr["pr"] = None
    yield ("a number that is no pull request: each failed read is said, and the tenth stops",
           "land_top.sh", [N], no_pr, lambda r: [
               ("exit 1", r.rc == 1), ("no call changed anything", r.writes == []),
               ("it was asked for ten times and no more, and said each time",
                len(r.index("pr", "view")) == 10 and r.out.count("GitHub could not be read") == 10),
               ("it says STOP and what to look at",
                f"STOP: #{N} could not be read from GitHub 10 times in a row" in r.out),
           ], 1)
    yield ("no number: usage, no call", "land_top.sh", ["--dry-run"], state(), lambda r: [
        ("exit 2", r.rc == 2), ("no call to gh", r.calls == [])], None)
    yield ("an unknown flag: usage, no call", "land_top.sh", ["--force", N], state(), lambda r: [
        ("exit 2", r.rc == 2), ("no call to gh", r.calls == [])], None)


def one(shell: str, case, work: pathlib.Path) -> list[tuple[str, bool, str]]:
    name, script, args, st, checks, dry_rc = case
    tag = pathlib.Path(shell).stem
    out = []
    r = run(shell, script, args, copy.deepcopy(st), work)
    results = [("no call the stand-in does not know", r.unknown == [])] + checks(r)
    for label, good in results:
        out.append((f"{tag}: {name}: {label}", bool(good), "" if good else
                    f"rc={r.rc} writes={r.writes} unknown={r.unknown}\n{r.out}"))
    if dry_rc is not None:
        d = run(shell, script, ["--dry-run", *args], copy.deepcopy(st), work)
        good = d.writes == [] and d.unknown == [] and d.rc == dry_rc
        out.append((f"{tag}: {name}: a dry run changes nothing and exits {dry_rc}", good,
                    "" if good else f"rc={d.rc} writes={d.writes} unknown={d.unknown}\n{d.out}"))
    return out


def main() -> int:
    land_checks.utf8_stdout()
    # Every shell there is, or the ones named on the command line (all must exist).
    names = sys.argv[1:] or ["sh", "dash"]
    shells = [s for s in map(shutil.which, names) if s]
    if not shutil.which("sh") or (sys.argv[1:] and len(shells) != len(names)):
        print(f"FAILED -- no {' or no '.join(names)} on PATH: run this from Git Bash on Windows, "
              f"or any shell elsewhere")
        return 1
    all_cases = list(cases())
    fails = ran = 0
    with tempfile.TemporaryDirectory() as work:
        jobs = [(s, c) for s in shells for c in all_cases]
        # The scripts mostly wait for the stand-in to start; more workers than cores is fine.
        with concurrent.futures.ThreadPoolExecutor(max_workers=2 * (os.cpu_count() or 4)) as pool:
            for results in pool.map(lambda sc: one(sc[0], sc[1], pathlib.Path(work)), jobs):
                for label, good, detail in results:
                    ran += 1
                    fails += not good
                    print(f"  {'ok  ' if good else 'FAIL'}  {label}")
                    if detail:
                        print("        " + detail.replace("\n", "\n        "))
    # Counted, so a run that silently checks less than it did is seen.
    floor = CHECKS_PER_SHELL * len(shells)
    if ran < floor:
        print(f"  FAIL  only {ran} checks ran; {floor} are owed for {len(shells)} shell(s)")
        fails += 1
    print(f"\n{'FAILED' if fails else 'PASS'} -- {ran} checks under {', '.join(shells)}, {fails} problem(s)")
    return 1 if fails else 0


CHECKS_PER_SHELL = 231


if __name__ == "__main__":
    sys.exit(main())
