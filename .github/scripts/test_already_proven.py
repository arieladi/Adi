#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""already_proven.py's test table.

    python3 -I .github/scripts/test_already_proven.py

Small throwaway repositories with real merges, and a stand-in for GitHub's
answers. Each row is one push to main and the answer it must get; the rows that
would skip a build nobody made come first. ci.yml's `plan` runs this before it
runs the script. Needs git, bash and Python; no network, nothing from GitHub.
"""

from __future__ import annotations

import contextlib
import io
import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import already_proven as ap  # noqa: E402

lc = ap.lc
REPO = "arieladi/Adi"
CI, UI = "ci.yml", "ui.yml"
OWN = 9000                      # the push run that asks
SRC, DOC, READ = "adi_daw/src/a.cpp", "adi_daw/docs/NOTES.md", "adi_daw/docs/READ.md"
# No name of a real document: a name quoted here makes that document a build input.
FORMAT, LOG = "adi_daw/docs/format/x.md", "adi_daw/collab/a-log.md"
CI_LEGS = [lc.PLAN, *lc.HEAVY_LEGS, *lc.LIGHT_LEGS, "validators (py3.13 · ubuntu-latest)",
           "dependency provenance", lc.GATE]
UI_LEGS = [lc.GUI_PLAN, *(lc.GUI_PREFIX + s for s in ("windows-latest", "macos-latest", "ubuntu-latest")),
           lc.GUI_MEMORY]
PD = lc.PD_LEG
ENV = dict(os.environ, GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
           GIT_AUTHOR_NAME="test", GIT_AUTHOR_EMAIL="test@example.invalid",
           GIT_COMMITTER_NAME="test", GIT_COMMITTER_EMAIL="test@example.invalid")


class Repo:
    def __init__(self, folder: pathlib.Path):
        self.folder = folder
        folder.mkdir()
        self("init", "-q")
        self("checkout", "-q", "-b", "trunk")
        self.write({SRC: "int a = 1;\n", "adi_daw/src/b.cpp": "int b;\n", DOC: "notes\n", LOG: "log\n",
                    READ: "read\n", FORMAT: "format\n", "tools/list.json": "[]\n",
                    "adi_daw/CMakeLists.txt": "project(x)\n",
                    # A test that opens one document by its name.
                    "adi_daw/tests/t.cpp": 'const char* kDoc = "READ' + '.md";\n'})
        self.base = self.commit()

    def __call__(self, *args) -> str:
        p = subprocess.run(["git", "-C", str(self.folder), *args], capture_output=True, env=ENV)
        if p.returncode:
            raise RuntimeError(f"git {args}: {p.stderr.decode('utf-8', 'replace')}")
        return p.stdout.decode("utf-8").strip()

    def write(self, files: dict) -> None:
        for name, text in files.items():
            p = self.folder / name
            if text is None:
                p.unlink()
                continue
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text, encoding="utf-8", newline="\n")

    def commit(self, files: dict | None = None, on: str | None = None) -> str:
        if on:
            self("checkout", "-q", "--detach", on)
        self.write(files or {})
        self("add", "-A")
        self("commit", "-q", "--allow-empty", "-m", "x")
        return self("rev-parse", "HEAD")

    def merge(self, base: str, *heads: str, edit: dict | None = None) -> str:
        """GitHub's merge: base first, head second. edit: changed by hand in it."""
        self("checkout", "-q", "--detach", base)
        self("merge", "-q", "--no-ff", "--no-commit", *heads)
        return self.commit(edit)

    def tree(self, commit: str) -> str:
        return self("rev-parse", commit + "^{tree}")


class Api:
    """The runs GitHub would list, newest last. notices: attempt -> the notices
    on that attempt's first job. repo: where a comparison is worked out."""

    def __init__(self, *runs):
        self.all = runs
        self.repo = None

    def runs(self, wf_file, **query):
        if "head_sha" in query:
            return [r for r in self.all if r["head_sha"] == query["head_sha"] or r.get("_leaks")]
        return [r for r in self.all if r["event"] == query["event"] and r["head_branch"] == query["branch"]]

    def jobs(self, run, attempt=None):
        if run.get("_cut"):
            raise ap.Full("cut short")
        return [dict(j, id=(run["id"], attempt)) for j in run["_jobs"]]

    def compare(self, a, b):
        """GitHub's comparison: what b has that a has not, 300 files at most."""
        base = self.repo("merge-base", a, b)
        files = [f for f in self.repo("diff", "--name-only", "-z", base, b).split("\0") if f]
        return {"status": "identical" if a == b else "ahead" if base == a else
                "behind" if base == b else "diverged",
                "files": [{"filename": f} for f in files[:300]]}

    def get(self, path):
        if path.startswith("compare/"):
            return self.compare(*path[len("compare/"):].split("..."))
        if path.startswith("actions/runs/"):
            found = [r for r in self.all if r["id"] == int(path.split("/")[2])]
            if not found:
                raise ap.Full("GitHub did not answer: not found")
            return found[0]
        run_id, attempt = eval(path.split("/")[1])  # noqa: S307  the id written by jobs() above
        run = next(r for r in self.all if r["id"] == run_id)
        return [{"annotation_level": "warning", "title": "", "message": "Node.js 20 is deprecated"},
                *run["_notices"].get(attempt, [])]

    def tested_trees(self, run, plan_job):
        return ap.GitHub.tested_trees(self, run, plan_job)


def notice(tree, title=ap.NOTICE, level="notice"):
    return {"annotation_level": level, "title": title, "message": tree}


def a_run(head, tree, run=500, wf=CI, event="pull_request", conclusion="success", status="completed",
          drop=(), notices=None, extra=(), **over):
    """A pull request's run in which every leg passed, unless told otherwise.
    over: a leg's conclusion. A run without the heavy macOS legs skips the Pd leg."""
    names = [*CI_LEGS, PD] if wf == CI else UI_LEGS
    over.setdefault(PD, "skipped" if set(lc.HEAVY_LEGS) <= set(drop) else "success")
    jobs = [{"name": n, "conclusion": over.get(n, "success")} for n in names if n not in drop]
    if not any(n.startswith(lc.PROOF_PREFIX) for n, _ in extra):
        jobs.append({"name": lc.PROOF_PREFIX + ":", "conclusion": "skipped"})
    jobs += [{"name": n, "conclusion": c} for n, c in extra]
    return {"id": run, "head_sha": head, "path": f".github/workflows/{wf}", "event": event,
            "status": status, "conclusion": conclusion, "run_attempt": 1,
            "head_branch": "main" if event == "push" else "topic",
            "head_repository": {"full_name": REPO}, "_jobs": jobs,
            "_notices": {1: [notice(tree)]} if notices is None else notices}


def main_run(head, run=700, wf=CI, **kw):
    return a_run(head, "", run=run, wf=wf, event="push", **kw)


def skipped_main(head, mode, proof, run=700, wf=CI, **kw):
    """A run of main that skipped its legs, the Pd leg too, because of run `proof`."""
    legs = [*lc.HEAVY_LEGS, *lc.LIGHT_LEGS] if wf == CI else UI_LEGS[1:]
    unexpanded = "matrix.name" if wf == CI else "GUI shell / ${{ matrix.os }}"
    extra = [(unexpanded, "skipped"), (lc.proof_name(mode, proof), kw.pop("record", "success"))]
    return main_run(head, run, wf, drop=legs, extra=extra, **kw)


def push(before, **over):
    return {"event": "push", "ref": "refs/heads/main", "before": before, "forced": False,
            "created": False, "deleted": False, **over}


def rows(work: pathlib.Path):
    """label, repository, event, merge commit, api, workflow, (mode, run). A third
    False: the run named has no green Pd leg."""
    full = ("", None)
    r = Repo(work / "r")
    head = r.commit({SRC: "int a = 2;\n"}, on=r.base)
    good = r.merge(r.base, head)
    tree = r.tree(head)
    other = r.commit({"adi_daw/src/b.cpp": "int b = 2;\n"}, on=r.base)      # main moved on
    back = r.commit({"adi_daw/src/b.cpp": "int b;\n"}, on=other)            # and moved back
    ok = a_run(head, tree)

    def one(label, want, *runs, sha=good, event=None, wf=CI):
        return label, r, event or push(r("rev-parse", sha + "^1")), sha, Api(*runs), wf, want

    # --- what must never be skipped ------------------------------------------
    yield one("main changed between the test and the merge", full, ok, sha=r.merge(other, head))
    # The merge commit has the head's tree, the ends match, and yet the pull request's run
    # built something else: the head together with a change that main has since taken back.
    tested = r.tree(r.merge(other, head))
    again = r.merge(back, head)
    yield one("main changed, was tested, and changed back: the tree tested is not main's", full,
              a_run(head, tested), sha=again)
    yield one("the same, but the run was started after main changed back", ("same-tree", 500), ok, sha=again)
    yield one("main was forced back between the test and the merge", full, a_run(head, tested))
    yield one("an evil merge: a file changed by hand in the merge commit", full, ok,
              sha=r.merge(r.base, head, edit={"adi_daw/src/b.cpp": "int evil;\n"}))
    yield one("an evil merge that drops the pull request's change", full, ok,
              sha=r.merge(r.base, head, edit={SRC: "int a = 1;\n"}))
    yield one("main forced by this very push", full, ok, event=push(r.base, forced=True))
    yield one("the event does not say whether it was forced", full, ok, event=push(r.base, forced=None))
    yield one("main created by this push", full, ok, event=push("0" * 40, created=True))
    yield one("two merges in one push", full, ok, event=push(r.commit(on=r.base)))
    yield one("a commit pushed to main without a merge", full, ok, sha=head, event=push(r.base))
    third = r.commit({"adi_daw/src/c.cpp": "int c;\n"}, on=r.base)
    yield one("a merge of three", full, ok, sha=r.merge(r.base, head, third))
    yield one("a push to another branch", full, ok, event=push(r.base, ref="refs/heads/topic"))
    yield one("a pull request's own run", full, ok, event=push(r.base, event="pull_request"))
    yield one("a run started by hand on main", full, ok, event=push(r.base, event="workflow_dispatch"))
    yield one("a fork's pull request", full, dict(ok, head_repository={"full_name": "someone/Adi"}))
    yield one("a fork that has since been deleted", full, dict(ok, head_repository=None))
    yield one("a run of another workflow on the same commit", full,
              dict(ok, path=".github/workflows/driver-build.yml"))
    yield one("a run of the GUI workflow only", full, a_run(head, tree, wf=UI))
    yield one("a green run on another commit", full, dict(a_run(other, tree), _leaks=True))
    yield one("a push run on the head, not the pull request's", full, a_run(head, tree, event="push"))

    # --- a run that is missing, red, cancelled or incomplete -------------------
    yield one("no run at all", full)
    yield one("the run failed", full, a_run(head, tree, conclusion="failure", **{lc.GATE: "failure"}))
    yield one("the run was cancelled", full, a_run(head, tree, conclusion="cancelled"))
    yield one("the run is still going, or is being rerun", full,
              a_run(head, tree, status="in_progress", conclusion=None))
    yield one("a newer red run hides an older green one", full, ok,
              a_run(head, tree, run=600, conclusion="failure", **{lc.LIGHT_LEGS[0]: "failure"}))
    yield one("a newer run without the label hides an older one with it", full, ok,
              a_run(head, tree, run=600, drop=lc.HEAVY_LEGS))
    yield one("the gate is green and both heavy macOS legs are missing", full,
              a_run(head, tree, drop=lc.HEAVY_LEGS))
    yield one("one heavy macOS leg is missing", full, a_run(head, tree, drop=lc.HEAVY_LEGS[1:]))
    yield one("a heavy macOS leg was skipped", full, a_run(head, tree, **{lc.HEAVY_LEGS[0]: "skipped"}))
    yield one("a light leg was skipped", full, a_run(head, tree, **{lc.LIGHT_LEGS[0]: "skipped"}))
    # Windows is two legs since 26 December, each half of the suites: one half alone proves nothing.
    win = [n for n in lc.LIGHT_LEGS if n.startswith("windows ")]
    yield one("one half of the Windows suites was skipped", full, a_run(head, tree, **{win[1]: "skipped"}))
    yield one("one half of the Windows suites is missing", full, a_run(head, tree, drop=win[:1]))
    yield one("a leg nobody listed here was skipped", full, a_run(head, tree, extra=[("a new leg", "skipped")]))
    yield one("a skipped leg whose name only begins like the Pd leg's", full,
              a_run(head, tree, extra=[(PD + " again", "skipped")]))
    yield one("a skipped job whose name only begins like the proof's", full,
              a_run(head, tree, extra=[(lc.PROOF_PREFIX + " bogus", "skipped"), (lc.PROOF_PREFIX + ":", "skipped")]))
    yield one("a skipped job named like the Pd leg in the GUI workflow", full,
              a_run(head, tree, wf=UI, extra=[(PD, "skipped")]), wf=UI)
    yield one("a leg was cancelled though the run says success", full,
              a_run(head, tree, **{"dependency provenance": "cancelled"}))
    yield one("no gate", full, a_run(head, tree, drop=(lc.GATE,)))
    yield one("the gate failed though the run says success", full, a_run(head, tree, **{lc.GATE: "failure"}))
    yield one("a run of documents alone", full,
              a_run(head, tree, drop=[*lc.HEAVY_LEGS, *lc.LIGHT_LEGS], extra=[("matrix.name", "skipped")]))
    yield one("the run wrote down no tree", full, a_run(head, tree, notices={}))
    yield one("the run wrote down two trees", full,
              a_run(head, tree, notices={1: [notice(tree), notice("f" * 40)]}))
    yield one("another notice, or a warning, is not the record", full,
              a_run(head, tree, notices={1: [notice(tree, title="tree"), notice(tree, level="warning")]}))
    yield one("the list of jobs was cut short", full, dict(ok, _cut=True))
    yield one("an answer of an unknown shape", full, {"id": 500, "path": ok["path"]})
    yield one("only a run newer than this one", full, a_run(head, tree, run=OWN + 1))

    # --- what may be skipped ---------------------------------------------------
    def closed_pr(run=800, wf=CI):
        plan_job = lc.PLAN if wf == CI else lc.GUI_PLAN
        tail = lc.GATE if wf == CI else "GUI shell / ${{ matrix.os }}"
        return {"id": run, "head_sha": head, "path": f".github/workflows/{wf}",
                "event": "pull_request", "status": "completed", "conclusion": "skipped",
                "run_attempt": 1, "head_branch": "topic",
                "head_repository": {"full_name": REPO},
                "_jobs": [{"name": plan_job, "conclusion": "skipped"},
                          {"name": tail, "conclusion": "skipped"}],
                "_notices": {}}

    yield one("the pull request's run proved this tree", ("same-tree", 500), ok)
    yield one("a pull request's skipped close run does not hide its green run",
              ("same-tree", 500), ok, closed_pr())
    yield one("the GUI workflow: a skipped close run does not hide its green run",
              ("same-tree", 500), a_run(head, tree, wf=UI), closed_pr(wf=UI), wf=UI)
    yield one("only a skipped close run with no green run behind it", full, closed_pr())
    for label, change in (
        ("a queued close", {"status": "queued", "conclusion": None}),
        ("a cancelled close", {"conclusion": "cancelled"}),
        ("a fork's skipped run", {"head_repository": {"full_name": "fork/repo"}}),
        ("a skipped dispatch", {"event": "workflow_dispatch"}),
        ("no jobs listed", {"_jobs": []}),
        ("a skipped plan only", {"_jobs": closed_pr()["_jobs"][:1]}),
        ("a skipped gate only", {"_jobs": closed_pr()["_jobs"][1:]}),
        ("another job pending", {"_jobs": closed_pr()["_jobs"] + [{"name": "pending"}]}),
    ):
        yield one(label + " still hides older proof", full, ok, dict(closed_pr(), **change))
    yield one("a skipped close run above a newer red run still hides an older green one",
              full, ok, a_run(head, tree, run=600, conclusion="failure", **{lc.LIGHT_LEGS[0]: "failure"}),
              closed_pr())
    yield one("a skipped close run above a newer light run still hides an older full one",
              full, ok, a_run(head, tree, run=600, drop=lc.HEAVY_LEGS), closed_pr())
    yield one("an older red run behind the green one", ("same-tree", 600),
              a_run(head, tree, conclusion="failure"), a_run(head, tree, run=600))
    yield one("the run was rerun: only its first attempt has the notice", ("same-tree", 500), dict(ok, run_attempt=3))
    yield one("the run was started by hand on the head", ("same-tree", 500), a_run(head, tree, event="workflow_dispatch"))
    yield one("the GUI workflow: three shells and memory check passed", ("same-tree", 500), a_run(head, tree, wf=UI), wf=UI)
    yield one("the GUI workflow: two shells", full, a_run(head, tree, wf=UI, drop=UI_LEGS[3:4]), wf=UI)
    yield one("the GUI workflow: no memory check", full, a_run(head, tree, wf=UI, drop=[lc.GUI_MEMORY]), wf=UI)
    yield one("the GUI workflow: memory check skipped", full,
              a_run(head, tree, wf=UI, **{lc.GUI_MEMORY: "skipped"}), wf=UI)
    yield one("the GUI workflow: a shell skipped", full, a_run(head, tree, wf=UI, **{UI_LEGS[1]: "skipped"}), wf=UI)
    yield one("the GUI workflow: only a run of the main workflow", full, ok, wf=UI)
    below = r.commit({"adi_daw/src/below.cpp": "int below;\n"}, on=r.base)
    top = r.commit({SRC: "int a = 3;\n"}, on=below)
    yield one("a stack top tested on the branch it stands on", ("same-tree", 500),
              a_run(top, r.tree(top)), sha=r.merge(r.base, top))
    below2 = r.commit({"adi_daw/src/below.cpp": "int below = 2;\n"}, on=below)
    yield one("a stack top tested on a branch that moved after it", full,
              a_run(top, r.tree(r.merge(below2, top))), sha=r.merge(r.base, top))

    # --- the Pd leg at 64 bits, in a pull request's full run since 24 December ----
    # A run without it still proves the rest, and main builds that one leg.
    owed, old = ("same-tree", 500, False), {PD: "skipped"}
    yield one("a full run from before the change: the Pd leg skipped", owed, a_run(head, tree, **old))
    yield one("a full run without a Pd leg at all", owed, a_run(head, tree, drop=(PD,)))
    yield one("a leg whose name only begins like the Pd leg's is another leg", owed,
              a_run(head, tree, drop=(PD,), extra=[(PD + " again", "success")]))
    yield one("a run started by hand, its Pd leg skipped", owed, a_run(head, tree, event="workflow_dispatch", **old))
    yield one("an older run had the Pd leg, the newest full one has not", ("same-tree", 600, False),
              ok, a_run(head, tree, run=600, **old))
    yield one("the Pd leg failed", full, a_run(head, tree, conclusion="failure", **{PD: "failure", lc.GATE: "failure"}))
    yield one("the Pd leg failed though the run says success", full, a_run(head, tree, **{PD: "failure"}))
    yield one("the Pd leg was cancelled though the run says success", full, a_run(head, tree, **{PD: "cancelled"}))
    yield one("the Pd leg ended with no conclusion", full, a_run(head, tree, **{PD: None}))
    light = a_run(head, tree, drop=lc.HEAVY_LEGS)
    yield one("the label given late: the newest run is still the light one", full, light)
    yield one("the label given late, and the light run run again", full, dict(light, run_attempt=2))
    yield one("the label given late, then a full run on the same head", ("same-tree", 600),
              light, a_run(head, tree, run=600))

    # --- documents alone ---------------------------------------------------------
    def docs(label, want, files, *runs, base=r.base, wf=CI):
        m = r.merge(base, r.commit(files, on=base))
        return label, r, push(base), m, Api(*runs), wf, want

    note = {DOC: "more notes\n"}
    green, by = main_run(r.base), "documents"
    yield docs("documents alone after a green run of main", (by, 700), note, green)
    yield docs("a log and a file neither workflow watches beside them", (by, 700),
               {**note, LOG: "more\n", "tools/list.json": "[1]\n"}, green)
    yield docs("a document that a test opens by name", full, {READ: "more\n"}, green)
    yield docs("a document that a test opens by name, deleted", full, {READ: None}, green)
    yield docs("a document in docs/format, which tests open as a folder", full, {FORMAT: "more\n"}, green)
    yield docs("a document and a source file", full, {**note, SRC: "int a = 9;\n"}, green)
    yield docs("a source file renamed to a document", full, {"adi_daw/src/b.cpp": None, "adi_daw/docs/B.md": "int b;\n"}, green)
    yield docs("Markdown outside docs and collab", full, {"adi_daw/src/NOTES.md": "x\n"}, green)
    yield docs("documents after a red run of main", full, note, main_run(r.base, conclusion="failure"))
    yield docs("documents after a run of main that was replaced while it waited", full, note,
               main_run(r.commit(on=r.base), run=690), main_run(r.base, conclusion="cancelled"))
    yield docs("documents while main's run before is still going", full, note,
               main_run(r.base, status="in_progress", conclusion=None))
    yield docs("documents, and main has no earlier run", full, note)
    yield docs("documents after a run of main without its Pd leg", full, note, main_run(r.base, **{PD: "skipped"}))
    code = r.commit({SRC: "int a = 7;\n"}, on=r.base)
    yield docs("documents, but code came in since the last run of main", full, note, green, base=code)
    # The pull request's run that main's run names, and an older run of main that it names.
    first, older = a_run(r.base, r.tree(r.base)), main_run(r.base, run=500)
    yield docs("documents after a main that rested on a pull request's run", (by, 500), note,
               first, skipped_main(r.base, lc.SAME_TREE, 500))
    yield docs("documents after documents: the run named is the one that built", (by, 500), note,
               older, skipped_main(r.base, lc.DOCUMENTS, 500))
    # Main leaves the Pd leg out after documents: one of the two runs before must have built it.
    was = a_run(r.base, r.tree(r.base), **old)
    yield docs("documents after a main that built the Pd leg its pull request's run lacked", (by, 500, False), note,
               was, skipped_main(r.base, lc.SAME_TREE, 500, **{PD: "success"}))
    yield docs("documents after documents after such a main", (by, 500, False), note,
               was, skipped_main(r.base, lc.DOCUMENTS, 500))
    yield docs("documents after a same-tree landing whose Pd leg nobody built", full, note,
               was, skipped_main(r.base, lc.SAME_TREE, 500))
    yield docs("documents after a main whose own Pd leg failed", full, note,
               was, skipped_main(r.base, lc.SAME_TREE, 500, conclusion="failure", **{PD: "failure"}))
    yield docs("documents after a main that rested on a run whose Pd leg is red now", full, note,
               dict(a_run(r.base, r.tree(r.base), **{PD: "failure"}), conclusion="failure"),
               skipped_main(r.base, lc.SAME_TREE, 500))
    yield docs("documents after a main that skipped its legs and said nothing", full, note,
               skipped_main(r.base, lc.SAME_TREE, 500, record="skipped"))
    yield docs("documents after a main whose gate did not pass", full, note,
               skipped_main(r.base, lc.SAME_TREE, 500, **{lc.GATE: "skipped"}))
    yield docs("the GUI workflow: documents after a green run", (by, 700), note, main_run(r.base, wf=UI), wf=UI)
    yield docs("the GUI workflow: documents after a run that rested on another", (by, 500), note,
               a_run(r.base, r.tree(r.base), wf=UI), skipped_main(r.base, lc.SAME_TREE, 500, wf=UI), wf=UI)
    yield docs("the GUI workflow: documents after a red run", full, note,
               main_run(r.base, wf=UI, conclusion="failure"), wf=UI)
    # --- the run named must hold for land_read.py too -----------------------------
    # It reads the run that is NAMED again, and GitHub's comparison with it, which lists 300 files
    # at most. A skip it refuses leaves main red, and a rerun would decide the same again.
    def logs(n):
        return {f"adi_daw/collab/log{i}.txt": "x\n" for i in range(n)}

    yield docs("documents, 299 files since the run named", (by, 700), {**note, **logs(298)}, green)
    yield docs("documents, 300 files since the run named: GitHub's list may be cut", full,
               {**note, **logs(299)}, green)
    late = r.merge(r.base, r.commit(logs(299), on=r.base))
    yield docs("one document, and 300 files since the OLDER run that is named", full, note,
               older, skipped_main(late, lc.DOCUMENTS, 500), base=late)
    side = r.commit(on=r.base)
    yield docs("main was forced back past the commit of the run named", full, note,
               main_run(side, run=500), skipped_main(r.base, lc.DOCUMENTS, 500))
    yield docs("the run named was run again and is red now", full, note,
               main_run(r.base, run=500, conclusion="failure", **{lc.LIGHT_LEGS[0]: "failure"}),
               skipped_main(r.base, lc.DOCUMENTS, 500))
    yield docs("the run named is being run again", full, note,
               main_run(r.base, run=500, status="in_progress", conclusion=None),
               skipped_main(r.base, lc.DOCUMENTS, 500))
    yield docs("the run named is gone", full, note, skipped_main(r.base, lc.DOCUMENTS, 500))
    yield docs("the run named belongs to the other workflow", full, note,
               main_run(r.base, run=500, wf=UI), skipped_main(r.base, lc.DOCUMENTS, 500))

    # --- the second look's other cases, 23 December -------------------------------
    for name in ("\u00e4 b.md", "-x.md", "RE AD.md"):
        yield docs(f"a document with an odd name: {ascii(name)}", (by, 700), {f"adi_daw/docs/{name}": "x\n"}, green)
    yield docs("an ending in capitals is no document", full, {"adi_daw/docs/a.MD": "x\n"}, green)
    yield docs("documents after a red run of a code push, a green run behind it", full, note,
               green, main_run(code, run=710, conclusion="failure"), base=code)
    named = r.commit({"adi_daw/tools/x.sh": "cat adi_daw/docs/NOTES" + ".md\n"}, on=r.base)
    yield docs("a document that a script names without quotes", full, note, main_run(named), base=named)

    # The pull request's run of documents alone built nothing, so only the second way is open.
    m = r.merge(r.base, r.commit(note, on=r.base))
    pr = a_run(r("rev-parse", m + "^2"), r.tree(m), drop=[*lc.HEAVY_LEGS, *lc.LIGHT_LEGS],
               extra=[("matrix.name", "skipped")])
    yield ("documents: the pull request's own run built nothing, main's before it did", r, push(r.base), m,
           Api(pr, green), CI, (by, 700))


def printed(work: pathlib.Path, run: dict | None = None) -> tuple[int, str]:
    """main()'s exit code and lines for GITHUB_OUTPUT: with nothing it needs in the
    environment, or with a decide() that finds `run` to have proved the tree."""
    keep, argv, decide, out = dict(os.environ), sys.argv, ap.decide, io.StringIO()
    for k in ("GITHUB_EVENT_PATH", "GITHUB_EVENT_NAME", "GITHUB_SHA"):
        os.environ.pop(k, None)
    if run:
        (work / "event.json").write_text("{}", encoding="utf-8")
        os.environ.update(GITHUB_EVENT_PATH=str(work / "event.json"), GITHUB_EVENT_NAME="push", GITHUB_SHA="f" * 40,
                          GITHUB_REPOSITORY=REPO, GITHUB_RUN_ID=str(OWN))
        ap.decide = lambda *a: (lc.SAME_TREE, run, [])
    sys.argv = ["already_proven.py", CI]
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            return ap.main(), out.getvalue()
    finally:
        sys.argv, ap.decide = argv, decide
        os.environ.clear()
        os.environ.update(keep)


def command_line(work: pathlib.Path) -> list[tuple[str, bool]]:
    names = [lc.proof_name(m, 12) for m in lc.PROOF_TEXT]
    lines = "mode=same-tree\nrun=12\nproof=same tree as run 12\npd="
    return [
        ("an error of the script itself is a full run", printed(work) == (0, "mode=\nrun=\nproof=\npd=\n")),
        *((f"what plan reads when the Pd leg of the run named is {c}",
           printed(work, {"databaseId": 12, "jobs": [{"name": PD, "conclusion": c}]}) == (0, f"{lines}{word}\n"))
          for c, word in (("success", "proven"), ("skipped", ""))),
        ("the job's name is read back as it was written",
         [lc.recorded_proof({"jobs": [{"name": n, "conclusion": "success"}]}) for n in names]
         == [(m, 12) for m in lc.PROOF_TEXT]),
    ]


def main() -> int:
    lc.utf8_stdout()
    fails = ran = skips = 0
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as work:
        for label, repo, event, sha, api, wf, want in rows(pathlib.Path(work)):
            api.repo = repo
            with contextlib.redirect_stderr(io.StringIO()):
                mode, run, why = ap.decide(wf, REPO, OWN, event, ap.Git(repo.folder), api, sha)
            got = (mode, run and run["databaseId"], bool(run) and lc.pd_passed(run))
            want = (*want, wf == CI and bool(want[0]))[:3]      # ui.yml's runs have no Pd leg
            good = got == want and bool(mode or why)
            ran, fails, skips = ran + 1, fails + (not good), skips + bool(mode)
            reason = "" if mode else " | " + "; ".join(why)
            print(f"  {'ok  ' if good else 'FAIL'}  {label}: {mode or 'everything runs'}"
                  f"{f' (run {got[1]})' if run else ''}" + ("" if good else f" (got {got}, wanted {want}){reason}"))
            if "-v" in sys.argv:
                print(f"            {reason}")
        for label, good in command_line(pathlib.Path(work)):
            ran, fails = ran + 1, fails + (not good)
            print(f"  {'ok  ' if good else 'FAIL'}  {label}")
    if ran < ROWS_AT_LEAST:
        print(f"  FAIL  only {ran} rows ran; there were {ROWS_AT_LEAST} on 24 December")
        fails += 1
    print(f"\n{'FAILED' if fails else 'PASS'} -- {ran} rows, {skips} of them skip legs, {fails} wrong")
    return 1 if fails else 0


ROWS_AT_LEAST = 109


if __name__ == "__main__":
    sys.exit(main())
