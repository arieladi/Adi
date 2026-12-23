#!/usr/bin/env python3
"""A stand-in for `gh`, for test_land_top.py only. It answers the calls
land_top.sh, merge_stack.sh and land_read.py make from one JSON file, changes
that file as the real thing would change GitHub (a merge, a retarget, a rerun,
a dispatch), and writes every call it gets into a log, so the test can say
which calls were made, in which order, and that a dry run made no call that
changes anything.

    LAND_FAKE_STATE=<state.json> LAND_FAKE_LOG=<calls.jsonl> python -I land_fake_gh.py pr view 900 ...

The state file:

    pr          the pull request: state, isDraft, baseRefName, headRefName,
                headRefOid, mergeable, mergeCommit, statusCheckRollup, files,
                changedFiles. null: there is no such pull request, and every
                `gh pr view` fails as gh does for a number that is none
    main        main's head commit
    runs        {"ci.yml": [...], "ui.yml": [...]}: push runs on main, newest
                first, each as `gh run view` prints it. A run with "_views": k
                and "_then": {...} is as written for its first k views, then
                takes the fields of _then (a run that finishes while polled)
    proofs      runs that `gh run view` knows by id only: a pull request's, which
                a run of main names as the proof of its tree
    dispatched  workflow_dispatch runs of ui.yml on the head, newest first
    on_merge    what a merge does: "runs" to put on the merge commit;
                "head_moved": true makes the merge fail as GitHub does when
                the head is not the commit asked for
    on_retarget false: `gh pr edit --base main` changes nothing and says nothing
    on_rerun    a statusCheckRollup that replaces the pull request's after a rerun
    polls_then  [k, rollup]: the pull request's checks are as written for their
                first k reads, then rollup replaces them (checks that finish
                while polled)
    on_dispatch a run that appears among `dispatched` after `gh workflow run`
    jobs, logs, annotations   by job id, for land_read.py why
    compare     {"<base>...<head>": answer} for gh api .../compare/...
    behind      what compare/main...<sha> answers as behind_by

A call it does not know is logged with "UNKNOWN" first and exits 9: a new call
in the scripts must be taught here, never silently answered.
"""

from __future__ import annotations

import json
import os
import re
import sys

MERGE_COMMIT = "e" * 40
WRITES = (["pr", "ready"], ["pr", "edit"], ["pr", "merge"], ["pr", "close"], ["pr", "reopen"],
          ["pr", "comment"], ["run", "rerun"], ["run", "cancel"], ["workflow", "run"])


def is_write(call: list[str]) -> bool:
    """Whether a logged call would change something on GitHub."""
    if call[:2] in [list(w) for w in WRITES]:
        return True
    return call[:1] == ["api"] and any(
        x in ("-X", "--method", "-f", "-F", "--field", "--raw-field", "--input") for x in call)


def opt(args: list[str], name: str, default=None):
    return args[args.index(name) + 1] if name in args else default


def current(run: dict) -> dict:
    """A run as it is at this view; counts the view."""
    if run.get("_views", 0) > 0:
        run["_views"] -= 1
    elif "_then" in run:
        run.update(run.pop("_then"))
    return {k: v for k, v in run.items() if not k.startswith("_")}


def peek(run: dict) -> dict:
    return {k: v for k, v in run.items() if not k.startswith("_")}


def pr_view(st: dict, args: list[str]) -> tuple[int, str]:
    pr = st["pr"]
    fields = opt(args, "--json", "")
    if "statusCheckRollup" in fields.split(",") and st.get("polls_then"):
        left, then = st["polls_then"]
        if left > 0:
            st["polls_then"] = [left - 1, then]
        else:
            pr["statusCheckRollup"] = then
            del st["polls_then"]
    if "--jq" not in args:
        return 0, json.dumps({f: pr.get(f) for f in fields.split(",")})
    draft = "true" if pr.get("isDraft") else "false"
    oid = (pr.get("mergeCommit") or {}).get("oid") or ""
    answers = {
        "state,isDraft,baseRefName,headRefName,headRefOid":
            f"{pr['state']} {draft} {pr['baseRefName']} {pr['headRefName']} {pr['headRefOid']}",
        "state,isDraft,baseRefName,headRefOid":
            f"{pr['state']} {draft} {pr['baseRefName']} {pr['headRefOid']}",
        "state,baseRefName,mergeCommit": f"{pr['state']} {pr['baseRefName']} {oid}",
        "baseRefName": pr["baseRefName"],
        "mergeable": pr.get("mergeable", "MERGEABLE"),
        "state": pr["state"],
        "mergeCommit": oid,
    }
    return (0, answers[fields]) if fields in answers else (9, "")


def answer(st: dict, args: list[str]) -> tuple[int, str]:
    pr = st["pr"]
    two = args[:2]
    if pr is None and two[:1] == ["pr"]:
        return 1, ""
    if two == ["pr", "view"]:
        return pr_view(st, args)
    if two == ["pr", "ready"]:
        pr["isDraft"] = False
        return 0, ""
    if two == ["pr", "edit"]:
        if opt(args, "--base") and st.get("on_retarget", True):
            pr["baseRefName"] = opt(args, "--base")
        return 0, ""
    if two == ["pr", "merge"]:
        want = opt(args, "--match-head-commit")
        on = st.get("on_merge") or {}
        if on.get("head_moved") or (want and want != pr["headRefOid"]):
            return 1, ""
        pr["state"] = "MERGED"
        pr["mergeCommit"] = {"oid": MERGE_COMMIT}
        st["merged_into"] = pr["baseRefName"]
        if pr["baseRefName"] == "main":
            st["main"] = MERGE_COMMIT
            for wf, run in (on.get("runs") or {}).items():
                st["runs"].setdefault(wf, []).insert(0, dict(run, headSha=MERGE_COMMIT))
        return 0, ""
    if two == ["run", "list"]:
        if opt(args, "--event") == "workflow_dispatch":
            runs = [r for r in st.get("dispatched") or [] if r.get("headSha") == opt(args, "--commit")]
            return 0, (str(runs[0]["databaseId"]) if runs else "")
        runs = [peek(r) for r in st["runs"].get(opt(args, "--workflow"), [])]
        if "--commit" in args:
            runs = [r for r in runs if r["headSha"] == opt(args, "--commit")]
        keep = ("databaseId", "headSha", "status", "conclusion")
        return 0, json.dumps([{k: r.get(k) for k in keep} for r in runs[:int(opt(args, "--limit", "20"))]])
    if two == ["run", "view"]:
        for runs in [*st["runs"].values(), st.get("dispatched") or [], st.get("proofs") or []]:
            for r in runs:
                if str(r["databaseId"]) == args[2]:
                    return 0, json.dumps(current(r))
        return 1, ""
    if two == ["run", "rerun"]:
        if "on_rerun" in st:
            pr["statusCheckRollup"] = st.pop("on_rerun")
        return 0, ""
    if two == ["workflow", "run"]:
        if "on_dispatch" in st:
            st.setdefault("dispatched", []).insert(0, st.pop("on_dispatch"))
        return 0, ""
    if args[:1] == ["api"]:
        path = next((a for a in args[1:] if a.startswith("repos/")), "")
        if path.endswith("/commits/main"):
            return 0, json.dumps({"sha": st["main"], "commit": {"message": "the newest merge"}})
        if "/compare/" in path:
            key = path.split("/compare/")[1]
            if key.startswith("main...") and "--jq" in args:
                return 0, str(st.get("behind", 0))
            cmp = (st.get("compare") or {}).get(key)
            return (0, json.dumps(cmp)) if cmp is not None else (1, "")
        m = re.search(r"/actions/jobs/(\d+)(/logs)?$", path)
        if m and m.group(2):
            log = (st.get("logs") or {}).get(m.group(1))
            return (0, log) if log else (1, "")
        if m:
            job = (st.get("jobs") or {}).get(m.group(1))
            return (0, json.dumps(job)) if job else (1, "")
        m = re.search(r"/check-runs/(\d+)/annotations$", path)
        if m:
            return 0, json.dumps((st.get("annotations") or {}).get(m.group(1), []))
    return 9, ""


def main() -> int:
    args = sys.argv[1:]
    state_path, log_path = os.environ["LAND_FAKE_STATE"], os.environ["LAND_FAKE_LOG"]
    with open(state_path, encoding="utf-8") as f:
        st = json.load(f)
    rc, out = answer(st, args)
    with open(state_path, "w", encoding="utf-8") as f:
        json.dump(st, f)
    with open(log_path, "a", encoding="utf-8") as f:
        f.write(json.dumps((["UNKNOWN"] if rc == 9 else []) + args) + "\n")
    sys.stdout.buffer.write((out + ("\n" if out else "")).encode("utf-8"))
    return rc


if __name__ == "__main__":
    sys.exit(main())
