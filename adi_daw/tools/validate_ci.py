#!/usr/bin/env python3
"""Check that CI steps live in the job that can actually run them.

    python3 adi_daw/tools/validate_ci.py

This exists because of a specific defect, and the defect is the kind that only
CI can catch and only after a push. A step was appended to ci.yml by anchoring
on "the next top-level key", on the assumption that the key after `juce:` was
something else -- but `juce:` is the LAST job in the file, so the step landed in
`provenance:`, which never builds JUCE. It failed with "adi_vst3_probe was
built but cannot be found", which is true and useless: nothing in that job had
built it.

Check 5 guards the `gate` job (2026-11-19): land_top.sh lands a pull request
on that one check, so the gate must need every other job in the file.

Checks 6 to 8 are the landing rules of 30 November. Eight test suites had been
registered with add_test and run by no standing check, for weeks, and nothing
said so:

  6  every registered test is selected by a standing check, or stands in
     NOT_SELECTED below with its reason (since 26 December it reads one -I,
     the suites in two halves: split_problem below);
  7  a ctest step fails when its filter finds no test, and a filtered step
     counts what it found, with literal counts checked against CMake;
  8  the steps after a red test step still run, every job of both workflows has
     a time limit, the landing tools' own tests run, and a change to those tools
     or to the parity sheets starts the run.

Check 9 is the second look of 23 December: main skips its legs when a pull
request's run passed every JOB (.github/scripts/already_proven.py). It cannot
see a step inside a green job that asked for the event and skipped itself, so
such a step would run neither there nor on main. Which event started the run may
be asked only in a job's own `if:`, in `concurrency`, and in the first job.

Check 10 is of 24 December: the gate passes a skipped job only when the first
job ordered that skip (its output `skips`), and every other job still decides by
its own `if:`. The two must say the same, or an ordinary run turns red, or a job
skipped by accident passes. So every kind of run in KINDS is played through: the
conditions are worked out as GitHub does, the first job's script and the gate's
own run on the answers, and the gate must pass that run and no other.

Check 11 keeps the separate window memory check on full runs of ui.yml.
The ordinary UI builds would still select its tests if that job disappeared.

WHAT CHECK 6 CANNOT SEE. It reads the CMake files as text; it does not run
CMake. So:

  - It does not know the system. A test registered only on Windows counts as
    selected when any step names it, on any runner. A step's own `if:` is not
    read either. The count written beside each filter is what catches a test
    missing on one system, and only when the workflow runs.
  - A condition it cannot decide (TARGET, a found program, a compiler) counts
    as "may hold". Two kinds are decided. The ADI_ options: from their
    defaults, from an unconditional set() in the CMake files, and from the -D
    options of the step that configures the build folder. And EXISTS on a
    folder of third_party/: false when tools/fetch_external.sh has no row for
    that folder, since no runner can then have it.
  - It does not know which targets a step builds. A filter that names a test
    whose program was never built fails in the workflow, not here.
  - A check inside a test program that is compiled out (#if), or that runs
    only with an argument no add_test passes, is invisible: this reads test
    names, not what a test does.
  - A test registered from a function that takes arguments, or in a loop whose
    items are not written out, cannot be read. That is reported as a failure
    (so it cannot hide), not skipped.

No yaml module: macOS ships python3 without PyYAML and this script IS part of
the definition of done. Indentation parsing is enough for the questions asked.
"""

from __future__ import annotations

import contextlib
import io
import json
import os
import pathlib
import re
import shlex
import sys
import textwrap

HERE = pathlib.Path(__file__).resolve().parent
ADI = HERE.parent
WORKFLOWS = ADI.parent / ".github" / "workflows"
CI = WORKFLOWS / "ci.yml"
UI = WORKFLOWS / "ui.yml"

# The workflows that run on every pull request and on every push to main. A
# workflow started only by hand (mac-probe.yml) is not a standing check.
STANDING = (CI, UI)

JOB = re.compile(r"^  ([A-Za-z0-9_-]+):\s*$")
STEP = re.compile(r"^      - (?:name|uses):\s*(.+?)\s*$")

# ---------------------------------------------------------------------------
# Check 6's list: every test registered with add_test that NO standing check
# selects, each with its reason. A test not listed here and selected nowhere
# fails the check; so does a line here whose test is selected after all, or is
# gone. To retire a line, make a step run the test, then delete the line.
# ---------------------------------------------------------------------------
NOT_SELECTED = {
    "adi_ui_appearance_settings_tests":
        "adi_ui_shell_tests run with --appearance-settings-only: the full run of "
        "adi_ui_shell_tests, which ui.yml selects, calls the same checks",
    "adi_loudness_oracle_tests":
        "registered only when third_party/libebur128 exists, and tools/fetch_external.sh "
        "has no row for it: no leg can build it (the loudness outside references are owed)",
    "adi_airwindows_tests":
        "registered in plugins/, a CMake project of its own: ci.yml builds one suite "
        "from it to render through and runs no ctest there (the plug-in folder's own "
        "tests are owed)",
    "adi_rmsc_tests":
        "registered in plugins/, a CMake project of its own: no workflow configures it "
        "with tests (the plug-in folder's own tests are owed)",
    "adi_warp_candidate_tests":
        "registered in tools/warp_bench, a diagnostic CMake project of its own that no "
        "workflow configures",
}


# ---------------------------------------------------------------------------
# Reading a workflow
# ---------------------------------------------------------------------------

def parse_jobs(path: pathlib.Path) -> dict[str, list[tuple[str, list[str]]]]:
    """job -> [(step name, the step's lines)]. Lines between two steps,
    comments included, belong to the step above them."""
    jobs: dict[str, list[tuple[str, list[str]]]] = {}
    job = None
    step = None
    in_jobs = False
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("jobs:"):
            in_jobs = True
            continue
        if not in_jobs:
            continue
        m = JOB.match(line)
        if m:
            job = m.group(1)
            jobs.setdefault(job, [])
            step = None
            continue
        if job is None:
            continue
        m = STEP.match(line)
        if m:
            step = (m.group(1), [])
            jobs[job].append(step)
            continue
        if step is not None:
            step[1].append(line)
    return jobs


# What tells a run which event, or which branch, started it. Each name also
# stands for the longer ones that begin with it (ref_name, ref_type, event_path).
EVENT = re.compile(r"event_name|github(?:\.|\[\s*['\"]+)(?:event|ref|base_ref|head_ref|workflow_ref)"
                   r"|toJSON\(\s*github\s*\)"
                   r"|GITHUB_(?:EVENT|REF|BASE_REF|HEAD_REF|WORKFLOW_REF)", re.I)


def event_asked(text: str) -> list[tuple[int, str]]:
    """The lines (number, text) that ask for the event outside a job's own
    `if:`, `concurrency` and the first job. Comment lines are not read."""
    found, top, first, job, key = [], "", None, None, ""
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if m := re.match(r"([A-Za-z0-9_-]+):", line):
            top, job, key = m.group(1), None, m.group(1)
        elif top == "jobs" and (m := JOB.match(line)):
            job, key = m.group(1), ""
            first = first or job
        elif job and (m := re.match(r"    ([A-Za-z0-9_-]+):", line)):
            key = m.group(1)
        if EVENT.search(line) and key not in ("if", "concurrency") and (job is None or job != first):
            found.append((number, line.strip()))
    return found


def shell_commands(lines: list[str]) -> list[str]:
    """A step's lines as whole commands: comment lines dropped, lines ending
    in a backslash joined to the next."""
    out: list[str] = []
    cur = ""
    for raw in lines:
        s = raw.strip()
        if s.startswith("#"):
            continue
        if s.endswith("\\"):
            cur += s[:-1] + " "
            continue
        cur += s
        if cur:
            out.append(cur)
        cur = ""
    if cur:
        out.append(cur)
    return out


def words_after(command: str, word: str) -> list[str] | None:
    """The shell words that follow `word` in a command, up to a pipe. None when
    the command does not hold the word, or cannot be split."""
    m = re.search(r"(?:^|[\s(])" + re.escape(word) + r"\s+(.*)$", command)
    if not m:
        return None
    try:
        toks = shlex.split(m.group(1), posix=True)
    except ValueError:
        return ["<unreadable>"]
    out = []
    for t in toks:
        if t in ("|", "||", "&&", ";"):
            break
        out.append(t)
    return out


# The measured Windows pair counts as a full selection only with its
# planning and verification steps. CTest itself must see the two disjoint
# lists both before the build and after it, including unmeasured new tests.
def split_problem(where: str, workflow_text: str, step_text: str, ct: list[str]) -> str | None:
    i = ct.index("--tests-from-file")
    path = ct[i + 1] if i + 1 < len(ct) else ""
    if path != "$PWD/adi_daw/build/ci-tests-$PART.txt" or "-N" in ct or "--show-only" in ct:
        return f"{where}: unknown CTest test-list selection {path!r}"
    required = 'PART: ${{ matrix.part }}'
    verify = 'python3 adi_daw/tools/windows_test_parts.py verify adi_daw/build "$PART"'
    build_step = workflow_text.split("      - name: Build\n", 1)[-1].split("      - name: adi_tests", 1)[0]
    lacks = []
    if required not in step_text or required not in build_step:
        lacks.append("matrix.part in both steps")
    if verify not in step_text.split("--tests-from-file", 1)[0]:
        lacks.append("CTest coverage verification before the test run")
    if ('python3 adi_daw/tools/windows_test_parts.py plan adi_daw/build "$PART"' not in build_step
            or 'mapfile -t targets < "adi_daw/build/ci-targets-$PART.txt"' not in build_step
            or '--target "${targets[@]}"' not in build_step):
        lacks.append("building the planned targets")
    parts = re.findall(r'"part":\s*"([^"]*)"', workflow_text)
    if sorted(parts) != ["1", "2"]:
        lacks.append(f"exactly the two Windows legs, found {parts}")
    if "python adi_daw/tools/test_windows_test_parts.py" not in workflow_text:
        lacks.append("partition regression tests")
    if lacks:
        return f"{where}: measured halves lack " + ", ".join(lacks)
    return None


class CtestRun:
    def __init__(self, workflow, job, step, directory, regex, listing, words, text):
        self.workflow, self.job, self.step = workflow, job, step
        self.directory, self.regex, self.listing = directory, regex, listing
        self.words, self.text = words, text

    @property
    def where(self) -> str:
        return f"{self.workflow} job '{self.job}' step '{self.step}'"


def workflow_ctests(path: pathlib.Path, problems: list[str]):
    """Every ctest command of a workflow, and per (job, build folder) the ADI_
    options its configure step passes: True, False, or None when the step
    writes both or takes the value from a variable."""
    runs: list[CtestRun] = []
    configs: dict[tuple[str, str], dict[str, bool | None]] = {}
    workflow_text = path.read_text(encoding="utf-8")
    for job, steps in parse_jobs(path).items():
        for name, lines in steps:
            text = "\n".join(lines)
            for command in shell_commands(lines):
                cm = words_after(command, "cmake")
                if cm and "-S" in cm and "-B" in cm and cm[cm.index("-S") + 1] == "adi_daw":
                    folder = cm[cm.index("-B") + 1]
                    opts: dict[str, bool | None] = {}
                    script = "\n".join(shell_commands(lines))
                    for key, val in re.findall(r"-D(ADI_[A-Z0-9_]+)=([^\s\"']+)", script):
                        v = True if val.upper() in ("ON", "TRUE", "1") else \
                            False if val.upper() in ("OFF", "FALSE", "0") else None
                        opts[key] = v if key not in opts or opts[key] == v else None
                    for key in re.findall(r"-D(ADI_[A-Z0-9_]+)=[\"']", script):
                        opts[key] = None
                    configs[(job, folder)] = opts
                ct = words_after(command, "ctest")
                if ct is None or "--test-dir" not in ct:
                    continue
                where = f"{path.name} job '{job}' step '{name}'"
                for unread in ("-I", "--tests-information", "--exclude-from-file", "-E", "--exclude-regex", "-L", "--label-regex", "-LE",
                               "--label-exclude", "-FA", "-FS", "-FC"):
                    if unread in ct:
                        problems.append(f"{where}: ctest {unread} is a selection check [6] does "
                                        f"not read -- teach it, or select by -R")
                if "--tests-from-file" in ct:
                    p = split_problem(where, workflow_text, text, ct)
                    if p:
                        problems.append(p)
                regex = None
                for flag in ("-R", "--tests-regex"):
                    if flag in ct:
                        regex = ct[ct.index(flag) + 1]
                if regex is not None and regex.startswith("$"):
                    var = regex.strip("${}")
                    m = re.search(r"^\s*" + re.escape(var) + r"='([^']*)'\s*$", text, re.M)
                    if not m:
                        problems.append(f"{where}: the filter is ${var}, and the step does not "
                                        f"set it as {var}='...' on a line of its own")
                        continue
                    regex = m.group(1)
                runs.append(CtestRun(path.name, job, name, ct[ct.index("--test-dir") + 1],
                                     regex, "-N" in ct or "--show-only" in ct, ct, text))
    return runs, configs


# ---------------------------------------------------------------------------
# Reading the CMake files
# ---------------------------------------------------------------------------

def cmake_commands(text: str) -> list[tuple[int, str, list[str]]]:
    """Every command of a CMake file as (line, lowercased name, arguments).
    Comments go, a quoted argument keeps its text, and a nested ( ) stays in
    the list as "(" and ")" arguments, which is what if() needs."""
    out = []
    i, n, line = 0, len(text), 1
    while i < n:
        c = text[i]
        if c == "\n":
            line += 1
            i += 1
        elif c == "#":
            m = re.match(r"#\[(=*)\[", text[i:i + 16])
            if m:
                end = text.find("]" + m.group(1) + "]", i)
                end = n if end < 0 else end + len(m.group(1)) + 2
                line += text.count("\n", i, end)
                i = end
            else:
                while i < n and text[i] != "\n":
                    i += 1
        elif c.isalpha() or c == "_":
            m = re.match(r"[A-Za-z_][A-Za-z0-9_]*", text[i:i + 200])
            name = m.group(0)
            j = i + len(name)
            while j < n and text[j] in " \t":
                j += 1
            if j >= n or text[j] != "(":
                i += len(name)
                continue
            start_line = line
            args: list[str] = []
            depth, j = 1, j + 1
            cur = None
            while j < n and depth:
                ch = text[j]
                if ch == '"':
                    k = j + 1
                    while k < n and text[k] != '"':
                        k += 2 if text[k] == "\\" else 1
                    args.append((cur or "") + text[j + 1:k])
                    cur = None
                    line += text.count("\n", j, k)
                    j = k + 1
                    continue
                if ch == "#":
                    while j < n and text[j] != "\n":
                        j += 1
                    continue
                if ch in " \t\r\n;":
                    if cur is not None:
                        args.append(cur)
                        cur = None
                    if ch == "\n":
                        line += 1
                    j += 1
                    continue
                if ch in "()":
                    if cur is not None:
                        args.append(cur)
                        cur = None
                    depth += 1 if ch == "(" else -1
                    if depth:
                        args.append(ch)
                    j += 1
                    continue
                cur = (cur or "") + ch
                j += 1
            if cur is not None:
                args.append(cur)
            out.append((start_line, name.lower(), args))
            i = j
        else:
            i += 1
    return out


VAR = re.compile(r"\$\{([A-Za-z0-9_]+)\}")
TRUE_WORDS = {"ON", "TRUE", "YES", "1", "Y"}
FALSE_WORDS = {"OFF", "FALSE", "NO", "0", "N", "IGNORE", "NOTFOUND", ""}


class Tree:
    """Walks the CMake files from the root list file, through include() and
    add_subdirectory(), and records every add_test with the conditions around
    it. A condition frame is an if-branch, ([the earlier branches' conditions],
    this branch's condition or None for else), or ("not-all", frames): the rest
    of a file after a return() that sits inside those frames."""

    def __init__(self, root: pathlib.Path):
        self.root = root.resolve()
        self.tests: dict[str, list[tuple[str, list]]] = {}   # name -> [(where, frames)]
        self.unread: list[str] = []
        self.options: dict[str, bool] = {}     # option() defaults
        self.forced: dict[str, bool] = {}      # unconditional set(NAME ON|OFF)
        self.functions: dict[str, tuple] = {}
        self.visited_dirs: set[pathlib.Path] = set()
        self.reached: set[pathlib.Path] = set()
        self.active: set[str] = set()          # the functions being walked now

    def registers(self, name: str, seen: set) -> bool:
        """Whether a call of this function or macro can reach an add_test: one
        in its own body, or in the body of a function it calls, however deep.
        Reading the body alone missed a helper that registers through a second
        helper."""
        if name in seen or name not in self.functions:
            return False
        seen.add(name)
        return any(c[1] == "add_test" or self.registers(c[1], seen) for c in self.functions[name][1])

    def expand(self, s: str, scopes: list[dict[str, str]]) -> str:
        for _ in range(8):
            def sub(m):
                for scope in reversed(scopes):
                    if m.group(1) in scope:
                        return scope[m.group(1)]
                return m.group(0)
            t = VAR.sub(sub, s)
            if t == s:
                break
            s = t
        return s

    def inside(self, p: pathlib.Path) -> bool:
        try:
            rel = p.resolve().relative_to(self.root)
        except ValueError:
            return False
        return rel.parts[:1] not in (("third_party",), ("reference",))

    def walk_file(self, path: pathlib.Path, frames: list, variables: dict, here: pathlib.Path):
        path = path.resolve()
        self.reached.add(path)
        self.walk(cmake_commands(path.read_text(encoding="utf-8")), path, frames, variables, here, ())

    def condition(self, args: list[str], here: pathlib.Path, scopes: list) -> list[str]:
        """An if() condition, its ${variables} filled in, with the one
        comparison of two folders this reader can decide: is this list file
        the top of the build?"""
        out = [a if a in ("(", ")") else self.expand(a, scopes) for a in args]
        pair = {"CMAKE_SOURCE_DIR", "CMAKE_CURRENT_SOURCE_DIR"}
        for i in range(len(out) - 2):
            if out[i + 1] == "STREQUAL" and {out[i], out[i + 2]} == pair:
                out[i:i + 3] = ["ON" if here == self.root else "OFF"]
                break
        return out

    def walk(self, cmds, path, frames, variables, here, loops):
        local: list = []     # the if-frames opened in this body
        guards: list = []    # from a return() inside an if
        scopes = [variables,
                  {"CMAKE_CURRENT_SOURCE_DIR": here.as_posix(),
                   "CMAKE_CURRENT_LIST_DIR": path.parent.as_posix(),
                   "CMAKE_SOURCE_DIR": self.root.as_posix()}] + list(loops)
        rel = path.relative_to(self.root).as_posix()
        i = 0
        while i < len(cmds):
            line, name, args = cmds[i]
            i += 1
            in_force = frames + guards + local
            if name == "if":
                local.append(([], self.condition(args, here, scopes)))
            elif name == "elseif" and local:
                local[-1] = (local[-1][0] + [local[-1][1]], self.condition(args, here, scopes))
            elif name == "else" and local:
                local[-1] = (local[-1][0] + [local[-1][1]], None)
            elif name == "endif" and local:
                local.pop()
            elif name in ("function", "macro", "foreach"):
                end, body, depth = "end" + name, [], 1
                while i < len(cmds):
                    if cmds[i][1] == name:
                        depth += 1
                    elif cmds[i][1] == end:
                        depth -= 1
                        if depth == 0:
                            i += 1
                            break
                    body.append(cmds[i])
                    i += 1
                if name != "foreach":
                    if args:
                        self.functions[args[0].lower()] = (path, body, len(args) - 1)
                    continue
                var, rest = args[0], args[1:]
                items = None
                if rest[:2] == ["IN", "ITEMS"]:
                    items = [self.expand(a, scopes) for a in rest[2:]]
                elif rest[:2] == ["IN", "LISTS"]:
                    items = []
                    for lst in rest[2:]:
                        v = self.expand("${" + lst + "}", scopes)
                        if v.startswith("${"):
                            items = None
                            break
                        items += [x for x in v.split(";") if x]
                elif rest and rest[0] not in ("RANGE", "IN"):
                    items = [self.expand(a, scopes) for a in rest]
                if items is None:
                    if any(c[1] in ("add_test", "include", "add_subdirectory") or self.registers(c[1], set())
                           for c in body):
                        self.unread.append(f"{rel}:{line}: a foreach whose items are not written out "
                                           f"may register tests")
                    continue
                for item in items:
                    self.walk(body, path, in_force, variables, here, tuple(loops) + ({var: item},))
            elif name == "return":
                if not local:
                    return
                guards.append(("not-all", list(local)))
            elif name == "set" and args:
                value = self.expand(";".join(a for a in args[1:] if a != "PARENT_SCOPE"), scopes)
                if "CACHE" in args[1:]:
                    variables.setdefault(args[0], self.expand(args[1], scopes))
                else:
                    variables[args[0]] = value
                    if not in_force and len(args) == 2 and args[0].startswith("ADI_"):
                        if args[1].upper() in TRUE_WORDS:
                            self.forced[args[0]] = True
                        elif args[1].upper() in FALSE_WORDS:
                            self.forced[args[0]] = False
            elif name == "option" and args:
                self.options[args[0]] = len(args) > 2 and args[2].upper() in TRUE_WORDS
            elif name == "file" and len(args) > 2 and args[0] == "GLOB":
                found: list[str] = []
                for pat in args[2:]:
                    p = pathlib.Path(self.expand(pat, scopes))
                    if p.is_absolute() and "*" in p.name:
                        found += sorted(x.as_posix() for x in p.parent.glob(p.name))
                variables[args[1]] = ";".join(found)
            elif name in ("include", "add_subdirectory") and args:
                target = self.expand(args[0], scopes)
                if "${" in target:
                    continue        # a folder of outside code, or a CMake module
                p = pathlib.Path(target)
                if not p.is_absolute():
                    p = here / target
                p = p.resolve()
                if not self.inside(p):
                    continue
                if name == "include":
                    if p.suffix == ".cmake" and p.exists():
                        self.walk_file(p, in_force, variables, here)
                elif (p / "CMakeLists.txt").exists() and p not in self.visited_dirs:
                    self.visited_dirs.add(p)
                    self.walk_file(p / "CMakeLists.txt", in_force, dict(variables), p)
            elif name == "add_test":
                tname = None
                if args[:1] == ["NAME"] and len(args) > 1:
                    tname = self.expand(args[1], scopes)
                elif args:
                    tname = self.expand(args[0], scopes)
                if not tname or "$" in tname:
                    self.unread.append(f"{rel}:{line}: an add_test whose name cannot be read ({tname})")
                    continue
                self.tests.setdefault(tname, []).append((f"{rel}:{line}", in_force))
            elif name in self.functions:
                fpath, body, nparams = self.functions[name]
                if self.registers(name, set()):
                    if nparams:
                        self.unread.append(f"{rel}:{line}: {name}() registers a test from its arguments")
                    elif name not in self.active:
                        self.active.add(name)
                        self.walk(body, fpath, in_force, variables, here, loops)
                        self.active.discard(name)


# Conditions are three-valued: True, False, or None for "cannot tell".
UNARY = {"TARGET", "EXISTS", "DEFINED", "COMMAND", "IS_DIRECTORY", "POLICY", "TEST", "IS_ABSOLUTE",
         "IS_SYMLINK"}
BINARY = {"STREQUAL", "EQUAL", "MATCHES", "LESS", "GREATER", "LESS_EQUAL", "GREATER_EQUAL",
          "STRLESS", "STRGREATER", "STRLESS_EQUAL", "STRGREATER_EQUAL", "VERSION_LESS",
          "VERSION_GREATER", "VERSION_EQUAL", "VERSION_LESS_EQUAL", "VERSION_GREATER_EQUAL",
          "IN_LIST", "IS_NEWER_THAN", "PATH_EQUAL"}


def t_not(a):
    return None if a is None else (not a)


def t_and(a, b):
    if a is False or b is False:
        return False
    return None if a is None or b is None else True


def t_or(a, b):
    if a is True or b is True:
        return True
    return None if a is None or b is None else False


def evaluate(tokens: list[str], known: dict[str, bool]):
    """A CMake if() condition. Only the names in `known` and the constants are
    decided; a comparison or a TARGET/EXISTS test is "cannot tell"."""
    pos = [0]

    def peek():
        return tokens[pos[0]] if pos[0] < len(tokens) else None

    def take():
        pos[0] += 1
        return tokens[pos[0] - 1]

    def atom():
        tok = take()
        if tok == "(":
            v = expr()
            if peek() == ")":
                take()
            return v
        if tok in UNARY:
            arg = take() if peek() is not None else ""
            if tok == "EXISTS" and "/third_party/" in arg:
                # Outside code exists on a runner only when the fetch script has a
                # row for its folder. A row says "may exist": some rows are fetched
                # by one option of the script and not by another.
                folder = arg.split("/third_party/", 1)[1].split("/", 1)[0]
                return None if folder in known.get("<fetched>", ()) else False
            return None
        if peek() in BINARY:
            take()
            if peek() is not None:
                take()
            return None
        if tok in known:
            return known[tok]
        if tok.upper() in TRUE_WORDS:
            return True
        if tok.upper() in FALSE_WORDS:
            return False
        return None

    def notx():
        if peek() == "NOT":
            take()
            return t_not(notx())
        return atom()

    def andx():
        v = notx()
        while peek() == "AND":
            take()
            v = t_and(v, notx())
        return v

    def expr():
        v = andx()
        while peek() == "OR":
            take()
            v = t_or(v, andx())
        return v

    return expr() if tokens else None


def frame_value(frame, known):
    if frame[0] == "not-all":
        v = True
        for f in frame[1]:
            v = t_and(v, frame_value(f, known))
        return t_not(v)
    earlier, cur = frame
    v = True
    for e in earlier:
        v = t_and(v, t_not(evaluate(e, known)))
    if cur is not None:
        v = t_and(v, evaluate(cur, known))
    return v


def may_register(frames: list, known: dict[str, bool]) -> bool:
    v = True
    for f in frames:
        v = t_and(v, frame_value(f, known))
    return v is not False


def frames_text(frames: list) -> str:
    def one(frame):
        if frame[0] == "not-all":
            return "past a return() taken when (" + " AND ".join(one(f) for f in frame[1]) + ")"
        earlier, cur = frame
        parts = ["NOT (" + " ".join(e) + ")" for e in earlier]
        if cur is not None:
            parts.append(" ".join(cur))
        return " AND ".join(parts)
    return "; ".join(one(f) for f in frames) or "always"


def fetched_folders() -> frozenset:
    """The third_party folders tools/fetch_external.sh has a row for."""
    text = (HERE / "fetch_external.sh").read_text(encoding="utf-8")
    block = text.split("\nTHIRD_PARTY=(", 1)[-1].split("\n)", 1)[0]
    return frozenset(m.group(1) for m in re.finditer(r'^\s*"\S+\s+(\S+)\s', block, re.M))


def stray_tests(tree: Tree) -> dict[str, str]:
    """add_test in a CMake file the root list file never reaches: a project of
    its own (plugins/, a tool). name -> where."""
    out: dict[str, str] = {}
    for folder, dirs, files in os.walk(tree.root):
        dirs[:] = [d for d in dirs if d not in ("third_party", "reference") and not d.startswith((".", "build"))]
        for f in files:
            p = pathlib.Path(folder) / f
            if (f == "CMakeLists.txt" or f.endswith(".cmake")) and p.resolve() not in tree.reached:
                for line, name, args in cmake_commands(p.read_text(encoding="utf-8")):
                    if name == "add_test" and args:
                        tname = args[1] if args[0] == "NAME" and len(args) > 1 else args[0]
                        out.setdefault(tname, f"{p.relative_to(tree.root).as_posix()}:{line}")
    return out


# ---------------------------------------------------------------------------
# Check 10: every kind of run, which jobs it skips, and what its gate says
# ---------------------------------------------------------------------------

PR = {"github.event_name": "pull_request", "github.event.pull_request.head.repo.full_name": "a/adi"}
LABEL = {"github.event.pull_request.labels.*.name": ["another", "full-ci"]}
FORK = {"github.event.pull_request.head.repo.full_name": "b/adi"}
PUSH, HAND = {"github.event_name": "push"}, {"github.event_name": "workflow_dispatch"}
CODE, DOCS = {"steps.changes.outputs.code": "true"}, {"steps.changes.outputs.code": "false"}
SAME, SINCE = {"steps.proof.outputs.mode": "same-tree"}, {"steps.proof.outputs.mode": "documents"}
PROVEN = {"steps.proof.outputs.pd": "proven"}

OWN = {"build", "strict", "juce"}       # may run on a machine of the project's own: never for a fork
LEGS = OWN | {"abi-ilp32", "abi-big-endian", "provenance", "fuzz", "asan-new-forms", "sanitizers"}
CHECKS, PD, RECORD = {"research-assets", "validators"}, {"pd-double"}, {"already-proven"}

# What is known when a run starts, the jobs it skips, and words of its gate. None: no gate at all.
KINDS = (
    ("a closed pull request", {**PR, "github.event.action": "closed", **CODE}, None, ""),
    ("a draft", {**PR, "github.event.pull_request.draft": True}, None, ""),
    ("an ordinary push to a pull request", {**PR, **CODE}, PD | RECORD, "nor the Pd leg at 64 bits"),
    ("a pull request's full run", {**PR, **LABEL, **CODE}, RECORD, "the Pd leg at 64 bits included"),
    ("a pull request of documents alone", {**PR, **DOCS}, LEGS | PD | RECORD, "documents alone"),
    ("the same with the label full-ci", {**PR, **LABEL, **DOCS}, LEGS | PD | RECORD, "documents alone"),
    ("a fork's pull request", {**PR, **FORK, **CODE}, OWN | CHECKS | PD | RECORD, "THE BUILD LEGS DID NOT RUN"),
    ("the same with the label full-ci", {**PR, **FORK, **LABEL, **CODE}, OWN | CHECKS | RECORD,
     "THE BUILD LEGS DID NOT RUN"),
    ("a fork's pull request of documents", {**PR, **FORK, **DOCS}, LEGS | CHECKS | PD | RECORD, "documents alone"),
    ("a run started by hand", {**HAND, **CODE}, RECORD, "the Pd leg at 64 bits included"),
    ("main in full", {**PUSH, **CODE}, RECORD, "the Pd leg at 64 bits included"),
    ("main, its tree proven, the Pd leg too", {**PUSH, **CODE, **SAME, **PROVEN}, LEGS | CHECKS | PD,
     "Every leg was left out"),
    ("main, its tree proven by a run without the Pd leg", {**PUSH, **CODE, **SAME}, LEGS | CHECKS,
     "built only the Pd leg at 64 bits"),
    ("main after documents alone", {**PUSH, **CODE, **SINCE, **PROVEN}, LEGS | PD, "No leg was built"),
    ("the same since a run without the Pd leg", {**PUSH, **CODE, **SINCE}, LEGS | PD, "No leg was built"),
    ("main when the scripts of plan gave no answer", PUSH, RECORD, "the Pd leg at 64 bits included"),
)


def expression(text: str, facts: dict):
    """The value of a GitHub expression, put into Python: names, 'text', ( ) && ||
    ! == != and the two functions below. A name `facts` does not hold is empty, as
    there. What Python would read another way, or this does not know, raises."""
    put = {"&&": " and ", "||": " or ", "!": " not ", **{t: t for t in ("==", "!=", "(", ")", ",")}}
    calls = {"contains": lambda where, what: what in where, "always": lambda: True}
    text = re.sub(r"^\$\{\{(.*)\}\}$", r"\1", text.strip())
    out = []
    for tok in re.findall(r"'[^']*'|&&|\|\||[=!]=|[A-Za-z_][\w.*-]*|\S", text):
        if tok not in put and tok not in calls and not re.match(r"[A-Za-z_]|'.*'$", tok):
            raise ValueError(f"{text!r}: {tok!r} is not understood here")
        out.append(put.get(tok) or (tok if tok in calls or tok[0] == "'" else repr(facts.get(tok, ""))))
    if re.search(r"!\s*[\w.]+\s*[=!]=", text) or set(re.findall(r"(\w+)\s*\(", text)) - set(calls):
        raise ValueError(f"{text!r}: a ! before a comparison, or a function, is not understood here")
    return eval("".join(out), {"__builtins__": {}, **calls})


def inline_python(step: str, env: dict[str, str]) -> tuple[int, str]:
    """Run the Python a step holds between <<'PY' and PY, with the arguments it
    is given: (exit code, what it printed)."""
    m = re.search(r"python3 -([^\n]*)<<'PY'\n(.*?)\n {10}PY$", step, re.M | re.S)
    argv, keep, out = sys.argv, dict(os.environ), io.StringIO()
    sys.argv = ["-", *(env.get(n, "") for n in re.findall(r'"\$(\w+)"', m.group(1).split(">>")[0]))]
    os.environ.update(env)
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            exec(compile(textwrap.dedent(m.group(2)), "a step of ci.yml", "exec"), {"__name__": "__main__"})
        return 0, out.getvalue()
    except SystemExit as e:
        return int(e.code or 0), out.getvalue()
    finally:
        sys.argv = argv
        os.environ.clear()
        os.environ.update(keep)


def played_kinds(jobs: dict, blocks: dict[str, str]) -> list[str]:
    """What is wrong with the skips and the gate of each kind of run."""
    wrong: list[str] = []
    asks = {j: (re.findall(r"^    if: (.+)$", b, re.M) or ["always()"])[0] for j, b in blocks.items()}
    decide = "\n".join(next(lines for name, lines in jobs["plan"] if name == "Decide"))
    gate = "\n".join(jobs["gate"][-1][1])

    def answers(keys: str, block: str, facts: dict) -> dict[str, str]:
        got = {k: expression(v, facts) for k, v in re.findall(rf"^{keys}: (\$\{{\{{.*)$", block, re.M)}
        return {k: str(v).lower() if isinstance(v, bool) else v for k, v in got.items()}

    for kind, known, skipped, words in KINDS:
        facts = {"github.repository": "a/adi", **known}
        starts = [bool(expression(asks[j], facts)) for j in ("plan", "gate")]
        if starts != [skipped is not None] * 2:
            wrong.append(f"{kind}: the first job and the gate must both run, or on a draft or closure neither")
        if skipped is None or not starts[0]:
            continue
        said = inline_python(decide, answers(r" {10}([A-Z]+)", decide, facts))[1]
        facts.update({"steps.legs.outputs." + k: v for k, v in (l.split("=", 1) for l in said.splitlines())})
        plan = answers(r" {6}(\w+)", blocks["plan"], facts)
        facts.update({"needs.plan.outputs." + k: v for k, v in plan.items()})
        ends = {j: "success" if expression(a, facts) else "skipped" for j, a in asks.items() if j != "gate"}
        got, ordered = {j for j in ends if ends[j] == "skipped"}, set(json.loads(plan.get("skips") or "[]"))
        if got != skipped:
            wrong.append(f"{kind}: it skips {sorted(got)}, and should skip {sorted(skipped)}")
        if got != ordered:
            wrong.append(f"{kind}: plan's `skips` and the jobs' own `if:` differ on {sorted(got ^ ordered)}")

        def verdict(results: dict, **other: str) -> tuple[int, str]:
            needs = {j: {"result": r, "outputs": {**plan, **other} if j == "plan" else {}} for j, r in results.items()}
            return inline_python(gate, {"NEEDS": json.dumps(needs), "GITHUB_STEP_SUMMARY": os.devnull})

        code, said = verdict(ends)
        if code or words not in said:
            wrong.append(f"{kind}: the gate exits {code}, and must pass and say {words!r}: {said.splitlines()[-1:]}")
        passes = [f"{j} {r}" for j in ends for r in ("skipped", "failure", "cancelled")
                  if r != ends[j] and verdict({**ends, j: r})[0] == 0]
        if verdict(ends, skips="")[0] == 0:
            passes.append("skips that plan did not order")
        if passes:
            wrong.append(f"{kind}: the gate passes with {', '.join(passes)}")
    return wrong


def window_memory_problems(ui: str, runs: list[CtestRun]) -> list[str]:
    """The ordinary builds also cover these names. Check [6] alone cannot
    catch the loss of the separate SC-1865 regression run."""
    jobs = re.split(r"^  (?=[\w-]+:\s*$)", ui.partition("\njobs:\n")[2], flags=re.M)
    memory = [block for block in jobs if block.startswith("window-memory:")]
    if len(memory) != 1:
        return ["ui.yml needs exactly one window-memory job"]
    block = memory[0]
    wrong = []
    for line in ("runs-on: ubuntu-latest", "needs: changes"):
        if "    " + line not in block.splitlines():
            wrong.append(f"ui.yml window-memory needs {line!r}")
    ask = re.search(r"^    if: (.+)$", block, re.M)
    for kind, facts, want in (("ordinary PR", PR, False), ("full-ci", {**PR, **LABEL}, True),
                              ("main", PUSH, True), ("dispatch", HAND, True)):
        for code in ("true", "false"):
            env = {**facts, "needs.changes.outputs.code": code}
            if not ask or bool(expression(ask[1], env)) != (want and code == "true"):
                wrong.append(f"ui.yml window-memory: wrong condition for {kind}, code={code}")
    selected = [r for r in runs if r.workflow == UI.name and r.job == "window-memory" and not r.listing]
    if len(selected) != 1 or selected[0].regex != "^adi_ui_(shell|document)_tests_[a-z]+$":
        wrong.append("ui.yml window-memory must select the shell and document parts once")
    for word in ("-fsanitize=address", "-fno-omit-frame-pointer", "ADI_WITH_JUCE=ON",
                 "ADI_WITH_PD=ON", "--target adi_ui_shell_tests adi_ui_document_tests",
                 "ASAN_OPTIONS: detect_leaks=0:detect_stack_use_after_return=1"):
        if word not in block:
            wrong.append(f"ui.yml window-memory lost {word!r}")
    return wrong


def main() -> int:
    if not CI.exists():
        print(f"not found: {CI}")
        return 2

    problems: list[str] = []
    oks: list[str] = []

    # job -> (step name, its lines)
    jobs = parse_jobs(CI)

    if not jobs:
        print("parsed no jobs -- the indentation assumption is wrong")
        return 2
    print(f"[1] parsed {len(jobs)} job(s)")

    def body(j: str) -> str:
        return "\n".join("\n".join(lines) for _, lines in jobs[j])

    # --- 2. a step that uses a build tree must be in a job that makes one ----
    #
    # The general form of the defect: a step referencing an artefact directory
    # sitting in a job that never creates it. Checked per directory rather
    # than for JUCE specifically, so the next one is caught too.
    print("[2] every step's build tree is created by its own job")
    for treedir, maker in (("build-juce", "ADI_WITH_JUCE=ON"),
                           ("adi_daw/build", "cmake")):
        for j, steps in jobs.items():
            jb = body(j)
            for name, lines in steps:
                txt = "\n".join(lines)
                if treedir not in txt:
                    continue
                if maker in jb:
                    continue
                problems.append(
                    f"job '{j}' step '{name}' uses {treedir}/ but nothing in "
                    f"that job runs {maker!r} -- the step is in the wrong job")
        else:
            pass
    if not problems:
        oks.append("no step reaches for a build tree its job never creates")

    # --- 3. duplicate step names inside one job -----------------------------
    #
    # Two identically named steps in a job is the signature of an insert that
    # went in twice, which is how a scripted edit that "succeeded" twice looks.
    print("[3] step names are unique within a job")
    dupes = 0
    for j, steps in jobs.items():
        seen: set[str] = set()
        for name, _ in steps:
            if name in seen:
                problems.append(f"job '{j}' has two steps named {name!r}")
                dupes += 1
            seen.add(name)
    if dupes == 0:
        oks.append("no duplicated step names")

    # --- 4. every job has a runner -----------------------------------------
    print("[4] every job names a runner")
    for j in jobs:
        if "runs-on" not in body(j) and "runs-on" not in "\n".join(
                l for _, ls in jobs[j] for l in ls):
            # runs-on sits outside a step, so scan the raw job block instead.
            pass
    raw = CI.read_text(encoding="utf-8").split("\njobs:\n", 1)[-1]
    blocks = re.split(r"\n  (?=[A-Za-z0-9_-]+:\s*\n)", raw)
    for b in blocks:
        m = re.match(r"\s*([A-Za-z0-9_-]+):", b)
        if not m:
            continue
        if "runs-on" not in b:
            problems.append(f"job '{m.group(1)}' has no runs-on")
    if not any("runs-on" in p for p in problems):
        oks.append("every job names a runner")

    # --- 5. the gate needs every other job ----------------------------------
    #
    # Since 2026-11-19 land_top.sh lands a pull request on ONE check, `gate`,
    # instead of counting green ticks. The gate is only as good as its needs:
    # a job added to this file and left out of them would run, fail, and the
    # pull request would land anyway. The gate must also run when a need
    # failed (always()), or a failure would skip it and look like nothing.
    print("[5] the gate job needs every other job, and runs when one fails")
    before = len(problems)
    gate = next((b for b in blocks if re.match(r"\s*gate:", b)), None)
    if gate is None:
        problems.append("no 'gate' job -- land_top.sh lands on its SUCCESS")
    else:
        m = re.search(r"^    needs:\s*\[([^\]]*)\]", gate, re.M)
        if not m:
            problems.append("the gate's needs: is not a one-line [list] -- "
                            "this check cannot read it")
        else:
            needs = {s.strip() for s in m.group(1).split(",") if s.strip()}
            missing = sorted(set(jobs) - needs - {"gate"})
            unknown = sorted(needs - set(jobs))
            if missing:
                problems.append(f"the gate does not need {missing} -- a failure "
                                f"there would not stop a landing")
            if unknown:
                problems.append(f"the gate needs jobs that do not exist: {unknown}")
        if not re.search(r"^    if:.*\balways\(\)", gate, re.M):
            problems.append("the gate's if: has no always() -- a failed leg "
                            "would skip the gate instead of failing it")
    if len(problems) == before:
        oks.append(f"the gate needs all {len(jobs) - 1} other jobs and runs always()")

    # --- 6. every registered test is selected, or listed with its reason -----
    #
    # On 30 November eight suites had an add_test and no step that ran them:
    # four Export checks that ui.yml's hand-written filter did not name, and
    # four plug-in suites that need JUCE, which the legs that run "every test"
    # do not have. A registered test proves nothing until something runs it,
    # and nothing compared the two lists. This does. What it cannot see is in
    # the text at the top of this file.
    print("[6] every test registered with add_test is selected by a standing check")
    before = len(problems)
    tree = Tree(ADI)
    tree.walk_file(ADI / "CMakeLists.txt", [], {}, tree.root)
    for u in tree.unread:
        problems.append(f"check [6] cannot read {u}")
    runs: list[CtestRun] = []
    configs: dict[tuple[str, str, str], dict] = {}
    for wf in STANDING:
        r, c = workflow_ctests(wf, problems)
        runs += r
        configs.update({(wf.name, j, d): o for (j, d), o in c.items()})
    selected: dict[str, str] = {}
    fetched = fetched_folders()
    if "SQLiteCpp" not in fetched:
        problems.append("check [6] cannot read the THIRD_PARTY table of tools/fetch_external.sh")
    for run in runs:
        if run.listing:
            continue
        key = (run.workflow, run.job, run.directory)
        if key not in configs:
            problems.append(f"{run.where}: no step of that job configures {run.directory} with "
                            f"'cmake -S adi_daw -B {run.directory}' -- check [6] cannot tell "
                            f"which tests exist there")
            continue
        known = dict(tree.options)
        for opt, val in configs[key].items():
            if val is None:
                known.pop(opt, None)
            else:
                known[opt] = val
        known.update(tree.forced)
        known["<fetched>"] = fetched
        try:
            rx = re.compile(run.regex) if run.regex is not None else None
        except re.error as e:
            problems.append(f"{run.where}: the filter is not a regular expression this can read ({e})")
            continue
        matches = 0
        for tname, places in tree.tests.items():
            if rx is not None and not rx.search(tname):
                continue
            if any(may_register(frames, known) for _, frames in places):
                selected.setdefault(tname, run.where)
                matches += 1
        # A split can leave a nonempty filter short of its stated count.
        # Platform-specific $want values still need the runner's own list.
        expected = re.search(r'\[ "\$n" -ne (\d+) \]', run.text)
        if rx is not None and expected and matches != int(expected[1]):
            problems.append(f"{run.where}: the filter expects {expected[1]} tests "
                            f"but matches {matches} registered names")
    strays = stray_tests(tree)
    registered = {**{n: p[0][0] for n, p in tree.tests.items()}, **strays}
    for tname in sorted(registered):
        if tname in selected and tname not in strays:
            if tname in NOT_SELECTED:
                problems.append(f"NOT_SELECTED lists {tname}, but {selected[tname]} selects it -- "
                                f"delete the line")
            continue
        if tname not in NOT_SELECTED:
            cond = frames_text(tree.tests[tname][0][1]) if tname in tree.tests else \
                "a CMake project of its own, which the root list file does not reach"
            problems.append(f"{tname} ({registered[tname]}; registered: {cond}) is run by no "
                            f"standing check -- add it to a step's filter, or to NOT_SELECTED "
                            f"with the reason")
    for tname in sorted(set(NOT_SELECTED) - set(registered)):
        problems.append(f"NOT_SELECTED lists {tname}, which no CMake file registers -- delete the line")
    if len(problems) == before:
        oks.append(f"{len(registered)} registered tests: {len(registered) - len(NOT_SELECTED)} selected "
                   f"by {sum(1 for r in runs if not r.listing)} ctest steps, {len(NOT_SELECTED)} listed "
                   f"as not selected, each with its reason")

    # --- 7. an empty selection fails, and a filter is counted ----------------
    #
    # ctest with a filter that matches nothing prints "No tests were found"
    # and exits 0. A renamed suite then drops out of a hand-written filter and
    # the step stays green. --no-tests=error closes the empty case; the count
    # beside the filter closes the case of one name of many going missing.
    print("[7] a ctest step fails on an empty selection, and counts a filtered one")
    before = len(problems)
    for run in runs:
        if run.listing:
            continue
        if "--no-tests=error" not in run.words:
            problems.append(f"{run.where}: ctest runs without --no-tests=error -- a selection "
                            f"that finds no test would pass")
        if run.regex is None:
            continue
        counted = any(o.listing and o.regex == run.regex and (o.workflow, o.job, o.step) ==
                      (run.workflow, run.job, run.step) for o in runs)
        if not counted or not re.search(r'\[ "\$n" -ne ("\$want"|\d+) \]', run.text):
            problems.append(f"{run.where}: the filter is not counted -- list it first with "
                            f"'ctest -N -R' into n, and fail unless n is the number written "
                            f"beside the filter")
    if len(problems) == before:
        oks.append("every ctest run has --no-tests=error, and every filter is counted first")

    # --- 8. what the landing rules of 30 November added is still there -------
    #
    # Each of these was a hole: a red suite skipped the steps after it, so the
    # SPEC 6.3 comparison and the fuzz compile did not run for the days main
    # was red; the strict sweeps had no time limit; the landing tools' test
    # table ran nowhere; a change to those tools or to the parity sheets
    # started no check at all.
    print("[8] later steps survive a red suite; the landing tools and parity sheets are checked")
    before = len(problems)
    survive = "!cancelled() && steps.build.outcome == 'success'"

    def step_text(wf_jobs, job, step):
        for name, lines in wf_jobs.get(job, []):
            if name == step:
                return "\n".join(lines)
        problems.append(f"job '{job}' has no step named {step!r} -- check [8] pins it by name")
        return None

    for job, step in (("build", "Locate adi_tool"),
                      ("build", "Record the layouts this ABI compiled"),
                      ("build", "SPEC 6.3 sizes match this build"),
                      ("strict", "Fuzz harnesses compile on this standard library"),
                      ("juce", "Build and check research diagnostics and transport oracle"),
                      ("juce", "Build and run the four plug-in suites")):
        txt = step_text(jobs, job, step)
        if txt is not None and survive not in txt:
            problems.append(f"job '{job}' step '{step}' must carry if: {survive} -- without it a "
                            f"failed suite skips the step")
    for job, step in (("build", "Build"),
                      ("strict", "No warnings in our own code, and a hardened library under it"),
                      ("juce", "Configure and build the probe")):
        txt = step_text(jobs, job, step)
        if txt is not None and not re.search(r"^        id: build\s*$", txt, re.M):
            problems.append(f"job '{job}' step '{step}' must carry id: build -- the steps after "
                            f"the suites read its outcome")
    for wf in STANDING:
        for b in re.split(r"^  (?=[A-Za-z0-9_-]+:\s*$)", wf.read_text(encoding="utf-8").split("\njobs:\n", 1)[-1],
                          flags=re.M)[1:]:
            if not re.search(r"^    timeout-minutes: \d+", b, re.M):
                problems.append(f"{wf.name}: job '{b.split(':')[0]}' has no timeout-minutes of its own -- "
                                f"a hang would hold the runner for six hours")
    # The two test steps of the juce job that were new on 30 November stand
    # after every other step of that job, so that a red one hides nothing.
    juce_steps = [name for name, _ in jobs.get("juce", [])]
    if juce_steps[-2:] != ["Build and check research diagnostics and transport oracle",
                           "Build and run the four plug-in suites"]:
        problems.append("job 'juce': the research step and the plug-in suites step must be its "
                        "last two steps -- a red test ahead of the renders would skip them")
    txt = step_text(jobs, "strict", "Every registered test, on the hardened library")
    if txt is not None and ("timeout-minutes:" not in txt or "--timeout" not in txt):
        problems.append("job 'strict': the suites need a step timeout-minutes and ctest --timeout")
    if "collab/win/tools/test_land_checks.py" not in body("validators"):
        problems.append("job 'validators' does not run collab/win/tools/test_land_checks.py")
    head = CI.read_text(encoding="utf-8").split("\njobs:\n", 1)[0]
    for path in ("adi_daw/collab/win/tools/**", "adi_daw/collab/window/parity-*"):
        if head.count(f"- '{path}'") != 2:
            problems.append(f"ci.yml's push and pull_request paths must both name '{path}' -- "
                            f"collab/ is otherwise outside them")
    if len(problems) == before:
        oks.append("the steps, time limits and paths of 30 November are in place")

    # --- 9. no step decides by the event ------------------------------------
    print("[9] only job conditions, concurrency and the first job ask which event started the run")
    before = len(problems)
    # The check must be able to fail: a step like the one it is for, and what is allowed.
    planted = ("concurrency:\n  group: ${{ github.ref }}\njobs:\n  plan:\n    steps:\n"
               "      - if: github.event_name == 'push'\n  build:\n    if: >-\n"
               "      github.event_name != 'pull_request'\n    steps:\n"
               "      - name: x\n        if: github.event_name == 'push'\n"
               "      - run: test \"$GITHUB_EVENT_NAME\" = push\n")
    if [n for n, _ in event_asked(planted)] != [12, 13]:
        problems.append(f"check [9] reads its own example wrongly: {event_asked(planted)}")
    for ask in ("github.ref_name == 'main'", "github.ref_type == 'branch'", "github.ref_protected",
                "github.event_path", "github.event.action == 'opened'", "github.ref == 'refs/heads/main'",
                "github.base_ref == ''", "github.head_ref != ''", "github.workflow_ref",
                "github['ref'] == 'refs/heads/main'", "contains(toJSON(github), 'push')"):
        if not event_asked(f"jobs:\n  plan:\n  build:\n    steps:\n      - if: {ask}\n"):
            problems.append(f"check [9] does not see that a step asks {ask!r}")
    for other in ("github.repository == 'a/b'", "github.sha", "github.token", "toJSON(github.actor)"):
        if event_asked(f"jobs:\n  plan:\n  build:\n    steps:\n      - if: {other}\n"):
            problems.append(f"check [9] takes {other!r} for a question about the event")
    for name in ("ci", "ui", "driver-build", "console-plugin", "midi-helper"):
        workflow = (WORKFLOWS / f"{name}.yml").read_text(encoding="utf-8")
        header, _, jobs_text = workflow.partition("\njobs:\n")
        trigger = header.partition("\n  pull_request:\n")[2]
        if not re.search(r"^    types: .*\bclosed\b", trigger, re.M):
            problems.append(f"{name}: no closure event to stop a running pull request")
        if ("format('refs/pull/{0}/merge', github.event.number)" not in header
                or "cancel-in-progress: " not in header):
            problems.append(f"{name}: a merge must cancel the pull request without touching main")
        first = re.search(r"^    if: (.+)$", jobs_text, re.M)
        if not first or expression(first[1], {**PR, "github.event.action": "closed"}):
            problems.append(f"{name}: the first job must stay off on closure")
    for wf in STANDING:
        for number, line in event_asked(wf.read_text(encoding="utf-8")):
            problems.append(f"{wf.name}:{number}: {line!r} asks which event started the run -- a "
                            f"step that skips itself on a pull request is not run on main either; "
                            f"make it a job with an if: of its own, or decide it in the first job")
    if len(problems) == before:
        oks.append("no step of a leg asks which event started the run")

    # --- 10. the gate takes the skips that were ordered, and no other -------
    print("[10] in every kind of run the gate passes the skips the first job ordered, and no other")
    try:
        wrong = played_kinds(jobs, {m.group(1): b for b in blocks if (m := JOB.match("  " + b.lstrip().split("\n")[0]))})
    except Exception as e:      # the two scripts and the conditions are written in a way it does not read
        wrong = [f"check [10] cannot read ci.yml: {type(e).__name__}: {e}"]
    problems += wrong
    if not wrong:
        oks.append(f"{len(KINDS)} kinds of run: each skips what it should, and its gate passes that and no other skip")

    print("[11] full UI runs include the window memory check")
    try:
        problems += window_memory_problems(UI.read_text(encoding="utf-8"), runs)
    except ValueError as e:
        problems.append(f"check [11] cannot read the condition in ui.yml: {e}")

    for o in oks:
        print(f"  ok    {o}")
    for p in problems:
        print(f"  FAIL  {p}")

    print(f"\n{'FAILED' if problems else 'PASS'} -- {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
