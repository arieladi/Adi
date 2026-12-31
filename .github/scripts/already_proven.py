#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Has another run already proved what this push put on main?

    python3 -I .github/scripts/already_proven.py ci.yml >> "$GITHUB_OUTPUT"

Run from the repository root, in the first job of ci.yml and of ui.yml, on a
push to main, in a checkout of depth 2, with GH_TOKEN set and the permissions
contents, actions and checks: read. It only reads.

WHY. Main built every landing a second time. For 18 of the 19 pushes before
23 December the merge commit had exactly the tree the pull request's own run
had built and tested an hour earlier. The repeat cost hours for each landing
and half of the scarce hosted Macs, and it could find nothing new.

Prints four lines for GITHUB_OUTPUT, and says why on stderr:

    mode=   empty: everything runs, as before
            same-tree: the pull request's own run built and tested the very
                tree main now has, every leg, the heavy macOS legs included.
                Main builds nothing, or the one leg `pd` says is owed
            documents: since a run that built everything, only documents no
                leg reads have changed. Main runs the validators, which read
                documents, and no leg
    run=    the id of the run that did the work
    proof=  the words for the name of the job "already proven: ...", which
            land_checks.py reads back and land_read.py checks again
    pd=     proven: the Pd leg at 64 bits passed in that run too. Empty: it was
            skipped there or is missing, as in every pull request's run from
            before 24 December, and in the mode same-tree main builds it itself

THE PROOF IS LOOKED UP, NEVER ASSUMED. Every condition below must be read and
hold; a doubt, an answer that is missing, or an error of this script itself
gives an empty mode, which is a full run.

  The push   a push to main, not forced, that moved main from the merge
             commit's first parent to the merge commit: one merge, nothing else.
  same-tree  1. the merge commit's tree is its second parent's tree. A merge
                resolved by hand, or one that also brought in work the pull
                request did not have, is not.
             2. the newest run of THIS workflow file on that second parent is
                in this repository (not a fork's), was started by the pull
                request or by hand, has ended, and succeeded. An older green
                run behind a newer red one proves nothing. Ignore completed
                all-skipped pull request runs with a skipped plan and gate
                or UI matrix, such as the run on closing the pull request.
             3. every leg of it passed (land_checks.not_everything). A leg
                skipped, for want of the label full-ci for example, is not
                passed, though the gate is green. The Pd leg alone may be
                skipped or missing: the run proves the rest, and `pd` is empty.
             4. IT BUILT THIS TREE. A pull request's run does not build the
                pull request's head: GitHub checks out the head merged into its
                base as that was when the run started. So the run itself writes
                down the tree it had, as a notice titled "tested tree" on its
                first job, and that must be main's tree. This is what catches a
                main that changed, or was forced back, between test and merge,
                and a stack top tested against the branch below it.
  documents  1. the newest push run of this workflow on main before this one
                has ended and succeeded, and either every leg of it passed or
                it carries an "already proven" job of its own. That job's run
                is then the one named here, so a name always leads to a run
                that built everything. Main does not build the Pd leg after
                documents, so where that job says same-tree the leg must be
                green in one of the two runs.
             2. every file that differs between that run's commit and this one
                is one this workflow does not watch, or a document no leg reads
                (land_checks.is_document and markdown_only.sh, both). A run
                replaced while it waited is cancelled, so the code it should
                have built is built now.
             3. the run NAMED holds by the landing tool's own rule
                (land_checks.proof_problems, land_read.compare_files). It can be
                many landings older than main's last run, and land_read.py
                compares main with it through GitHub, which lists 300 files at
                most. A skip land_read.py then refused would leave main red, and
                a rerun would decide the same again.

TO BUILD MAIN IN FULL. `gh workflow run ci.yml --ref main` builds it, but it does
not turn main green for a landing: land_read.py reads main's PUSH runs only.
When a run that was named stopped holding (run again and red, or deleted), rerun
main's own push run whole, `gh run rerun ID`, not its failed jobs alone: it
decides afresh, and its legs run.

test_already_proven.py beside this file is its test table.
"""

from __future__ import annotations

import json
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "adi_daw" / "collab" / "win" / "tools"))
import land_checks as lc  # noqa: E402
import land_read  # noqa: E402

WORKFLOWS = {"ci.yml": (lc.GATE_WORKFLOW, lc.PLAN, lc.CI_PUSH_PATHS),
             "ui.yml": (lc.GUI_WORKFLOW, lc.GUI_PLAN, lc.UI_PUSH_PATHS)}
NOTICE = "tested tree"
OWN_RUNS = ("pull_request", "workflow_dispatch")
PAGE = 100


class Full(Exception):
    """Why this push gets a full run."""


class Git:
    """The commits, from the checkout."""

    def __init__(self, folder="."):
        self.folder = str(folder)

    def run(self, *args, stdin: str | None = None) -> str:
        p = subprocess.run(["git", "-C", self.folder, *args], capture_output=True, timeout=300,
                           input=None if stdin is None else stdin.encode("utf-8"))
        if p.returncode:
            raise Full(f"git {args[0]} failed: {p.stderr.decode('utf-8', 'replace').strip()[:200]}")
        return p.stdout.decode("utf-8", "replace").strip()

    def parents(self, commit: str) -> list[str]:
        return self.run("rev-list", "--parents", "-n", "1", commit).split()[1:]

    def tree(self, commit: str) -> str:
        return self.run("rev-parse", "--verify", f"{commit}^{{tree}}")

    def fetch(self, commit: str) -> None:
        """Bring one commit, without its history, unless it is here."""
        try:
            self.run("cat-file", "-e", f"{commit}^{{tree}}")
        except Full:
            self.run("fetch", "--no-tags", "--depth=1", "origin", commit)

    def changed(self, a: str, b: str) -> list[str]:
        """Every file that differs between two commits; a rename is both names."""
        out = self.run("diff", "--no-renames", "--name-only", "-z", a, b)
        return [f for f in out.split("\0") if f]

    def documents_only(self, files: list[str], commit: str) -> bool:
        """markdown_only.sh's answer: no leg reads any of these."""
        # Looked up on PATH, not left to Windows, whose own bash is another one.
        p = subprocess.run([shutil.which("bash") or "bash", (ROOT / ".github/scripts/markdown_only.sh").as_posix(),
                            "--files", commit], cwd=self.folder, capture_output=True, timeout=600,
                           input=("\n".join(files) + "\n").encode("utf-8"))
        sys.stderr.write(p.stderr.decode("utf-8", "replace"))
        return p.returncode == 0 and p.stdout.decode().strip() == "code=false"


class GitHub:
    """The runs, through `gh api`. GET requests only."""

    def __init__(self, repo: str):
        self.repo = repo

    def get(self, path: str):
        p = subprocess.run(["gh", "api", f"repos/{self.repo}/{path}"], capture_output=True, timeout=120)
        if p.returncode:
            raise Full(f"GitHub did not answer {path.split('?')[0]}: "
                       f"{p.stderr.decode('utf-8', 'replace').strip()[:200]}")
        return json.loads(p.stdout.decode("utf-8"))

    def runs(self, wf_file: str, **query) -> list[dict]:
        """The workflow file's runs, as GitHub lists them."""
        q = "&".join(f"{k}={v}" for k, v in query.items())
        return self.get(f"actions/workflows/{wf_file}/runs?per_page=30&{q}")["workflow_runs"]

    def jobs(self, run: dict, attempt: int | None = None) -> list[dict]:
        """Every job of the run's newest attempt, or of the attempt named."""
        where = f"actions/runs/{run['id']}" + (f"/attempts/{attempt}" if attempt else "")
        got = self.get(f"{where}/jobs?per_page={PAGE}")
        if got["total_count"] != len(got["jobs"]):
            raise Full(f"run {run['id']} has {got['total_count']} jobs and {len(got['jobs'])} were listed")
        return got["jobs"]

    def tested_trees(self, run: dict, plan_job: str) -> set[str]:
        """The trees the run wrote down as the one it checked out. Every attempt
        is read: a rerun of the failed jobs lists the others again WITHOUT their
        notices. All attempts of a run check out the same commit."""
        found = set()
        for attempt in range(1, int(run.get("run_attempt") or 1) + 1):
            for job in self.jobs(run, attempt):
                if job["name"] == plan_job:
                    for a in self.get(f"check-runs/{job['id']}/annotations"):
                        if a.get("title") == NOTICE and a.get("annotation_level") == "notice":
                            found.add((a.get("message") or "").strip())
        return found


def whole(api, run: dict, wf_name: str) -> dict:
    """A run as land_checks.py reads one."""
    return {"databaseId": run["id"], "workflowName": wf_name, "event": run.get("event"),
            "status": run.get("status"), "conclusion": run.get("conclusion"), "jobs": api.jobs(run)}


def runs_before(runs: list[dict], wf_file: str, own_run: int) -> list[dict]:
    """Runs of this workflow file, newest first, that are older than ours."""
    mine = [r for r in runs if r["id"] < own_run
            and (r.get("path") or "").split("@")[0] == f".github/workflows/{wf_file}"]
    return sorted(mine, key=lambda r: r["id"], reverse=True)


def newest_before(runs: list[dict], wf_file: str, own_run: int) -> dict | None:
    """The newest run of this workflow file, by id, that is older than ours."""
    older = runs_before(runs, wf_file, own_run)
    return older[0] if older else None


def skipped_pr_run(api, run: dict, workflow: str) -> bool:
    """A pull_request run whose first job never ran (closed or draft)."""
    if (run.get("event") != "pull_request"
            or (run.get("status") or "").lower() != "completed"
            or (run.get("conclusion") or "").lower() != "skipped"):
        return False
    return lc.skipped_pr_jobs(workflow, api.jobs(run))


def one_merge(event: dict, git, sha: str) -> tuple[str, str]:
    """The merge commit's two parents, when the push is one merge onto main."""
    if event.get("event") != "push" or event.get("ref") != "refs/heads/main":
        raise Full(f"a {event.get('event') or 'nameless event'} on {event.get('ref')}, not a push to main")
    if event.get("forced") is not False or event.get("created") or event.get("deleted"):
        raise Full("main was forced, created or deleted by this push")
    parents = git.parents(sha)
    if len(parents) != 2:
        raise Full(f"{sha[:9]} has {len(parents)} parent(s): not a merge")
    if event.get("before") != parents[0]:
        raise Full(f"main was at {str(event.get('before'))[:9]} and the merge stands on "
                   f"{parents[0][:9]}: more than one merge was pushed")
    return parents[0], parents[1]


def same_tree(wf_file: str, repo: str, own_run: int, git, api, sha: str, head: str) -> dict:
    wf_name, plan_job, _ = WORKFLOWS[wf_file]
    tree = git.tree(sha)
    if tree != git.tree(head):
        raise Full(f"main's tree is not the tree of the pull request's head {head[:9]}")
    run = None
    for cand in runs_before(api.runs(wf_file, head_sha=head), wf_file, own_run):
        if (cand.get("head_sha") == head
                and (cand.get("head_repository") or {}).get("full_name") == repo
                and skipped_pr_run(api, cand, wf_name)):
            continue
        run = cand
        break
    if run is None or run.get("head_sha") != head:
        raise Full(f"no {wf_name} run on {head[:9]}")
    says = f"run {run['id']} on {head[:9]}"
    if (run.get("head_repository") or {}).get("full_name") != repo:
        raise Full(f"{says} belongs to a fork")
    if run.get("event") not in OWN_RUNS:
        raise Full(f"{says} is a {run.get('event')} run")
    seen = whole(api, run, wf_name)
    against = lc.not_everything(seen, wf_name)
    if against:
        raise Full(f"{says}: " + "; ".join(against[:4]))
    trees = api.tested_trees(run, plan_job)
    if trees != {tree}:
        raise Full(f"{says} tested {', '.join(sorted(trees)) or 'a tree it did not write down'}, "
                   f"and main's tree is {tree}")
    return seen


def only_documents(wf_file: str, own_run: int, git, api, sha: str) -> dict:
    wf_name, _, paths = WORKFLOWS[wf_file]
    run = newest_before(api.runs(wf_file, branch="main", event="push"), wf_file, own_run)
    if run is None or run.get("event") != "push" or run.get("head_branch") != "main":
        raise Full("no earlier run of main was found")
    says = f"main's run before this one, {run['id']} on {run['head_sha'][:9]},"
    seen = whole(api, run, wf_name)
    against = lc.not_everything(seen, wf_name)
    proven, excuse = run["id"], None
    if against:
        # It may itself have skipped its legs; then it names the run that did not.
        excuse = lc.recorded_proof(seen)
        gate = wf_name != lc.GATE_WORKFLOW or any(
            j["name"] == lc.GATE and j.get("conclusion") == "success" for j in seen["jobs"])
        if not (excuse and gate and run.get("status") == "completed"
                and run.get("conclusion") == "success"):
            raise Full(f"{says} did not pass whole: " + "; ".join(against[:4]))
        proven = excuse[1]
    git.fetch(run["head_sha"])
    watched = [f for f in git.changed(run["head_sha"], sha) if lc.watched(f, paths)]
    other = [f for f in watched if not lc.is_document(f)]
    if other:
        raise Full(f"{len(other)} file(s) that are no documents changed since {says} "
                   f"{other[0]} the first")
    if not watched or not git.documents_only(watched, sha):
        raise Full(f"a document that a leg reads changed since {says[:-1]}")
    named = run if proven == run["id"] else api.get(f"actions/runs/{proven}")
    says = f"run {proven} on {named['head_sha'][:9]}, which this would name,"
    if (named.get("path") or "").split("@")[0] != f".github/workflows/{wf_file}":
        raise Full(f"{says} is a run of {named.get('path')}")
    since = api.get(f"compare/{named['head_sha']}...{sha}")
    if since.get("status") not in ("ahead", "identical"):
        raise Full(f"{says} is not behind main: GitHub says {since.get('status')}")
    proof = whole(api, named, wf_name)
    against = lc.proof_problems(lc.DOCUMENTS, proof, wf_name, land_read.compare_files(since))
    if against:
        raise Full(f"{says} does not hold for land_read.py: " + "; ".join(against[:4]))
    if (wf_name == lc.GATE_WORKFLOW and excuse and excuse[0] == lc.SAME_TREE
            and not (lc.pd_passed(proof) or lc.pd_passed(seen))):
        raise Full(f"{lc.PD_LEG!r} is green neither in main's run before this one nor in the run it names")
    return proof


def decide(wf_file: str, repo: str, own_run: int, event: dict, git, api,
           sha: str) -> tuple[str, dict | None, list[str]]:
    """(mode, the run that proved it as land_checks.py reads one, why). mode ''
    is a full run, and then `why` says what was missing for each of the two ways
    round it."""
    try:
        _, head = one_merge(event, git, sha)
    except Full as e:
        return "", None, [str(e)]
    why = []
    for mode, look in ((lc.SAME_TREE, lambda: same_tree(wf_file, repo, own_run, git, api, sha, head)),
                       (lc.DOCUMENTS, lambda: only_documents(wf_file, own_run, git, api, sha))):
        try:
            return mode, look(), why
        except Full as e:
            why.append(f"{mode}: {e}")
        except Exception as e:  # noqa: BLE001  an answer of a shape nobody expected
            why.append(f"{mode}: {type(e).__name__}: {e}")
    return "", None, why


def main() -> int:
    lc.utf8_stdout()
    mode, run, why = "", None, []
    try:
        wf_file = sys.argv[1]
        env = os.environ
        with open(env["GITHUB_EVENT_PATH"], encoding="utf-8") as f:
            event = json.load(f)
        event["event"] = env["GITHUB_EVENT_NAME"]
        repo = env["GITHUB_REPOSITORY"]
        mode, run, why = decide(wf_file, repo, int(env["GITHUB_RUN_ID"]), event, Git(),
                                GitHub(repo), env["GITHUB_SHA"])
    except Exception as e:  # noqa: BLE001  whatever went wrong, main is built
        mode, run, why = "", None, [f"{type(e).__name__}: {e}"]
    for w in why:
        print(f"not proven: {w}", file=sys.stderr)
    number = run["databaseId"] if mode else ""
    proof = f"{lc.PROOF_TEXT[mode]} {number}" if mode else ""
    pd = "proven" if mode and lc.pd_passed(run) else ""
    print(f"already proven: {proof}" if mode else "everything runs", file=sys.stderr)
    print(f"mode={mode}\nrun={number}\nproof={proof}\npd={pd}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
