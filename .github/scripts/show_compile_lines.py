#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Print the real compiler command line of a few files of a configured build.

    python3 .github/scripts/show_compile_lines.py BUILD_DIR TARGET SOURCE [TARGET SOURCE ...]

SOURCE is the end of the file's path, such as src/adi/store.cpp. The build log
does not show the flags: MSBuild prints file names, Ninja prints "[n/N]
Building CXX object". This prints the line itself, so two runs can be compared.

  Ninja          `ninja -t commands -s` of the file's object: the command Ninja
                 runs, read from build.ninja. Nothing is compiled.
  Visual Studio  MSBuild compiles that one file (ClCompile with SelectedFiles,
                 as Ctrl+F7 does), and its CL.command.1.tlog is printed.

It never fails the job: a line it cannot find is reported, and it exits 0.
"""

from __future__ import annotations

import glob
import os
import pathlib
import re
import shutil
import subprocess
import sys


def run(cmd: list[str], cwd: str | None = None) -> str:
    p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, errors="replace")
    return p.stdout + p.stderr


def ninja(build: pathlib.Path, target: str, source: str) -> None:
    exe = shutil.which("ninja") or "ninja"
    want = source.replace("\\", "/")
    marker = f"CMakeFiles/{target}.dir/"
    objs = []
    for line in run([exe, "-C", str(build), "-t", "targets", "all"]).splitlines():
        path = line.split(": ", 1)[0].replace("\\", "/")
        stem = re.sub(r"\.(obj|o)$", "", path)
        if marker in path and stem != path and stem.endswith("/" + want.rsplit("/", 1)[-1]):
            objs.append((not stem.endswith("/" + want), path))
    objs = [p for _, p in sorted(objs)]
    if not objs:
        print(f"  no object of {source} in target {target}")
        return
    print(f"  object: {objs[0]}")
    for line in run([exe, "-C", str(build), "-t", "commands", "-s", objs[0]]).splitlines():
        if line.strip():
            print("  " + line)


def msbuild_exe() -> str | None:
    vswhere = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                           "Microsoft Visual Studio", "Installer", "vswhere.exe")
    if os.path.exists(vswhere):
        out = run([vswhere, "-latest", "-requires", "Microsoft.Component.MSBuild",
                   "-find", r"MSBuild\**\Bin\MSBuild.exe"]).splitlines()
        for line in out:
            if line.strip().lower().endswith("msbuild.exe"):
                return line.strip()
    return shutil.which("MSBuild.exe") or shutil.which("msbuild")


def visual_studio(build: pathlib.Path, target: str, source: str) -> None:
    projs = sorted(glob.glob(str(build / "**" / f"{target}.vcxproj"), recursive=True))
    if not projs:
        print(f"  no {target}.vcxproj under {build}")
        return
    proj = projs[0]
    text = pathlib.Path(proj).read_text(encoding="utf-8", errors="replace")
    want = source.replace("/", "\\").lower()
    incs = [i for i in re.findall(r'<ClCompile Include="([^"]+)"', text) if i.lower().endswith(want)]
    if not incs:
        print(f"  {source} is not compiled by {proj}")
        return
    exe = msbuild_exe()
    if not exe:
        print("  MSBuild.exe not found")
        return
    print(f"  project: {proj}")
    out = run([exe, proj, "-nologo", "-p:Configuration=Debug", "-p:Platform=x64",
               "-t:ClCompile", f"-p:SelectedFiles={incs[0]}", "-v:n"])
    seen = set()
    for line in out.splitlines():
        s = line.strip()
        if re.search(r"\bcl\.exe\b", s, re.I) and s not in seen:
            seen.add(s)
            print("  msbuild: " + s)
    if not seen:
        print("  msbuild printed no cl line; its last lines:")
        for line in out.splitlines()[-15:]:
            print("    " + line)
    intdir = pathlib.Path(proj).parent / f"{target}.dir" / "Debug"
    for tlog in sorted(glob.glob(str(intdir / "**" / "CL.command.1.tlog"), recursive=True)):
        raw = pathlib.Path(tlog).read_bytes()
        enc = "utf-16" if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else "utf-8"
        lines = raw.decode(enc, errors="replace").splitlines()
        print(f"  tlog: {tlog}")
        for i, line in enumerate(lines):
            if line.startswith("^") and line.lower().endswith(want):
                print("    " + line)
                if i + 1 < len(lines):
                    print("    " + lines[i + 1])


def main(argv: list[str]) -> int:
    if len(argv) < 3 or len(argv) % 2 == 0:
        print(__doc__)
        return 0
    build = pathlib.Path(argv[0]).resolve()
    kind = "Ninja" if (build / "build.ninja").exists() else "Visual Studio"
    for target, source in zip(argv[1::2], argv[2::2]):
        print(f"== {kind}: {target}, {source}")
        try:
            (ninja if kind == "Ninja" else visual_studio)(build, target, source)
        except Exception as e:  # a print step: report, never fail
            print(f"  could not read it: {e}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
