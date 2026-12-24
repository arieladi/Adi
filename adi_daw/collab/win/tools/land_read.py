#!/usr/bin/env python3
"""The reads of GitHub that land_top.sh needs more than one `gh` call for.
It only reads: every call is a GET (gh api, gh run list, gh run view).

    python -I land_read.py main --repo arieladi/Adi [--commit SHA]
    python -I land_read.py why  --repo arieladi/Adi --label '#857' JOB-URL...

`main` answers whether main's own runs are green. For ci.yml (adi_daw) and
ui.yml (Step 7 UI) it finds the push run that belongs to main's head commit,
or to SHA when a merge has just been made. The first line is for the script,
the rest is for the lead's log: every leg by name with its conclusion, every
time.

    MAIN <tab> VERDICT <tab> commit <tab> legs still running

    GREEN    both workflows' runs for that commit ended and every leg is green
    RED      a leg is not green (failed, cancelled, timed out, never started),
             or a run ended without its whole answer. Said as soon as one leg
             is red; the fourth field says how many legs still run
    WAIT     nothing is red and something still runs
    MISSING  the commit should have a run and has none (GitHub may not have
             created it yet; land_top.sh waits a few polls, then stops)

  - BY SHA, NEVER BY "NEWEST". The newest push run can belong to an older
    commit: main was red from 28 to 30 November while every landing looked
    only at its own pull request. A run counts when its head commit IS the
    commit asked about.
  - A COMMIT CAN HAVE NO RUN OF ITS OWN. Both workflows have a `paths` filter,
    so a merge that changes only adi_daw/collab starts neither. Then the
    newest run at or before the commit stands for it, but only when GitHub's
    comparison of the two shows no file the workflow watches
    (land_checks.CI_PUSH_PATHS, UI_PUSH_PATHS). Anything else is MISSING.
  - A RUN REPLACED BY A NEWER PUSH. GitHub keeps one waiting run per branch;
    in a burst of merges the waiting ones are cancelled before they start.
    When --commit names such a commit and main has moved on, main's head is
    read instead: it contains the commit.
  - A RUN THAT SKIPPED ITS LEGS BECAUSE ANOTHER RUN PROVED THIS TREE carries a
    job "already proven: ... run N" (.github/scripts/already_proven.py). Its
    word is not taken: run N is read too, and so is what changed between N's
    commit and this one. When both hold, the account names run N; when they do
    not, main is RED. A run N without the Pd leg at 64 bits, as every pull
    request's before 24 December, holds for the rest, and main's own run must
    then have that leg green (land_checks.PD_LEG).
  - WHAT IS NEW. A red main hides the next red leg behind the old ones. For a
    RED run the legs that were green in the run before it are named apart.
  - For each red leg the failing tests are read from its log (see `why`).

`why` reads why jobs failed or were cancelled: for each job URL the leg's
name, the tests ctest names as failed ("The following tests FAILED:" in the
job's log) with the first lines each printed, or the runner fault its last
lines or annotations show. First line:

    WHY <tab> 1 when every job is a runner fault, else 0 <tab> run ids

then the account for the log, and one line per job that starts "ROW" and
holds a row ready for collab/win/RERUNS.md, its last cell left as the words
WHAT WAS DONE for land_top.sh or the lead to fill.

The judging is land_checks.py's. The `gh` calls go through one function, so
test_land_checks.py runs all of this on canned answers, without GitHub.
"""

from __future__ import annotations

import argparse
import datetime
import json
import pathlib
import re
import shutil
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import land_checks  # noqa: E402

WORKFLOWS = (
    ("ci.yml", land_checks.GATE_WORKFLOW, land_checks.CI_PUSH_PATHS),
    ("ui.yml", land_checks.GUI_WORKFLOW, land_checks.UI_PUSH_PATHS),
)
RUN_FIELDS = "databaseId,headSha,status,conclusion,url,attempt,event,workflowName,jobs"
LIST_FIELDS = "databaseId,headSha,status,conclusion,createdAt"
RUNS_LISTED = 15      # the newest push runs looked through
RUNS_COMPARED = 6     # how many of them are compared with the commit
JOB_URL = re.compile(r"/runs/(\d+)(?:/job/(\d+))?")
ROW_TODO = "WHAT WAS DONE"


class GhError(RuntimeError):
    pass


def run_gh(args: list[str]) -> tuple[int, str]:
    # Looked up on PATH here and not left to the system: on Windows that finds
    # gh whatever its extension, which is also how test_land_top.py puts its
    # stand-in first.
    p = subprocess.run([shutil.which("gh") or "gh", *args], capture_output=True)
    return p.returncode, p.stdout.decode("utf-8", "replace")


def gh_json(gh, args: list[str]):
    rc, out = gh(args)
    if rc != 0:
        raise GhError("gh " + " ".join(args))
    try:
        return json.loads(out)
    except ValueError as e:
        raise GhError("gh " + " ".join(args) + ": not JSON") from e


def short(sha: str) -> str:
    return (sha or "")[:9]


# ---------------------------------------------------------------------------
# why
# ---------------------------------------------------------------------------

def read_job(gh, repo: str, job_id: str) -> dict:
    """One job: its name, the tests its log names as failed, the runner fault
    it shows, the steps that failed."""
    out = {"job": job_id, "name": "", "conclusion": "", "tests": [], "fault": "",
           "steps": [], "log_lines": 0, "notes": []}
    try:
        job = gh_json(gh, ["api", f"repos/{repo}/actions/jobs/{job_id}"])
    except GhError:
        job = {}
    out["name"] = job.get("name") or f"job {job_id}"
    out["conclusion"] = job.get("conclusion") or ""
    out["steps"] = [s.get("name") or "" for s in job.get("steps") or []
                    if s.get("conclusion") in ("failure", "timed_out", "cancelled")]
    # gh refuses to print a response with terminal escape sequences unless told.
    rc, log = gh(["api", "--allow-escape-sequences", f"repos/{repo}/actions/jobs/{job_id}/logs"])
    if rc != 0:
        log = ""
    out["log_lines"] = len(log.splitlines())
    try:
        ann = gh_json(gh, ["api", f"repos/{repo}/check-runs/{job_id}/annotations"])
    except GhError:
        ann = []
    messages = [a.get("message") or "" for a in ann if isinstance(a, dict)
                and a.get("annotation_level") == "failure"]
    out["notes"] = [m for m in messages if not m.startswith("Process completed with exit code")]
    out["tests"] = land_checks.failing_tests(log)
    out["fault"] = land_checks.runner_fault(log, messages)
    return out


def job_account(info: dict, url: str, indent: str = "  ") -> list[str]:
    """What one failed job says, for the log."""
    lines = [f"{indent}{info['conclusion'] or 'not green'}: {info['name']}  {url}"]
    for step in info["steps"]:
        lines.append(f"{indent}    step: {step}")
    for t in info["tests"]:
        lines.append(f"{indent}    failing test: {t['name']} ({t['why']})")
        lines += [f"{indent}        {said}" for said in t["lines"]]
    if info["fault"]:
        lines.append(f"{indent}    runner fault: \"{info['fault']}\"")
    for note in info["notes"]:
        lines.append(f"{indent}    annotation: {note[:160]}")
    if not info["tests"] and not info["fault"]:
        lines.append(f"{indent}    no failing test could be read "
                     f"({info['log_lines']} log lines): read the job")
    return lines


def rerun_row(label: str, run: str, info: dict, today: str) -> str:
    if info["tests"]:
        what = ", ".join(t["name"] for t in info["tests"])
    elif info["fault"]:
        what = f"none (runner fault: {info['fault']})"
    else:
        what = "none read"
    return f"| {today} | {label} | {run} | {info['name']} | {what} | {ROW_TODO} |"


def why(gh, repo: str, label: str, urls: list[str], today: str) -> tuple[list[str], bool]:
    """The lines `why` prints after its first one, and that first line's fields."""
    lines, rows, runs, all_faults = [], [], [], bool(urls)
    for url in urls:
        m = JOB_URL.search(url)
        run, job = (m.group(1), m.group(2)) if m else ("", None)
        if run and run not in runs:
            runs.append(run)
        if not job:
            lines.append(f"  not green: {url or 'a run'} ended with no job to read")
            all_faults = False
            continue
        info = read_job(gh, repo, job)
        lines += job_account(info, url)
        rows.append("ROW\t" + rerun_row(label, run, info, today))
        all_faults = all_faults and bool(info["fault"])
    head = f"WHY\t{1 if all_faults else 0}\t{' '.join(runs)}"
    return [head, *lines, *rows], all_faults


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def compare_files(cmp: dict) -> list[str] | None:
    """Every file a comparison changes, both names of a rename, or None when
    GitHub's list is cut short."""
    files = cmp.get("files") or []
    if len(files) >= land_checks.COMPARE_FILES_MAX:
        return None
    out = []
    for f in files:
        out += [n for n in (f.get("filename"), f.get("previous_filename")) if n]
    return out


def never_ran(run: dict) -> bool:
    """A run cancelled before any leg started or finished: replaced while it waited."""
    if (run.get("status") or "").lower() != "completed" \
            or (run.get("conclusion") or "").lower() != "cancelled":
        return False
    return all((j.get("conclusion") or "").lower() in ("cancelled", "skipped", "")
               for j in run.get("jobs") or [])


def read_proof(gh, repo: str, run: dict, wf_name: str) -> tuple[list[str] | None, bool, str]:
    """For a run that names another run as its proof: what is wrong with that
    proof ([] when it holds), whether it has the Pd leg, and the note for the
    log. (None, False, "") for a run that names none."""
    excuse = land_checks.recorded_proof(run)
    if excuse is None:
        return None, False, ""
    mode, run_id = excuse
    proof = gh_json(gh, ["run", "view", str(run_id), "--repo", repo, "--json", RUN_FIELDS])
    cmp = gh_json(gh, ["api", f"repos/{repo}/compare/{proof.get('headSha')}...{run.get('headSha')}"])
    files = compare_files(cmp) if cmp.get("status") in ("ahead", "identical") else None
    against = land_checks.proof_problems(mode, proof, wf_name, files)
    what = "the same tree" if mode == land_checks.SAME_TREE else \
        "this code (only documents changed since)"
    return against, land_checks.pd_passed(proof), (
        f"run {run_id} on {short(proof.get('headSha'))} proved {what}, so the legs were "
        f"not run again: {proof.get('url') or ''}")


def read_workflow(gh, repo: str, wf_file: str, wf_name: str, paths, target: str,
                  head: str) -> dict:
    """One workflow's answer for the commit `target` on main."""
    out = {"workflow": wf_name, "file": wf_file, "verdict": "MISSING", "run": None,
           "state": None, "notes": [], "before": None, "jobs": []}
    exact = gh_json(gh, ["run", "list", "--repo", repo, "--workflow", wf_file, "--branch", "main",
                         "--event", "push", "--commit", target, "--limit", "1",
                         "--json", LIST_FIELDS])
    listed = gh_json(gh, ["run", "list", "--repo", repo, "--workflow", wf_file, "--branch", "main",
                          "--event", "push", "--limit", str(RUNS_LISTED), "--json", LIST_FIELDS])
    chosen = exact[0] if exact else None
    if chosen is None:
        for r in listed[:RUNS_COMPARED]:
            cmp = gh_json(gh, ["api", f"repos/{repo}/compare/{r['headSha']}...{target}"])
            if cmp.get("status") not in ("ahead", "identical"):
                continue  # that run belongs to a later commit, or to another line
            files = compare_files(cmp)
            if files is None:
                out["notes"].append(
                    f"no {wf_name} run on {short(target)}, and the changes since run "
                    f"{r['databaseId']} on {short(r['headSha'])} are too many to list: "
                    f"a run is owed")
            elif land_checks.starts_run(files, paths):
                first = next((f for f in files if land_checks.watched(f, paths)), "a file")
                out["notes"].append(
                    f"no {wf_name} run on {short(target)}, and it is owed one: {first} "
                    f"changed since run {r['databaseId']} on {short(r['headSha'])} and is in "
                    f"{wf_file}'s paths")
            else:
                chosen = r
                out["notes"].append(
                    f"no {wf_name} run on {short(target)}: nothing changed since "
                    f"{short(r['headSha'])} is in {wf_file}'s paths ({cmp.get('ahead_by', '?')} "
                    f"commits, {len(files)} files), so run {r['databaseId']} stands for it")
            break
        else:
            out["notes"].append(f"no {wf_name} push run at or before {short(target)} among "
                                f"main's newest {min(len(listed), RUNS_COMPARED)}")
    if chosen is None:
        return out
    run = gh_json(gh, ["run", "view", str(chosen["databaseId"]), "--repo", repo,
                       "--json", RUN_FIELDS])
    if never_ran(run) and head and head != target and run.get("headSha") == target:
        cmp = gh_json(gh, ["api", f"repos/{repo}/compare/{target}...{head}"])
        if cmp.get("status") == "ahead":
            newer = read_workflow(gh, repo, wf_file, wf_name, paths, head, head)
            newer["notes"].insert(0, f"run {run.get('databaseId')} on {short(target)} was cancelled "
                                     f"before it started, replaced by a newer push; main's head "
                                     f"{short(head)} contains {short(target)} and is read instead")
            return newer
    *proof, note = read_proof(gh, repo, run, wf_name)
    state = land_checks.main_run_state(run, wf_name, *proof)
    if state["proven_by"]:
        out["notes"].append(note)
    out.update(run=run, state=state, verdict=state["verdict"])
    if state["verdict"] == "RED":
        ids = [r["databaseId"] for r in listed]
        older = listed[ids.index(run["databaseId"]) + 1:] if run.get("databaseId") in ids else []
        prev = next((r for r in older if r.get("status") == "completed"
                     and r.get("conclusion") in ("success", "failure")), None)
        if prev is not None:
            try:
                prev_run = gh_json(gh, ["run", "view", str(prev["databaseId"]), "--repo", repo,
                                        "--json", RUN_FIELDS])
                out["before"] = (prev_run, land_checks.main_run_state(
                    prev_run, wf_name, *read_proof(gh, repo, prev_run, wf_name)[:2]))
            except GhError:
                pass
        for _, name, url in state["red"]:
            m = JOB_URL.search(url)
            if name != land_checks.GATE and m and m.group(2):
                out["jobs"].append((url, read_job(gh, repo, m.group(2))))
    return out


def read_main(gh, repo: str, commit: str | None = None) -> dict:
    tip = gh_json(gh, ["api", f"repos/{repo}/commits/main"])
    head = tip.get("sha") or ""
    subject = ((tip.get("commit") or {}).get("message") or "").splitlines()[:1]
    target = commit or head
    flows = [read_workflow(gh, repo, f, name, paths, target, head) for f, name, paths in WORKFLOWS]
    verdicts = [w["verdict"] for w in flows]
    verdict = next(v for v in ("RED", "MISSING", "WAIT", "GREEN") if v in verdicts)
    running = sum(w["state"]["running"] for w in flows if w["state"])
    return {"head": head, "subject": subject[0] if subject else "", "target": target,
            "verdict": verdict, "running": running, "workflows": flows}


def state_word(state: str) -> str:
    """Green states in lower case, everything else in capitals, so a red leg
    stands out in a log read by eye."""
    return state if state in ("success", "skipped") else state.upper()


def main_lines(res: dict) -> list[str]:
    lines = [f"MAIN\t{res['verdict']}\t{res['target']}\t{res['running']}"]
    lines.append(f"main is at {short(res['head'])}: {res['subject']}")
    if res["target"] != res["head"]:
        lines.append(f"asked about {short(res['target'])}, which is not main's head")
    for w in res["workflows"]:
        run, state = w["run"], w["state"]
        if run is None:
            lines.append(f"{w['workflow']}: {w['verdict']}")
        else:
            more = f", {state['running']} legs still running" if state["running"] else ""
            lines.append(f"{w['workflow']}: {w['verdict']}{more}: run {run.get('databaseId')} on "
                         f"{short(run.get('headSha'))}, attempt {run.get('attempt', '?')}, "
                         f"{run.get('status')} {run.get('conclusion') or ''}".rstrip()
                         + f"  {run.get('url') or ''}")
        lines += [f"  note: {n}" for n in w["notes"]]
        if state is None:
            continue
        lines += [f"    {state_word(s):<12}{name}" for s, name, _ in state["legs"]]
        if state["verdict"] != "RED":
            continue
        not_green = [f"{name} ({s})" for s, name, _ in state["red"]]
        lines.append(f"  NOT GREEN ({len(not_green)}): " + ("; ".join(not_green) or "no leg by itself"))
        lines += [f"  NOT GREEN: {p}" for p in state["problems"]]
        now = land_checks.red_names(state)
        if w["before"] is not None:
            prev_run, prev = w["before"]
            was = set(land_checks.red_names(prev))
            where = f"run {prev_run.get('databaseId')} on {short(prev_run.get('headSha'))}"
            if prev["verdict"] == "GREEN":
                lines.append(f"  the run before it that finished, {where}, was green: "
                             f"every red leg is new")
            else:
                new = [n for n in now if n not in was]
                lines.append(f"  NEW since {where}: " + ("; ".join(new) or "none"))
                lines.append(f"  red there too: " + ("; ".join(n for n in now if n in was) or "none"))
                # A leg red there and not red here is not thereby green: it may
                # still be running, or not be in this run at all.
                here = {name: s for s, name, _ in state["legs"]}
                for word, test in (("green here", lambda s: s in ("success", "skipped")),
                                   ("absent here", lambda s: s is None),
                                   ("still running here", lambda s: s is not None
                                    and s not in ("success", "skipped"))):
                    names = sorted(n for n in was - set(now) if test(here.get(n)))
                    if names:
                        lines.append(f"  red there, {word}: " + "; ".join(names))
        for url, info in w["jobs"]:
            lines += job_account(info, url)
    return lines


# ---------------------------------------------------------------------------

def main(argv=None, gh=run_gh) -> int:
    land_checks.utf8_stdout()
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p_main = sub.add_parser("main")
    p_main.add_argument("--repo", required=True)
    p_main.add_argument("--commit")
    p_why = sub.add_parser("why")
    p_why.add_argument("--repo", required=True)
    p_why.add_argument("--label", required=True)
    p_why.add_argument("urls", nargs="*")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "main":
            lines = main_lines(read_main(gh, args.repo, args.commit))
        else:
            today = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")
            lines, _ = why(gh, args.repo, args.label, args.urls, today)
    except GhError as e:
        print(f"land_read.py: could not read GitHub ({e})", file=sys.stderr)
        return 2
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
