#!/usr/bin/env python3
"""What land_top.sh does next with a pull request, read from its checks; and
the other judgements the landing makes, kept here because they can be tested
without GitHub: whether main's own run is green, which paths start a run,
and which tests a failed job's log names.

    { gh pr view N --repo arieladi/Adi \\
          --json statusCheckRollup,baseRefName,headRefOid,files,changedFiles
      gh run view ID --repo arieladi/Adi --json databaseId,headSha,status,conclusion,url,jobs
    } | python -I land_checks.py

Stdin holds the pull request's JSON and, after it, optionally a second JSON
document: the newest workflow_dispatch run of ui.yml on the head commit, which
land_top.sh looks up with `gh run list --workflow ui.yml --event
workflow_dispatch --commit <head>` (see "A STACK TOP" below). A bare rollup
list, or an object without baseRefName, is read as a pull request into main.

Prints one tab-separated line, the verdict first, and after it one line for
each check that counted, so land_top.sh can name a leg and not only its URL:

    VERDICT  pending  bad-urls  cancelled-urls  legacy-ok  gate  gate-url
    HEAD     the pull request's head commit, as this same JSON gave it
    MISSING  a heavy macOS leg the newest adi_daw run does not have (HEAVY)
    LEG      state  workflow  name  url

    WAIT       something still runs, or nothing decisive has arrived yet
    FAILED     a check failed; bad-urls are its job URLs, so land_top.sh can read
               each log for the failing tests or a runner fault
    CANCELLED  nothing failed and nothing runs, but a check was cancelled;
               land_top.sh reruns it once
    GATE       adi_daw's "gate" concluded without SUCCESS and no other check
               says why: land_top.sh stops and names it
    HEAVY      the newest adi_daw run built code without the two heavy macOS
               legs (HEAVY_LEGS): land_top.sh stops and says what to do
    LAND       "gate" is SUCCESS, nothing runs, nothing failed, the heavy macOS
               legs passed (or the run built no code), and Step 7 UI shows its
               whole answer: all three "GUI shell / ..." checks SUCCESS or
               SKIPPED plus a successful GUI memory check, or the skipped
               placeholder of a Markdown-only change ("ui: which jobs run"
               SUCCESS beside it), or it never ran
               and no changed file is one ui.yml watches
    LEGACY     the newest adi_daw run has no "gate" check (a run from before
               the gate existed): the old rule, nothing runs, nothing failed and
               at least 20 checks passed, and the GUI shell's answer is whole
               by the same rule LAND uses; land_top.sh wants it twice in a row
    UI         it would be LAND or LEGACY, but the head commit has no Step 7 UI
               run at all and should have one: the pull request is a stack top
               (base not main), or a file it changes is in ui.yml's paths, or
               its file list could not be read whole. land_top.sh dispatches
               ui.yml on the head branch, once per head commit, and waits for
               that run's whole answer
    UNWATCHED  a pull request into main with no adi_daw and no Step 7 UI check,
               and every file it changes is outside both workflows' paths: no
               run will come. land_top.sh says so loudly and wants it twice in
               a row before it lands a change nothing built

Pure stdlib and no network, so test_land_checks.py runs it on sample rollups
without GitHub. It was a jq expression inside land_top.sh until 19 November;
it moved here so the decision can be tested. land_read.py beside this file
makes the reads of GitHub that take more than one call, and brings what it
read here to be judged.

How the checks are read:
  - ONLY EACH WORKFLOW'S NEWEST RUN COUNTS. A pull request closed and reopened
    (land_queue.sh's refresh) or dispatched by hand carries the older run's
    checks on the same head, and that run's gate says nothing about this one.
    Run ids grow, and each check's details URL carries its run's id.
  - Within that run the newest attempt of each check counts: a rerun replaces.
    A check is its WORKFLOW AND NAME together, never its name alone:
    console-plugin.yml and midi-helper.yml both name their jobs
    "build (<os>)", and keyed by name a later passing one hid an earlier
    failing one.
  - A name GitHub never expanded ("matrix.name", or one still holding "${{")
    belongs to a matrix job that was skipped or cancelled before its matrix
    existed. It is never a pass, a failure or a cancellation of its own; the
    gate, which needs that job, reports what it means.
  - "gate" is left out of bad-urls and cancelled-urls: it fails BECAUSE a leg
    failed or was cancelled, and the leg is the one to read or rerun.
  - THE GUI SHELL IS COUNTED, NOT ASSUMED. Step 7 UI has no gate of its own,
    and a check GitHub has not created yet is not "pending", it is absent:
    after "ui: which jobs run" finishes there is a moment with no
    "GUI shell / ..." check at all, or one of the three. "Every GUI shell
    check passed" is true of none, so once any Step 7 UI check is present
    LAND needs all GUI_SHELLS of them and a green GUI_MEMORY in that run,
    or the single unexpanded "GUI shell / ${{ matrix.os }}" SKIPPED that
    ui.yml leaves when its
    `changes` job (SUCCESS) answered code=false. A draft's run leaves that
    placeholder too, but with "ui: which jobs run" SKIPPED, and it is not
    accepted: it says nothing about the ready pull request's run, which may
    simply not have been created yet.
  - A MISSING STEP 7 UI RUN IS NOT A PASS (30 November). "Step 7 UI never
    ran" used to land any pull request into main. It is an answer only when
    the paths filter of ui.yml is the reason: no file the pull request changes
    is one ui.yml watches (UI_PR_PATHS, which test_land_checks.py holds
    against ui.yml). When a changed file is watched, or the file list is not whole
    (gh lists the first 100 files), a missing run is a missing build, and the
    verdict is UI, as for a stack top.
  - A STACK TOP CAN CARRY GUI CODE NO RUN BUILT. ui.yml's pull_request `paths`
    filter sees only the top's own diff against the pull request below it, so
    a top that changes only what ui.yml does not watch (adi_daw/collab/**, a
    workflow, a .github script) starts no Step 7 UI run; the lower pull
    requests' runs are cancelled under the stack practice, and "Step 7 UI
    never ran" would land the stack with its GUI code never built. So for a
    base other than main, "never ran" is not a pass: the verdict is UI, and
    land_top.sh dispatches ui.yml on the head branch (event workflow_dispatch:
    markdown_only.sh answers code=true, every shell builds).
  - A DISPATCHED RUN IS NOT IN THE ROLLUP. Check runs belong to a commit, but
    GitHub leaves workflow_dispatch runs out of statusCheckRollup: #507's head
    5376d15f carried run 42940396173 (dispatched, 20 jobs) and neither the
    pull request's rollup nor the commit's own listed one of them. So
    land_top.sh reads that run with `gh run list` and `gh run view` and passes
    it on stdin; its jobs join the rollup as Step 7 UI checks, and its run id,
    newer than any pull_request run before it, makes it the newest.
  - THE HEAVY macOS LEGS ARE COUNTED TOO (30 November). ci.yml's `plan` runs
    two heavy macOS legs only on a push to main, on a dispatch, or for a pull
    request that carries the label full-ci. #856 landed without them and
    main's own run then failed in both. So a run that built code must have
    both HEAVY_LEGS, SUCCESS. "Built code" is the workflow's own answer: a
    Markdown-only run leaves its build and strict matrices unexpanded, one
    skipped check named "matrix.name". A run of a FORK's pull request leaves
    the same mark, whatever it changes (second look of 23 December: C++ from a
    fork read LAND, and no leg had built it). So the mark excuses the heavy
    legs only when the changed files are known and every one ci.yml watches is
    a document (is_document), the base is main (a stack top's files say nothing
    about what it carries from below), and the validators passed: they run for
    every change but a fork's, and they, or a leg, read some of the documents
    (PLAN.md, OPS.md).
    The verdict HEAVY comes as soon as a light leg of the same matrices
    (LIGHT_LEGS) is there and a heavy one is not, because the matrix expands
    once: a leg absent then never arrives in that run.
    The Pd leg at 64 bits (PD_LEG) runs beside them since 24 December and is
    read like any other leg. LAND does not ask for it by name: a full run from
    before that day has none, and main then builds it.

How main is read (main_run_state): a leg is green when it concluded
success, or when it was skipped and the run's own gate succeeded (in ci.yml
`plan` orders every skip, and the gate refuses one it did not order). A failed,
cancelled, timed out or never started leg is not green, and neither is a run
that ended with no gate, without a heavy macOS leg or the Pd leg, or without
the GUI shell's whole answer.

THE ONE EXCUSE FOR A MAIN RUN THAT SKIPPED ITS LEGS (23 December). Main used to
build every landing a second time, although the pull request's run had built the
same tree. Now `plan` (ci.yml) and `changes` (ui.yml) ask
.github/scripts/already_proven.py, which skips the legs in two cases only, and
the job "already proven: ..." names the run that did the work:
    same tree as run N        N is the pull request's own run: everything
                              passed, the heavy macOS legs included, on exactly
                              the tree main now has. Only when N has no green Pd
                              leg does main build that one leg here (PD_LEG)
    only documents since run N   N built everything, and since then only
                              documents no leg reads have changed
main_run_state takes that name as an excuse only when run N was read too and
proof_problems finds nothing against it. A run that skipped its legs without
the job, or whose named run is missing, red or incomplete, is RED. So is one for
the same tree when the Pd leg is green neither in it nor in run N.
"""

from __future__ import annotations

import json
import re
import sys

GATE = "gate"
GATE_WORKFLOW = "adi_daw"
GUI_PREFIX = "GUI shell / "
GUI_WORKFLOW = "Step 7 UI"
GUI_PLAN = "ui: which jobs run"
GUI_MEMORY = "GUI memory check"
# ui.yml's shell matrix: windows-latest, macos-latest, ubuntu-latest.
# test_land_checks.py reads ui.yml and fails if this and the matrix disagree.
GUI_SHELLS = 3
LEGACY_MIN_OK = 20
FAILED = {"FAILURE", "TIMED_OUT", "STARTUP_FAILURE", "ERROR", "ACTION_REQUIRED"}
PASSED = {"SUCCESS", "SKIPPED"}
RUN_ID = re.compile(r"/runs/(\d+)")

# The legs ci.yml's `plan` job writes into its build and strict matrices: the
# heavy ones, which a pull request gets only with the label full-ci, and the
# others. test_land_checks.py reads the plan job and fails if either list and
# the workflow disagree, so a renamed or added leg cannot pass unseen.
HEAVY_LEGS = (
    "macos arm64+x86_64 · apple clang · libc++",
    "zero warnings + hardened libc++ (apple clang)",
)
LIGHT_LEGS = (
    "ubuntu x86_64 · gcc · libstdc++",
    "ubuntu x86_64 · clang · libstdc++",
    "ubuntu arm64 · gcc · libstdc++",
    # Since 26 December Windows is two legs, each running half of the suites.
    "windows x86_64 · msvc · ms stl · suites 1 of 2",
    "windows x86_64 · msvc · ms stl · suites 2 of 2",
    "zero warnings + hardened libstdc++ (gcc)",
    "zero warnings + hardened libstdc++ (clang)",
)
# What a skipped, unexpanded build or strict matrix is called in the rollup.
MATRIX_PLACEHOLDER = "matrix.name"
# How the jobs that run the document validators are named, one for each system.
VALIDATORS_PREFIX = "validators ("
# The first job of ci.yml, which decides the legs; GUI_PLAN is ui.yml's.
PLAN = "which legs run"
# The Pd tier in double. A leg of every full run since 24 December; before that
# main and a dispatch alone had it. So a pull request's run may lack it and still
# prove everything else: main then owes this one leg (pd_passed).
PD_LEG = "Pd tier at PD_FLOATSIZE=64 · ubuntu x86_64 · gcc"

# The job that says why a push run on main skipped its legs, in both workflows.
# Its name is all that `gh run view --json jobs` shows of it, so the name says
# everything: which excuse, and which run did the work.
PROOF_PREFIX = "already proven"
SAME_TREE, DOCUMENTS = "same-tree", "documents"
PROOF_TEXT = {SAME_TREE: "same tree as run", DOCUMENTS: "only documents since run"}
PROOF_NAME = re.compile(rf"{PROOF_PREFIX}: ({'|'.join(PROOF_TEXT.values())}) (\d+)\Z")

# Each workflow's `paths` filter, the same list for pull_request and for push.
# test_land_checks.py reads both events of both files and fails on a difference.
CI_PATHS = (
    "adi_daw/**",
    "!adi_daw/collab/**",
    "adi_daw/collab/README.md",
    "adi_daw/collab/win/tools/**",
    "adi_daw/collab/window/parity-*",
    ".github/workflows/ci.yml",
    ".github/scripts/check_spec_layout.py",
    ".github/scripts/markdown_only.sh",
    ".github/scripts/test_markdown_only.sh",
    ".github/scripts/already_proven.py",
    ".github/scripts/test_already_proven.py",
)
UI_PATHS = (
    "adi_daw/**",
    "!adi_daw/collab/**",
    ".github/workflows/ui.yml",
    ".github/scripts/markdown_only.sh",
    ".github/scripts/already_proven.py",
)
# By event, because the two need not stay the same: a pull request's checks are
# judged by the PR lists, main's own runs by the push lists. None means the
# event has no paths filter at all, so every change starts a run. The day a
# workflow drops or changes one, test_land_checks.py fails until the line
# below says the same.
CI_PR_PATHS, CI_PUSH_PATHS = CI_PATHS, CI_PATHS
UI_PR_PATHS, UI_PUSH_PATHS = UI_PATHS, UI_PATHS
# gh pr view lists at most this many files; changedFiles says how many there are.
# The compare API lists at most COMPARE_FILES_MAX.
COMPARE_FILES_MAX = 300


def placeholder(name: str) -> bool:
    return name == "matrix.name" or "matrix." in name or "${{" in name


# ---------------------------------------------------------------------------
# Paths filters
# ---------------------------------------------------------------------------

def _pattern_regex(pattern: str) -> re.Pattern:
    """A workflow `paths` pattern as a regular expression. Only what the two
    workflows use is understood, `**`, `*` and plain text; anything else
    raises, so a new kind of pattern is a failing test and not a wrong answer."""
    out, i = [], 0
    while i < len(pattern):
        ch = pattern[i]
        if pattern.startswith("**/", i):
            out.append("(?:.*/)?")
            i += 3
        elif pattern.startswith("**", i):
            out.append(".*")
            i += 2
        elif ch == "*":
            out.append("[^/]*")
            i += 1
        elif ch in "?+[]!\\":
            raise ValueError(f"paths pattern {pattern!r}: {ch!r} is not understood here")
        else:
            out.append(re.escape(ch))
            i += 1
    return re.compile("".join(out) + r"\Z")


def watched(path: str, patterns) -> bool:
    """Whether a changed file is one the paths filter watches. GitHub reads the
    patterns in order and the last one that matches decides: a `!` pattern
    takes the file out, a later plain one puts it back. No filter at all
    (None) watches everything."""
    if patterns is None:
        return True
    hit = False
    for p in patterns:
        negative = p.startswith("!")
        if _pattern_regex(p[1:] if negative else p).match(path):
            hit = not negative
    return hit


def starts_run(files, patterns) -> bool:
    """Whether a change to these files starts the workflow: one watched file
    is enough, and with no filter at all (None) any change does."""
    return patterns is None or any(watched(f, patterns) for f in files)


def is_document(path: str) -> bool:
    """Whether a file is a document by its place and its ending: Markdown under
    docs or collab. docs/format is left out whole, because tests open that
    folder as a folder. Whether a leg reads a document BY NAME is
    markdown_only.sh's question, which needs the files themselves."""
    return (path.endswith(".md") and path.startswith(("adi_daw/docs/", "adi_daw/collab/"))
            and not path.startswith("adi_daw/docs/format/"))


def changed_files(data) -> list[str] | None:
    """The pull request's changed files from `gh pr view --json
    files,changedFiles`, or None when they are not all there: gh lists the
    first 100, and a list cut short proves nothing about the rest."""
    if not isinstance(data, dict) or not isinstance(data.get("files"), list):
        return None
    files = [f.get("path") for f in data["files"] if isinstance(f, dict) and f.get("path")]
    total = data.get("changedFiles")
    if not isinstance(total, int) or total != len(files):
        return None
    return files


# ---------------------------------------------------------------------------
# A pull request's checks
# ---------------------------------------------------------------------------

def normalise(c: dict) -> dict:
    """One rollup entry as name, conclusion (None while it runs), workflow, run, when."""
    if c.get("__typename") == "StatusContext" or ("context" in c and "name" not in c):
        state = (c.get("state") or "").upper()
        concl = None if state in ("", "PENDING", "EXPECTED") else state
        return {"name": c.get("context") or "", "conclusion": concl, "workflow": "",
                "run": None, "url": c.get("targetUrl") or "",
                "when": c.get("startedAt") or c.get("createdAt") or ""}
    status = (c.get("status") or "").upper()
    concl = (c.get("conclusion") or "").upper() or None
    if status and status != "COMPLETED":
        concl = None
    url = c.get("detailsUrl") or ""
    m = RUN_ID.search(url)
    # A check that has not started may have no startedAt yet; it still sorts as
    # the newest, so a queued rerun is never hidden behind its finished attempt.
    when = c.get("startedAt") or c.get("completedAt") or ("~" if concl is None else "")
    return {"name": c.get("name") or "", "conclusion": concl,
            "workflow": c.get("workflowName") or "", "run": int(m.group(1)) if m else None,
            "url": url, "when": when}


def ui_checks(rows: list[dict]) -> list[dict]:
    """Step 7 UI's checks among the rows."""
    return [c for c in rows if c["workflow"] == GUI_WORKFLOW
            or c["name"].startswith(GUI_PREFIX) or c["name"] in (GUI_PLAN, GUI_MEMORY)]


def dispatched_checks(run: dict, workflow: str = GUI_WORKFLOW) -> list[dict]:
    """A run's jobs (`gh run view --json jobs`), shaped as rollup entries. gh
    writes status and conclusion in lower case; normalise() reads either."""
    return [{"__typename": "CheckRun", "name": j.get("name") or "",
             "status": j.get("status") or "", "conclusion": j.get("conclusion") or "",
             "startedAt": j.get("startedAt"), "completedAt": j.get("completedAt"),
             "detailsUrl": j.get("url") or "", "workflowName": workflow}
            for j in run.get("jobs") or [] if isinstance(j, dict)]


def gui_shell_ok(rows: list[dict]) -> bool:
    """Whether Step 7 UI, in its newest run, has given its whole answer and it
    is a pass. True when Step 7 UI never ran; judge() takes that only when the
    paths filter of ui.yml explains it."""
    ui = ui_checks(rows)
    if not ui:
        return True
    shells = [c for c in ui if c["name"].startswith(GUI_PREFIX)]
    expanded = [c for c in shells if not placeholder(c["name"])]
    if expanded:
        return (len({c["name"] for c in expanded}) >= GUI_SHELLS
                and all(c["conclusion"] in PASSED for c in expanded)
                and any(c["name"] == GUI_MEMORY and c["workflow"] == GUI_WORKFLOW
                        and c["conclusion"] == "SUCCESS" for c in ui))
    # No shell ran. Only ui.yml's Markdown-only answer may stand for it: its
    # `changes` job succeeded and the shell matrix was skipped unexpanded.
    plan = [c for c in ui if c["name"] == GUI_PLAN]
    return (len(shells) == 1 and shells[0]["conclusion"] == "SKIPPED"
            and len(plan) == 1 and plan[0]["conclusion"] == "SUCCESS")


def heavy_missing(rows: list[dict]) -> list[str]:
    """The heavy macOS legs the adi_daw rows do not show as SUCCESS."""
    adi = {c["name"]: c for c in rows if c["workflow"] == GATE_WORKFLOW}
    return [n for n in HEAVY_LEGS if n not in adi or adi[n]["conclusion"] != "SUCCESS"]


def validators_passed(rows: list[dict]) -> bool:
    """Whether adi_daw's validators ran. One is enough to say so: they are one
    matrix, and one that failed is a failed check of its own."""
    return any(c["workflow"] == GATE_WORKFLOW and c["name"].startswith(VALIDATORS_PREFIX)
               and not placeholder(c["name"]) and c["conclusion"] == "SUCCESS" for c in rows)


def built_no_code(rows: list[dict], files: list[str] | None, stack_top: bool) -> bool:
    """Whether the adi_daw rows are a Markdown-only run's: `plan` answered
    code=false, so the build and strict matrices were skipped unexpanded, AND
    there was no code to build. A fork's run skips the same matrices with code
    in it, so the files must say so; not known is no. It skips the validators
    too, so they must have passed: which documents a leg reads is not known
    here. A stack top always builds, so its mark is never this one."""
    if stack_top or not validators_passed(rows):
        return False
    if files is None or any(watched(f, CI_PR_PATHS) and not is_document(f) for f in files):
        return False
    return any(c["workflow"] == GATE_WORKFLOW and c["name"] == MATRIX_PLACEHOLDER
               and c["conclusion"] == "SKIPPED" for c in rows)


def skipped_pr_jobs(workflow: str, jobs: list[dict]) -> bool:
    """Recognise a skipped plan and its skipped gate or UI matrix together."""
    if any((j.get("conclusion") or "").upper() != "SKIPPED" for j in jobs):
        return False
    names = {j.get("name") or "" for j in jobs}
    if workflow == GATE_WORKFLOW:
        return PLAN in names and GATE in names
    return (workflow == GUI_WORKFLOW and GUI_PLAN in names
            and any(name.startswith(GUI_PREFIX) for name in names))


def judge(rollup: list[dict], base: str = "main", head_sha: str = "",
          ui_run: dict | None = None, files: list[str] | None = None,
          merged: bool = False):
    """base: the pull request's base branch. head_sha: its head commit.
    ui_run: the newest dispatched Step 7 UI run on that commit, or None.
    files: every file the pull request changes, or None when that is not known.
    merged: inspecting an already-merged pull request in a dry run.
    Returns the seven fields of the verdict line, the checks that counted, and
    the heavy legs a HEAVY verdict misses."""
    stack_top = bool(base) and base != "main"
    ui_pending = 0
    ui_bad: list[str] = []
    if ui_run is not None:
        if head_sha and ui_run.get("headSha") and ui_run["headSha"] != head_sha:
            ui_pending = 1  # the head moved between land_top.sh's two reads
        else:
            rollup = list(rollup) + dispatched_checks(ui_run)
            if not ui_run.get("jobs"):
                if (ui_run.get("status") or "").lower() != "completed":
                    ui_pending = 1  # dispatched, no job created yet
                else:
                    ui_bad.append(ui_run.get("url") or "")  # ended with no job at all
    checks = [normalise(c) for c in rollup]

    if merged:
        # On a merged pull request, pull_request: closed leaves a newer
        # all-skipped run that would otherwise hide the run it merged on.
        by_run: dict[tuple[str, int], list[dict]] = {}
        for c in checks:
            if c["run"] is not None:
                by_run.setdefault((c["workflow"], c["run"]), []).append(c)
        skipped_runs = {k for k, grp in by_run.items()
                        if skipped_pr_jobs(k[0], grp)}
        checks = [c for c in checks if c["run"] is None or (c["workflow"], c["run"]) not in skipped_runs]

    newest: dict[str, int] = {}
    for c in checks:
        if c["run"] is not None:
            newest[c["workflow"]] = max(newest.get(c["workflow"], c["run"]), c["run"])
    current = [c for c in checks if c["run"] is None or c["run"] == newest.get(c["workflow"])]

    # Newest attempt per (workflow, name); on a tie the later entry wins (jq's
    # sort_by + last). Not per name: two workflows share "build (<os>)".
    latest: dict[tuple[str, str], dict] = {}
    for c in current:
        key = (c["workflow"], c["name"])
        prev = latest.get(key)
        if prev is None or c["when"] >= prev["when"]:
            latest[key] = c
    rows = list(latest.values())
    named = [c for c in rows if not placeholder(c["name"])]

    pending = sum(1 for c in rows if c["conclusion"] is None) + ui_pending
    bad = [c["url"] for c in named if c["name"] != GATE and c["conclusion"] in FAILED] + ui_bad
    cancelled = [c["url"] for c in named if c["name"] != GATE and c["conclusion"] == "CANCELLED"]
    # Distinct names, as the old jq rule counted them: the legacy threshold
    # keeps its meaning now that two workflows' "build (<os>)" are two rows.
    legacy_ok = len({c["name"] for c in named if c["conclusion"] in PASSED})

    gate = next((c for c in named if c["name"] == GATE
                 and c["workflow"] in (GATE_WORKFLOW, "")), None)
    gate_state = "none" if gate is None else (gate["conclusion"] or "PENDING")
    gate_url = "" if gate is None else gate["url"]
    if gate is not None and gate["conclusion"] == "CANCELLED":
        cancelled.append(gate["url"])  # the whole run was cancelled: rerun it
    gui_ok = gui_shell_ok(rows)

    adi_names = {c["name"] for c in rows if c["workflow"] == GATE_WORKFLOW}
    missing = heavy_missing(rows)
    # The matrices expand once. A light leg present and a heavy one absent
    # means this run will never have it, whatever else is still running.
    heavy_never = [n for n in HEAVY_LEGS if n not in adi_names] \
        if any(n in adi_names for n in LIGHT_LEGS) else []

    if heavy_never:
        # First of all: nothing this run can still say makes it landable, so
        # there is no reason to wait hours for the rest of it.
        verdict = "HEAVY"
    elif pending:
        verdict = "WAIT"
    elif bad:
        verdict = "FAILED"
    elif cancelled:
        verdict = "CANCELLED"
    elif gate is None:
        # The old count says nothing about the GUI shell: 20 legs can pass
        # while Step 7 UI has planned its shells and created none of them.
        verdict = "LEGACY" if legacy_ok >= LEGACY_MIN_OK and gui_ok else "WAIT"
    elif gate["conclusion"] == "SUCCESS":
        # The GUI shell's whole answer, or wait for it: checks not created yet,
        # one of three, or one that is neither a pass, a failure nor a
        # cancellation (NEUTRAL, STALE) is not a pass.
        verdict = "LAND" if gui_ok else "WAIT"
    elif gate["conclusion"] == "SKIPPED":
        # The newest run was a draft's, which builds nothing. land_top.sh marks
        # the pull request ready, and that run is the one to wait for.
        verdict = "WAIT"
    else:
        verdict = "GATE"

    if verdict in ("LAND", "LEGACY") and missing and not built_no_code(rows, files, stack_top):
        # Code was built, and not on the heavy macOS legs: main's own run
        # would be the first to try them.
        verdict = "HEAVY"
    if verdict in ("LAND", "LEGACY") and not ui_checks(rows):
        # No Step 7 UI run at all. For a stack top its own diff says nothing
        # about what it carries from below; for a pull request into main the
        # paths filter must be the reason, and the file list must prove it.
        if stack_top or files is None or starts_run(files, UI_PR_PATHS):
            verdict = "UI"
    if (verdict == "WAIT" and not pending and not cancelled and not stack_top
            and files is not None and not ui_checks(rows) and not adi_names
            and not starts_run(files, CI_PR_PATHS) and not starts_run(files, UI_PR_PATHS)):
        # Nothing ran because nothing it changes is watched. Other workflows'
        # checks, if any, have all concluded without a failure.
        verdict = "UNWATCHED"
    missing = (heavy_never or missing) if verdict == "HEAVY" else []

    fields = [verdict, str(pending), " ".join(bad), " ".join(cancelled),
              str(legacy_ok), gate_state, gate_url]
    return fields, rows, missing


def decide(rollup: list[dict], base: str = "main", head_sha: str = "",
           ui_run: dict | None = None, files: list[str] | None = None,
           merged: bool = False) -> list[str]:
    """judge()'s verdict line alone."""
    return judge(rollup, base, head_sha, ui_run, files, merged)[0]


# ---------------------------------------------------------------------------
# Main's own run
# ---------------------------------------------------------------------------

def proof_name(mode: str, run_id) -> str:
    """The name of the job that records why main skipped its legs."""
    return f"{PROOF_PREFIX}: {PROOF_TEXT[mode]} {run_id}"


def recorded_proof(run: dict) -> tuple[str, int] | None:
    """The excuse a push run carries, (mode, run id), from its one successful
    "already proven: ..." job, or None."""
    found = []
    for j in run.get("jobs") or []:
        m = PROOF_NAME.match(j.get("name") or "") if isinstance(j, dict) else None
        if m and (j.get("conclusion") or "").lower() == "success":
            mode = next(k for k, v in PROOF_TEXT.items() if v == m.group(1))
            found.append((mode, int(m.group(2))))
    return found[0] if len(found) == 1 else None


def pd_passed(run: dict) -> bool:
    """Whether the Pd leg passed in this run. Skipped, missing or anything else
    is no, and whoever rests on the run must build that leg."""
    return any(j.get("name") == PD_LEG and (j.get("conclusion") or "").lower() == "success"
               for j in run.get("jobs") or [] if isinstance(j, dict))


def not_everything(run: dict, workflow: str) -> list[str]:
    """What keeps a run from proving the tree it built: [] when it ended
    successfully and EVERY leg passed. A leg skipped is a leg not proven,
    whatever the gate says; two skips are allowed: the "already proven" job, and
    off main the Pd leg, which such a run does not prove (ask pd_passed)."""
    if not run:
        return ["it could not be read"]
    if (run.get("status") or "").lower() != "completed":
        return [f"it has not ended ({run.get('status') or 'no status'})"]
    problems = []
    if (run.get("conclusion") or "").lower() != "success":
        problems.append(f"it concluded {run.get('conclusion') or 'nothing'}")
    passed = set()
    for j in run.get("jobs") or []:
        name, state = j.get("name") or "", (j.get("conclusion") or "none").lower()
        if state == "success":
            passed.add(name)
        elif not (state == "skipped" and (
                (workflow == GATE_WORKFLOW and name == PD_LEG) or name.startswith(PROOF_PREFIX + ":"))):
            problems.append(f"{name!r} is {state}, not success")
    if workflow == GATE_WORKFLOW:
        owed = (PLAN, *HEAVY_LEGS, *LIGHT_LEGS, GATE)
        # On main nothing is left for later.
        if (run.get("event") or "") == "push":
            owed += (PD_LEG,)
    elif workflow == GUI_WORKFLOW:
        owed = (GUI_PLAN, GUI_MEMORY)
        shells = [n for n in passed if n.startswith(GUI_PREFIX) and not placeholder(n)]
        if len(shells) < GUI_SHELLS:
            problems.append(f"{len(shells)} of {GUI_SHELLS} GUI shells passed")
    else:
        return [f"{workflow!r} is not a workflow this can judge"]
    problems += [f"it has no green {n!r}" for n in owed if n not in passed]
    return problems


def proof_problems(mode: str, proof: dict, workflow: str, files: list[str] | None) -> list[str]:
    """What is wrong with the run a main run names as its proof. proof: that
    run, with its workflowName. files: every file that differs between its
    commit and main's, or None when that is not known."""
    if proof and proof.get("workflowName") != workflow:
        return [f"it is a run of {proof.get('workflowName')!r}, not of {workflow!r}"]
    problems = not_everything(proof, workflow)
    paths = CI_PUSH_PATHS if workflow == GATE_WORKFLOW else UI_PUSH_PATHS
    if files is None:
        problems.append("what changed since its commit could not be read")
    elif mode == SAME_TREE and files:
        problems.append(f"its commit does not have main's tree: {files[0]} differs")
    elif mode == DOCUMENTS:
        other = [f for f in files if watched(f, paths) and not is_document(f)]
        if other:
            problems.append(f"more than documents changed since its commit: {other[0]}")
    return problems


def main_run_state(run: dict, workflow: str, proof: list[str] | None = None,
                   pd_proven: bool = False) -> dict:
    """One push run on main (`gh run view --json
    databaseId,headSha,status,conclusion,url,attempt,jobs`) as a verdict and
    its legs.

        verdict   GREEN, RED or WAIT. RED as soon as one leg is not green,
                  even while others still run: `running` says how many.
        legs      (state, name, url) for every job, in the run's order; state
                  is the job's conclusion, or its status while it runs
        red       the (state, name, url) that are not green
        problems  what is wrong with the run as a whole, in words
        proven_by the run id this run rests on, when it skipped its legs for
                  that reason and the reason holds; else None

    proof: when the run carries the "already proven" job (recorded_proof), what
    proof_problems said of the run it names; None when nobody read that run,
    and then the job excuses nothing.
    pd_proven: whether the Pd leg passed in the run it names (pd_passed). If not,
    a run that rests on it for the same tree must have that leg green itself.
    After documents alone it is not asked: main's run before was green, so it
    had the leg or rested on a run that had it (already_proven.py looks).
    """
    jobs = [j for j in run.get("jobs") or [] if isinstance(j, dict)]
    done = (run.get("status") or "").lower() == "completed"
    legs, red, running = [], [], 0
    for j in jobs:
        finished = (j.get("status") or "").lower() == "completed"
        state = (j.get("conclusion") or "none").lower() if finished \
            else (j.get("status") or "unknown").lower()
        leg = (state, j.get("name") or "", j.get("url") or "")
        legs.append(leg)
        if not finished:
            running += 1
        elif state not in ("success", "skipped"):
            red.append(leg)
    problems: list[str] = []
    proven_by = None
    rows = [normalise(c) for c in dispatched_checks(run, workflow)]
    if done and not jobs:
        problems.append("the run ended with no job at all")
    elif done and not red:
        if (run.get("conclusion") or "").lower() != "success":
            problems.append(f"the run concluded {run.get('conclusion') or 'nothing'}")
        if workflow == GATE_WORKFLOW:
            gate = next((c for c in rows if c["name"] == GATE), None)
            if gate is None:
                problems.append("no gate leg: it never started")
            elif gate["conclusion"] != "SUCCESS":
                problems.append(f"the gate concluded {gate['conclusion']}")
        # A push to main owes every leg. The one excuse is a run that proved
        # this code already, named by the run itself and read by the caller.
        missing = heavy_missing(rows) + ([] if pd_passed(run) else [PD_LEG]) \
            if workflow == GATE_WORKFLOW else []
        owed = [f"no green {n!r}: a push to main owes it" for n in missing]
        if workflow == GUI_WORKFLOW:
            shells = [c for c in rows if c["name"].startswith(GUI_PREFIX)
                      and not placeholder(c["name"])]
            if not shells or not gui_shell_ok(rows):
                owed.append("Step 7 UI needs a whole run "
                            f"({GUI_SHELLS} shells and a green {GUI_MEMORY})")
        excuse = recorded_proof(run)
        if owed and excuse:
            mode, run_id = excuse
            against = [f"run {run_id} was not read"] if proof is None else list(proof)
            if workflow == GATE_WORKFLOW and mode == SAME_TREE and not (pd_proven or pd_passed(run)):
                against.append(f"{PD_LEG!r} is green neither there nor here")
            if workflow == GATE_WORKFLOW and mode == DOCUMENTS and not validators_passed(rows):
                against.append("the validators, which read the documents, are not green here")
            if against:
                problems += [f"it skipped its legs and names run {run_id} as the proof, "
                             f"which does not hold: {a}" for a in against]
            else:
                proven_by = run_id
        else:
            problems += owed
    if red or problems:
        verdict = "RED"
    elif not done or running:
        verdict = "WAIT"
    else:
        verdict = "GREEN"
    return {"verdict": verdict, "legs": legs, "red": red, "running": running,
            "problems": problems, "proven_by": proven_by}


def red_names(state: dict) -> list[str]:
    """The legs that are not green, the gate left out: it is red because one
    of them is."""
    return [name for _, name, _ in state["red"] if name != GATE]


# ---------------------------------------------------------------------------
# A failed job's log
# ---------------------------------------------------------------------------

_TIMESTAMP = re.compile(r"^﻿?\d{4}-\d\d-\d\dT[\d:.]+Z ?")
_ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
_FAILED_HEAD = "The following tests FAILED:"
_FAILED_ROW = re.compile(r"^\s+\d+ - (\S+) \((.+)\)\s*$")
_FAILED_END = re.compile(r"^(?:##\[|The following tests did not run:|Post job cleanup)")
_FAILED_REACH = 200   # lines after the heading that may still hold a row
_NOT_A_FAILURE = ("Skipped", "Disabled")
_RESULT_ROW = re.compile(r"^\s*\d+/\d+ Test\s+#\d+: (\S+)")
_FAIL_LINE = re.compile(r"^\s*(?:FAIL\b|\[\s*FAILED\s*\]|not ok\b)")
_FAIL_TOTAL = re.compile(r"^\s*FAIL -- \d+ checks")
# What a runner that died, or was taken away, leaves in a job's last lines or
# in its annotations. Not a verdict on the change.
RUNNER_FAULTS = (
    "received a shutdown signal",
    "exit code 143",
    "lost communication with the server",
    "The operation was canceled",
    "was not acquired by Runner",
)
CHECK_LINES_MAX = 3
LOG_TAIL = 40


def log_lines(log: str) -> list[str]:
    """A job log's lines without GitHub's timestamps and colour codes."""
    return [_ANSI.sub("", _TIMESTAMP.sub("", l)).rstrip("\r") for l in log.splitlines()]


def failing_tests(log: str) -> list[dict]:
    """The tests ctest says failed, from a job's log: each as name, why (ctest's
    word: Failed, Timeout, ...) and the first few FAIL lines the test itself
    printed (ctest --output-on-failure puts them after its result line).

        The following tests FAILED:
        \t228 - adi_warp_playback_tests (Failed)
        Errors while running CTest

    A job can run ctest more than once; every list counts, a name once. The
    list is ctest's standard output and "Errors while running CTest" its
    standard error, and the runner can put that line between the heading and
    the rows (main's run of 30 November did), so the rows are looked for up to
    the step's end and not only on the lines right under the heading."""
    lines = log_lines(log)
    found: dict[str, dict] = {}
    for i, line in enumerate(lines):
        if _FAILED_HEAD not in line:
            continue
        for row in lines[i + 1:i + 1 + _FAILED_REACH]:
            if _FAILED_END.match(row) or _FAILED_HEAD in row:
                break
            m = _FAILED_ROW.match(row)
            if m and m.group(2) not in _NOT_A_FAILURE:
                found.setdefault(m.group(1), {"name": m.group(1), "why": m.group(2), "lines": []})
    for i, line in enumerate(lines):
        m = _RESULT_ROW.match(line)
        if not m or m.group(1) not in found or "***" not in line:
            continue
        said = found[m.group(1)]["lines"]
        for row in lines[i + 1:]:
            if _RESULT_ROW.match(row) or len(said) >= CHECK_LINES_MAX:
                break
            row = row.strip()
            if _FAIL_LINE.match(row) and not _FAIL_TOTAL.match(row) and row not in said:
                said.append(row[:200])
    return list(found.values())


def runner_fault(log: str, annotations=()) -> str:
    """The runner fault a job's last lines or its annotations show, or ''. A
    job whose log names a failing test never counts as one: the test failed,
    whatever happened to the runner afterwards."""
    if failing_tests(log):
        return ""
    tail = "\n".join(log_lines(log)[-LOG_TAIL:])
    for where in [tail, *annotations]:
        for phrase in RUNNER_FAULTS:
            if phrase in (where or ""):
                return phrase
    return ""


# ---------------------------------------------------------------------------

def json_documents(raw: str) -> list:
    """Every JSON document in raw, one after another (ValueError if any is bad)."""
    dec = json.JSONDecoder()
    docs, i = [], 0
    while True:
        while i < len(raw) and raw[i].isspace():
            i += 1
        if i >= len(raw):
            return docs
        doc, i = dec.raw_decode(raw, i)
        docs.append(doc)


def utf8_stdout() -> None:
    """Leg names hold a middle dot, and Python on Windows would write it in the
    console's code page, or fail to."""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass


def main() -> int:
    utf8_stdout()
    raw = sys.stdin.buffer.read().decode("utf-8", "replace")
    try:
        docs = json_documents(raw)
    except ValueError:
        docs = []
    if not docs or len(docs) > 2:
        print("land_checks.py: not one or two JSON documents on stdin (gh failed?)", file=sys.stderr)
        return 2
    data = docs[0]
    rollup = data.get("statusCheckRollup") if isinstance(data, dict) else data
    if not isinstance(rollup, list):
        print("land_checks.py: no statusCheckRollup list in the input", file=sys.stderr)
        return 2
    ui_run = docs[1] if len(docs) == 2 else None
    if ui_run is not None and not isinstance(ui_run, dict):
        print("land_checks.py: the second document is not a run", file=sys.stderr)
        return 2
    base = (data.get("baseRefName") if isinstance(data, dict) else None) or "main"
    head_sha = (data.get("headRefOid") if isinstance(data, dict) else None) or ""
    merged = "--merged" in sys.argv[1:]
    fields, rows, missing = judge(rollup, base, head_sha, ui_run, changed_files(data), merged)
    print("\t".join(fields))
    print(f"HEAD\t{head_sha}")
    for name in missing:
        print(f"MISSING\t{name}")
    for c in sorted(rows, key=lambda c: (c["workflow"], c["name"])):
        print("\t".join(["LEG", c["conclusion"] or "PENDING", c["workflow"], c["name"], c["url"]]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
