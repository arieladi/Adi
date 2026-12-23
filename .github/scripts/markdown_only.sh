#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Does this pull request change anything a build leg compiles, runs or reads?
#
#   PR_BASE_REF=<the pull request's base branch> \
#     bash .github/scripts/markdown_only.sh >> "$GITHUB_OUTPUT"
#
# Run from the repository root, in a pull request's checkout fetched at depth 2.
# Prints one line, `code=true` or `code=false`, and says why on stderr.
# test_markdown_only.sh beside this file is its test table; ci.yml's `plan`
# runs it before it runs this.
#
# code=false means: every file the pull request changes is Markdown under
# adi_daw/docs or adi_daw/collab, and no build leg reads any of them. ci.yml then runs the validators and nothing
# else, and ui.yml skips the GUI shell. Before this, a pull request of notes or
# plans cost a full run, about 200 job-minutes from a pool of about 20 jobs.
#
# SOME MARKDOWN IS A BUILD INPUT, and a rule of "*.md never builds" would let a
# broken one through. check_spec_layout.py compares SPEC.md against the sizes
# the compiler produced, and adi_settings_tests reads OPS.md and
# SETTINGS-CATALOGUE.md. Those are found, not listed: a Markdown file is treated
# as code when its name ends a quoted string, of either quote, anywhere in what
# the legs compile or run, or stands there unquoted outside a comment line. A
# list here would be one more thing to forget the day a test starts reading
# another document. Two things a name cannot show are kept out by place:
# Markdown outside docs and collab (licence texts, fixtures, the plug-ins'
# notes) and docs/format, which tests open as a folder. Both build. A test that
# one day opens ANOTHER folder of documents as a folder names none of them:
# add that folder to the first case below, as docs/format is.
#
# ONLY A PULL REQUEST INTO MAIN CAN SKIP. A stacked pull request's base is the
# branch of the pull request below it, so HEAD^1..HEAD is what it changes on
# THAT branch, not on main. A stack lands through its top: land_top.sh waits for
# the top's run, then merge_stack.sh retargets the top to main and merges it at
# once, with no new run. A top whose own diff is only Markdown would answer
# code=false, its gate would pass on the validators alone, and the C++ of every
# pull request below it would reach main unbuilt. So a base other than main
# builds, whatever the diff. The base is read from PR_BASE_REF (ci.yml and
# ui.yml pass the event's base ref) and from GITHUB_BASE_REF (GitHub sets it on
# a pull request); either one naming another branch builds, and so does
# neither being set.
#
# THE SAME QUESTION FOR ANY LIST OF FILES:
#
#   bash .github/scripts/markdown_only.sh --files COMMIT < list
#
# reads the files' names on stdin, one a line, and the code that may read them
# at COMMIT. already_proven.py asks this for what changed on main since a run
# that built everything. No event and no base is looked at then.
#
# Every doubt answers code=true. Not a pull request, a base other than main or
# no base at all, not GitHub's merge commit, a diff that cannot be read: all of
# it builds.
set -euo pipefail

say() { printf '%s\n' "$*" >&2; }

at=HEAD
if [ "${1:-}" = --files ]; then
  at=${2:?--files wants the commit to read the code at}
  changed=$(tr -d '\r')
else
if [ "${GITHUB_EVENT_NAME:-}" != "pull_request" ]; then
  say "event ${GITHUB_EVENT_NAME:-unset}, not a pull request: every leg runs"
  echo "code=true"; exit 0
fi

passed_base=${PR_BASE_REF:-}
github_base=${GITHUB_BASE_REF:-}
if [ -z "$passed_base" ] && [ -z "$github_base" ]; then
  say "no base branch given (PR_BASE_REF and GITHUB_BASE_REF unset): every leg runs"
  echo "code=true"; exit 0
fi
for b in "$passed_base" "$github_base"; do
  if [ -n "$b" ] && [ "$b" != main ]; then
    say "base is $b, not main: a stack lands through its top with no new run, so every leg runs"
    echo "code=true"; exit 0
  fi
done

# A pull request's checkout is GitHub's merge commit: first parent the base it
# merged into, second the pull request's head. HEAD^1..HEAD is then exactly
# what the pull request changes on its base -- main, by the rule above.
if ! git rev-parse -q --verify 'HEAD^2' >/dev/null 2>&1 \
   || ! git rev-parse -q --verify 'HEAD^1' >/dev/null 2>&1; then
  say "HEAD is not the pull request merged into its base: every leg runs"
  echo "code=true"; exit 0
fi

# --no-renames: a rename shows its new name only, so a .cpp renamed to .md
# would otherwise look like Markdown alone.
if ! changed=$(git diff --no-renames --name-only 'HEAD^1' HEAD); then
  say "git diff failed: every leg runs"
  echo "code=true"; exit 0
fi
fi   # --files

if [ -z "$changed" ]; then
  say "no changed files found: every leg runs"
  echo "code=true"; exit 0
fi

# Where a build leg can read a document from: what it compiles and what it runs.
# The validators are not here on purpose -- they read Markdown and always run.
readers=(adi_daw/src adi_daw/tests adi_daw/CMakeLists.txt adi_daw/cmake
         adi_daw/plugins adi_daw/pd adi_daw/tools adi_daw/agent
         adi_daw/packaging adi_daw/content adi_daw/drivers .github/scripts
         .github/workflows/ci.yml .github/workflows/ui.yml
         ':(exclude)adi_daw/tools/validate_*.py')

# read_by_a_leg NAME: 0 a leg names it, 1 none does, anything else an error.
read_by_a_leg() {
  local rc=0 found
  # Every line that has the name. -a and tr: a file git takes for binary counts.
  found=$(git grep -h -a -F -e "$1" "$at" -- "${readers[@]}" | tr -d '\0') || rc=$?
  [ "$rc" -eq 0 ] || return "$rc"
  # As the end of a quoted string: "NAME", 'NAME', or a path that ends in it.
  if [[ "$found" == *"$1\""* || "$found" == *"$1'"* ]]; then return 0; fi
  # Unquoted, as CMake and the shell write a path: install(FILES docs/NAME ...).
  # Lines that are a comment from their start (#, //, /*, or the * of a block)
  # are left out; they name documents nobody opens. A comment behind code counts.
  found=$(LC_ALL=C sed -E '/^[[:space:]]*(#|\/\/|\/\*|\*([[:space:]]|$))/d' <<< "$found")
  [[ "$found" == *"$1"* ]] || return 1
}

code=false
while IFS= read -r f; do
  case "$f" in
    adi_daw/docs/format/*)
      say "code:        $f (tests read docs/format as a folder)"
      code=true
      ;;
    adi_daw/docs/*.md|adi_daw/collab/*.md)
      base=${f##*/}
      rc=0
      read_by_a_leg "$base" || rc=$?
      if [ "$rc" -eq 1 ]; then
        say "markdown:    $f"
      elif [ "$rc" -eq 0 ]; then
        say "build input: $f ($base is read by a leg)"
        code=true
      else
        say "git grep failed on $f: every leg runs"
        code=true
      fi
      ;;
    *)
      say "code:        $f"
      code=true
      ;;
  esac
done <<< "$changed"

if [ "$code" = false ]; then
  say "only documents no leg reads: the validators run, the builds do not"
fi
echo "code=$code"
