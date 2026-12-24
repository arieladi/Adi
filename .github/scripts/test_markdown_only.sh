#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# markdown_only.sh's test table.
#
#   bash .github/scripts/test_markdown_only.sh
#
# Builds small throwaway repositories whose HEAD is shaped like GitHub's merge
# commit for a pull request (first parent the base, second the head), runs
# markdown_only.sh in each under the environment of one row, and compares its
# answer with the row's. ci.yml's `plan` runs this before it runs the script,
# so a rule that went wrong stops the run instead of quietly skipping legs.
# Needs only bash and git; no network and nothing from GitHub.
#
# THIS FILE MUST NOT QUOTE A MARKDOWN FILE'S NAME in double quotes. It lives in
# .github/scripts, one of the places markdown_only.sh searches for a quoted
# name, so a quoted name here would make that document a build input. The
# names below are built from variables for that reason.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
script="$here/markdown_only.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The test's own commits must not depend on whoever runs it: no signing, no
# hooks, no template from a user or system config.
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
export GIT_AUTHOR_NAME=test GIT_AUTHOR_EMAIL=test@example.invalid
export GIT_COMMITTER_NAME=test GIT_COMMITTER_EMAIL=test@example.invalid

md=md                       # the extension, kept out of literal names
docs=adi_daw/docs
notes="$docs/notes.$md"          # a document no build reads
input_doc="LAYOUT-SPEC.$md"      # a document the compiled code names in quotes
path_doc="LICENCES.$md"          # one the code names at the end of a quoted path
cmake_doc="EXTERNAL.$md"         # one a CMake file names, unquoted
comment_doc="REASONS.$md"        # one a CMake file names in a comment only
validator_doc="CHECKED.$md"      # one only a validator reads (it always runs)

# A repository with a base commit, then a pull request branch made by "$@"
# (a shell function run in the work tree), then the base merged with it the
# way GitHub merges a pull request: base first, head second.
make_repo() {
  local dir="$work/$1"; shift
  mkdir -p "$dir/adi_daw/src" "$dir/adi_daw/tools" "$dir/adi_daw/collab" "$dir/$docs/format"
  (
    cd "$dir"
    git init -q
    # Not "head": on a case-insensitive file system that is HEAD.
    git checkout -q -b pr-base
    printf 'int a = 1;\n' > adi_daw/src/a.cpp
    printf 'int b = 1;\n' > adi_daw/src/b.cpp
    printf 'notes\n' > "$notes"
    for d in "$input_doc" "$path_doc" "$cmake_doc" "$comment_doc" "$validator_doc" "format/x.$md"; do
      printf 'layout\n' > "$docs/$d"
    done
    printf 'log\n' > "adi_daw/collab/log.$md"
    printf 'read me\n' > "adi_daw/src/PROVENANCE.$md"
    printf 'const char* kPath = "${dir}/x/%s";\n' "$path_doc" > adi_daw/src/reads_path.cpp
    printf '# see docs/%s\ninstall(FILES LICENSE docs/%s DESTINATION x)\n' \
      "$comment_doc" "$cmake_doc" > adi_daw/CMakeLists.txt
    printf 'DOC = "%s"\n' "$validator_doc" > adi_daw/tools/validate_x.py
    # The compiled code reads one document by name, as a test reads SPEC.md.
    printf 'const char* kDoc = "%s";\n' "$input_doc" > adi_daw/src/reads_doc.cpp
    git add -A && git commit -q -m base
    git checkout -q -b pr-head
    "$@"
    git add -A && git commit -q -m head
    git checkout -q pr-base
    git merge -q --no-ff --no-edit pr-head
  )
}

change_notes()    { printf 'more notes\n' >> "$notes"; }
change_cpp()      { printf 'int a = 2;\n' > adi_daw/src/a.cpp; }
change_input()    { printf 'more layout\n' >> "$docs/$input_doc"; }
change_path()     { printf 'more\n' >> "$docs/$path_doc"; }
change_cmake()    { printf 'more\n' >> "$docs/$cmake_doc"; }
change_comment()  { printf 'more\n' >> "$docs/$comment_doc"; }
change_validator() { printf 'more\n' >> "$docs/$validator_doc"; }
change_format()   { printf 'more\n' >> "$docs/format/x.$md"; }
change_log()      { printf 'more\n' >> "adi_daw/collab/log.$md"; }
change_elsewhere() { printf 'more\n' >> "adi_daw/src/PROVENANCE.$md"; }
change_doc_picture() { printf 'png\n' > "$docs/picture.png"; }
delete_input()    { git rm -q "$docs/$input_doc"; }
rename_cpp_to_md() { git mv adi_daw/src/b.cpp "adi_daw/src/b.$md"; }

make_repo notes  change_notes
make_repo cpp    change_cpp
make_repo input  change_input
make_repo rename rename_cpp_to_md
make_repo path   change_path
make_repo cmake  change_cmake
make_repo comment change_comment
make_repo validator change_validator
make_repo format change_format
make_repo log    change_log
make_repo elsewhere change_elsewhere
make_repo picture change_doc_picture
make_repo delete delete_input

# A HEAD that is not a merge commit at all: a push's checkout, or a pull
# request checked out at its head.
mkdir -p "$work/flat/$docs"
(
  cd "$work/flat"
  git init -q
  printf 'notes\n' > "$notes"; git add -A; git commit -q -m one
  printf 'more\n' >> "$notes"; git add -A; git commit -q -m two
)

fails=0
rows=0
ROWS_AT_LEAST=47
# row  LABEL  REPO  EVENT  PR_BASE_REF  GITHUB_BASE_REF  WANT
# An empty base is written '-' and means unset.
row() {
  local label=$1 repo=$2 event=$3 passed=$4 github=$5 want=$6 out
  local vars=("GITHUB_EVENT_NAME=$event")
  [ "$passed" = - ] || vars+=("PR_BASE_REF=$passed")
  [ "$github" = - ] || vars+=("GITHUB_BASE_REF=$github")
  rows=$((rows + 1))
  # env -u first: a base the caller's own environment carries (this runs inside
  # a pull request's CI job, where GitHub sets GITHUB_BASE_REF) must not leak in.
  out=$(cd "$work/$repo" && env -u PR_BASE_REF -u GITHUB_BASE_REF "${vars[@]}" \
          bash "$script" 2>/dev/null) || out="exit $?"
  if [ "$out" = "code=$want" ]; then
    printf '  ok    %s: %s\n' "$label" "$out"
  else
    printf '  FAIL  %s: got %s, wanted code=%s\n' "$label" "${out:-nothing}" "$want"
    fails=$((fails + 1))
  fi
}

row "a push to main builds"                          notes push         -        -        true
row "Markdown no build reads, into main"             notes pull_request main     main     false
row "C++ into main"                                  cpp   pull_request main     main     true
row "a document the code quotes, into main"          input pull_request main     main     true
row "a document at the end of a quoted path"         path  pull_request main     main     true
row "a document a CMake file installs"               cmake pull_request main     main     true
row "a document a CMake comment names"               comment pull_request main   main     false
row "a document only a validator reads"              validator pull_request main main     false
row "Markdown in docs/format, read as a folder"      format pull_request main    main     true
row "a log under collab"                             log   pull_request main     main     false
row "Markdown outside docs and collab"               elsewhere pull_request main main     true
row "a picture under docs"                           picture pull_request main   main     true
row "a document the code quotes, deleted"            delete pull_request main    main     true
row "a .cpp renamed to Markdown, into main"          rename pull_request main    main     true
row "HEAD is not a merge commit"                     flat  pull_request main     main     true
# The stack's top (review of 19 November): its base is the pull request below
# it, it lands with no new run, so Markdown alone must still build everything.
row "Markdown only, stacked on another branch"       notes pull_request window/x window/x true
row "stacked, only GitHub's base given"              notes pull_request -        window/x true
row "stacked, only the passed-in base given"         notes pull_request window/x -        true
row "into main, only GitHub's base given"            notes pull_request -        main     false
row "into main, only the passed-in base given"       notes pull_request main     -        false
row "the two bases disagree"                         notes pull_request window/x main     true
row "the two bases disagree, the other way"          notes pull_request main     window/x true
row "no base at all"                                 notes pull_request -        -        true
row "a branch whose name begins with main"           notes pull_request main-old main-old true
row "C++ stacked on another branch"                  cpp   pull_request window/x window/x true

# files LABEL WANT NAME...: the --files form, on the notes repository.
files() {
  local label=$1 want=$2 out; shift 2
  rows=$((rows + 1))
  out=$(cd "$work/notes" && printf '%s\n' "$@" \
          | env -u GITHUB_EVENT_NAME bash "$script" --files HEAD 2>/dev/null) || out="exit $?"
  if [ "$out" = "code=$want" ]; then
    printf '  ok    --files, %s: %s\n' "$label" "$out"
  else
    printf '  FAIL  --files, %s: got %s, wanted code=%s\n' "$label" "${out:-nothing}" "$want"
    fails=$((fails + 1))
  fi
}
files "two documents"                false "$notes" "adi_daw/collab/log.$md"
files "a document and a .cpp"        true  "$notes" adi_daw/src/a.cpp
files "a document the code quotes"   true  "$docs/$input_doc"
files "no file at all"               true  ""

# Where a leg can read a document from, and how it can write the name (second
# look of 23 December: single quotes, no quotes and five places were missed).
# reader LABEL WANT FILE TEXT: FILE with TEXT, where @ stands for the document's
# name. Each row has a document of its own, so no row answers for another.
readers_repo="$work/readers"
mkdir -p "$readers_repo/$docs"
git -C "$readers_repo" init -q
reader() {
  local label=$1 want=$2 file=$3 name out
  rows=$((rows + 1))
  name="READER-$rows.$md"
  mkdir -p "$readers_repo/$(dirname "$file")"
  printf '%s\n' "${4//@/$name}" > "$readers_repo/$file"
  git -C "$readers_repo" add -A
  git -C "$readers_repo" commit -q -m "$rows"
  out=$(cd "$readers_repo" && printf '%s\n' "$docs/$name" \
          | bash "$script" --files HEAD 2>/dev/null) || out="exit $?"
  if [ "$out" = "code=$want" ]; then
    printf '  ok    named %s: %s\n' "$label" "$out"
  else
    printf '  FAIL  named %s: got %s, wanted code=%s\n' "$label" "${out:-nothing}" "$want"
    fails=$((fails + 1))
  fi
}
q='"'
reader "in single quotes by a Python test"     true  adi_daw/tests/x.py        "open('@')"
reader "in double quotes by a test"            true  adi_daw/tests/x.cpp       "open($q@$q);"
reader "without quotes by a script"            true  adi_daw/tools/x.sh        "cat $docs/@"
reader "without quotes, a comment after it"    true  adi_daw/tools/y.sh        "cat $docs/@ # the notes"
reader "by the agent's tests"                  true  adi_daw/agent/tests/a.ts  "open($q@$q)"
reader "by the packaging"                      true  adi_daw/packaging/p.sh    "cp ${q}docs/@$q x"
reader "by the content's scripts"              true  adi_daw/content/c.py      "open('docs/@')"
reader "by the drivers"                        true  adi_daw/drivers/d.ps1     "Get-Content docs/@"
reader "by a step of ci.yml"                   true  .github/workflows/ci.yml  "        run: cat $docs/@"
reader "by a step of ui.yml"                   true  .github/workflows/ui.yml  "        run: cat $docs/@"
reader "by a workflow no leg belongs to"       false .github/workflows/other.yml "        run: cat $docs/@"
reader "in a // comment only"                  false adi_daw/src/c.cpp         "    // the rule is in docs/@"
reader "in a block comment only"               false adi_daw/src/d.cpp         " * see docs/@, section 2"
reader "in a # comment only"                   false adi_daw/tools/z.py        "    # see docs/@"
reader "in a comment of ci.yml only"           false .github/workflows/ci.yml  "      # see docs/@"
reader "by a script, as a pattern with a star" true  adi_daw/tools/s.sh        "  */@) cat \$1 ;;"
reader "by a longer name that ends in it"      true  adi_daw/tools/l.sh        "cat docs/OLD-@"
reader "by nothing"                            false adi_daw/src/e.cpp         "int e;"
if [ "$rows" -lt "$ROWS_AT_LEAST" ]; then
  printf '  FAIL  only %d rows ran; there were %d on 23 December\n' "$rows" "$ROWS_AT_LEAST"
  fails=$((fails + 1))
fi

printf '\n%s -- %d of %d row(s) wrong\n' "$([ $fails = 0 ] && echo PASS || echo FAILED)" "$fails" "$rows"
[ "$fails" = 0 ]
