#!/bin/sh
# usage: land_top.sh [--dry-run] [--fixes-main] N -- land a stack through its top PR N.
#
# In order: read main's own runs and stop when main is red; wait for every check of N to finish; a
# job that failed because its runner died (shutdown signal, exit 143, lost communication) is rerun
# once; any other failure stops with the leg's name and the tests that failed; when N is green, read
# main again, then merge_stack.sh retargets N to main and merges the exact commit whose checks were
# read; then wait for main's own run on the merge commit and print it leg by leg. The exit status
# is 0 only when N landed AND that run is green. The PRs below N are then closed by
# close_landed.sh, not here.
#
# MAIN IS READ BEFORE ANYTHING LANDS (the landing rules of 30 November). From 28 to 30 November
# main's own run was red on the heavy macOS legs while pull requests kept landing, each on its own
# green checks: nothing here looked at main. land_read.py beside this file finds the push run of
# ci.yml and of ui.yml that belongs to main's head COMMIT (by SHA, never "the newest run"), and
# prints every leg by name with its conclusion, every time, so the lead's log carries main's state.
# Red, or a leg cancelled or never started: STOP, with every leg that is not green by name, the
# failing tests read from its log, and which legs are newly red since the run before. Still
# running: wait.
#   --fixes-main is the one exception, for the pull request that repairs main. The tool then says
#   in capitals that it lands on a red main by the lead's word, and still prints the red legs.
#
# AFTER THE MERGE IT WAITS FOR MAIN. "Merged" is not the end: main's push run on the merge commit
# is the first build of N together with main as it now is. Its result is printed leg by leg. Any
# leg not green, cancelled and never started included, ends this script non-zero.
#   When N's own run built exactly the tree main now has, heavy macOS legs included, main builds
# nothing (.github/scripts/already_proven.py), or only the Pd leg at 64 bits when that run did not
# have it, as no pull request's had before 24 December. Main's job "already proven: ... run R" names
# that run; land_read.py reads run R again, and main is green only when R holds. A pull request of
# documents alone (Markdown under docs or collab that no leg reads) needs no heavy leg before or
# after.
#
# "Green" for N is decided by land_checks.py beside this file: adi_daw's "gate" check is SUCCESS,
# nothing is pending or failed, the two heavy macOS legs ran and passed when the run built code,
# and Step 7 UI shows three "GUI shell / ..." checks SUCCESS or SKIPPED and a green GUI memory
# check (or its Markdown-only placeholder SKIPPED). The old rule, at least 20 OK checks, applies
# only to a PR whose newest adi_daw run has no "gate" check, only with the same other rules, and
# only when two polls in a row agree.
# THE HEAVY macOS LEGS: ci.yml runs them, and the Pd leg at 64 bits beside them, for a pull request
# only when it carries the label full-ci when the run starts. A label alone starts no run, and one
# given as the pull request is opened is not in its first run. A run that built code without them is
# refused (verdict HEAVY), with what to do: label, then push an empty commit.
# A MISSING Step 7 UI RUN is a pass only when no file N changes is one ui.yml watches. A STACK TOP
# (base not main) must have a Step 7 UI run of its own: ui.yml's paths filter sees only the top's
# diff against the PR below, so a top that touches only adi_daw/collab, a workflow or a .github
# script starts none, and the runs below it are cancelled. In both cases land_checks.py answers
# UI, and this dispatches ui.yml on the head branch, once per head commit, and waits for that run.
# A dispatched run is not in the PR's statusCheckRollup, so it is read with gh run list / gh run
# view and passed to land_checks.py after the PR's JSON.
# A PR that changes only files neither workflow watches (adi_daw/collab) gets no check at all. It
# lands, said loudly, when that answer came twice in a row (verdict UNWATCHED).
# A draft runs no CI, so a draft N is marked ready first.
#
# NO WAIT IS WITHOUT AN END. A check still running is waited for. Three things are not, past ten
# polls in a row: a read of N that fails; no check at all; and checks that have all ended without
# deciding it (a PR that changes only ui.yml has Step 7 UI and never a gate). Each stops and says so.
#
# RERUNS LEAVE A RECORD. When this reruns a job, and when it stops on a failed one, it prints a
# row for collab/win/RERUNS.md: the run, the leg, the failing test. The rule is in that file.
#
# --dry-run reads everything and changes nothing: no ready, no dispatch, no rerun, no retarget, no
# merge, no waiting. It prints what it would do. It also reads a PR that is merged already, and
# then main's run on its merge commit. Exit status: 0 would land now (or landed and main is green
# on it), 1 would stop, 3 would wait. On a red main it is 1 whatever N's checks are doing: the
# real run stops there.
R=arieladi/Adi
SP="$(cd "$(dirname "$0")" && pwd)"
# python3 where it is a real one; on Windows it can be the Store's stub, which only fails.
PY=python3; "$PY" -c '' >/dev/null 2>&1 || PY=python
TAB=$(printf '\t')
usage() { echo "usage: land_top.sh [--dry-run] [--fixes-main] N" >&2; exit 2; }
dry=""; fixes=""; n=""
while [ $# -gt 0 ]; do
  case "$1" in
    --dry-run) dry=1 ;;
    --fixes-main) fixes=1 ;;
    -*) usage ;;
    *) [ -z "$n" ] || usage; n=$1 ;;
  esac
  shift
done
case "$n" in ''|*[!0-9]*) usage ;; esac

now() { date -u +%H:%M; }
# Field $2 of the first line of $1. tr, where Python wrote it: Python on Windows ends its lines
# with CR LF, and the CR would ride on the last field.
field() { printf '%s\n' "$1" | sed -n 1p | cut -f"$2"; }
bar() { echo "=================================================================================="; }

# read_main [COMMIT]: main's own runs, for its head or for COMMIT. Sets main_out (the account for
# the log), main_v (GREEN RED WAIT MISSING, or ERROR when GitHub could not be read) and
# main_running (legs still running).
read_main() {
  main_out=$("$PY" -I "$SP/land_read.py" main --repo "$R" ${1:+--commit "$1"} | tr -d '\r')
  main_v=$(field "$main_out" 2); main_running=$(field "$main_out" 4)
  [ "$(field "$main_out" 1)" = MAIN ] || { main_v=ERROR; main_running=0; }
}
show_main() { printf '%s\n' "$main_out" | sed 1d; }

# main_gate: may N land on main as main is now? 0 yes; 1 not yet, ask again; 2 no, stop. Prints
# main leg by leg whenever the answer is one to act on (land, or stop) and whenever it changed;
# while it only waits, one line.
main_last=""; main_polls=0
main_gate() {
  read_main
  case "$main_v" in WAIT|MISSING|ERROR) quiet=1 ;; *) quiet="" ;; esac
  if [ -n "$quiet" ] && [ "$main_v" = "$main_last" ]; then echo "$(now) main is still $main_v ($main_running legs running)"
  else echo "$(now) main, read before #$n lands:"; show_main; fi
  main_last=$main_v
  case "$main_v" in
  GREEN)
    main_polls=0; return 0 ;;
  RED)
    if [ -n "$fixes" ]; then
      bar
      echo "LANDING #$n ON A RED MAIN, BY THE LEAD'S WORD (--fixes-main)."
      echo "Main's legs that are not green are listed above. #$n is the pull request that repairs main."
      bar
      return 0
    fi
    echo "STOP: main is RED, so #$n does not land. The legs that are not green are named above."
    echo "  Repair main first. The pull request that repairs it lands with: land_top.sh --fixes-main N"
    return 2 ;;
  WAIT)
    main_polls=0
    if [ -n "$fixes" ]; then
      bar
      echo "MAIN'S OWN RUN IS STILL GOING AND IS NOT WAITED FOR, BY THE LEAD'S WORD (--fixes-main)."
      bar
      return 0
    fi
    return 1 ;;
  *)
    # MISSING: main's head should have a run and has none (not created yet?). ERROR: no answer.
    main_polls=$((main_polls + 1))
    if [ "$main_v" = MISSING ] && [ -n "$fixes" ]; then
      bar
      echo "MAIN'S HEAD HAS NO RUN OF ITS OWN TO READ; LANDING #$n BY THE LEAD'S WORD (--fixes-main)."
      bar
      return 0
    fi
    if [ $main_polls -ge 10 ]; then
      echo "STOP: main's own run could not be read ($main_v) in $main_polls tries: #$n does not land on a main nobody read"
      return 2
    fi
    return 1 ;;
  esac
}

# after_merge: wait for main's own run on N's merge commit and print it leg by leg. Exits.
after_merge() {
  mc=$(gh pr view "$n" --repo $R --json mergeCommit --jq '.mergeCommit.oid // empty' 2>/dev/null)
  if [ -z "$mc" ]; then echo "STOP: #$n is merged, but its merge commit could not be read: main's run on it was not checked"; exit 1; fi
  echo "$(now) #$n is on main as $mc. Now main's own run on that commit:"
  polls=0; missing=0; said_red=""
  while :; do
    read_main "$mc"
    case "$main_v" in
    GREEN)
      show_main
      echo "$(now) main is GREEN on $mc (#$n): every leg passed, here or in the run named above"; exit 0 ;;
    RED)
      if [ "${main_running:-0}" = 0 ] || [ -n "$1" ]; then
        show_main
        echo "STOP: main is RED on $mc, the merge of #$n. The legs that are not green are named above."
        echo "  A rerun needs its line in collab/win/RERUNS.md first; the rule is in that file."
        exit 1
      fi
      # Known red already; the rest is still wanted in the log, leg by leg.
      [ -n "$said_red" ] || { show_main; echo "$(now) main is RED already on $mc; waiting for the legs still running, then stopping"; said_red=1; } ;;
    MISSING|ERROR)
      missing=$((missing + 1))
      if [ $missing -ge 10 ] || [ -n "$1" ]; then
        show_main
        echo "STOP: main's own run on $mc (#$n) could not be read ($main_v): its result is not known"
        exit 1
      fi ;;
    *) missing=0 ;;
    esac
    if [ -n "$1" ]; then
      show_main
      echo "main's run on $mc is still going ($main_running legs): not waited for here"; exit 3
    fi
    polls=$((polls + 1))
    # Seven hours: a job's own limit is six.
    if [ $polls -ge 140 ]; then show_main; echo "STOP: main's run on $mc (#$n) did not end in seven hours"; exit 1; fi
    [ $((polls % 10)) -ne 1 ] || echo "$(now) main on $mc: $main_v, $main_running legs running"
    sleep 180
  done
}

show_legs() { printf '%s\n' "$j" | awk -F'\t' '$1=="LEG"{printf "    %-12s%s: %s\n",$2,$3,$4}'; }
not_green_legs() { printf '%s\n' "$j" | awk -F'\t' '$1=="LEG" && $2!="SUCCESS" && $2!="SKIPPED" && $2!="PENDING"{printf "    %-12s%s: %s  %s\n",$2,$3,$4,$5}'; }
# What land_read.py why found: the account for the log, and the rows for RERUNS.md with their
# last cell filled in.
account() { printf '%s\n' "$1" | sed 1d | grep -v "^ROW$TAB"; }
rows() { printf '%s\n' "$1" | awk -F'\t' '$1=="ROW"{print $2}' | sed "s/WHAT WAS DONE/$2/"; }
# A read of N that failed is said, and asked again. Ten in a row stop the landing: a number that is
# no pull request, gh signed out, or a Python that does not start was asked for every two minutes
# for ever, without a word. In a dry run nothing is retried: say what could not be read and end.
fails=0
again() {
  if [ -n "$dry" ]; then echo "DRY RUN: could not read #$n from GitHub ($1)"; exit 1; fi
  fails=$((fails + 1))
  echo "$(now) #$n: GitHub could not be read ($1), $fails in a row"
  if [ $fails -ge 10 ]; then
    echo "STOP: #$n could not be read from GitHub $fails times in a row ($1). Is $n a pull request of $R, is gh signed in, does $PY start?"
    exit 1
  fi
  sleep 120
}

# How a dry run that would wait ends: 3, unless main was red above. The real run stopped there
# and never read N, so the answer is 1, "would stop", whatever N's checks are doing.
dry_wait() {
  [ -z "$would_stop" ] || { echo "DRY RUN: the real run stopped at the red main above: would STOP, not wait"; exit 1; }
  exit 3
}

echo "$(now) land_top.sh #$n${fixes:+ --fixes-main}${dry:+ (DRY RUN: it reads, and changes nothing)}"
would_stop=""
main_gate
case $? in 2) [ -n "$dry" ] || exit 1; would_stop=1; echo "DRY RUN: would STOP here; reading on" ;; esac

rerun_done=""; cancel_rerun_done=""; twice=""; ui_sha=""; ui_waits=0; empty=0; idle=0; merged=""; said=""
while :; do
  s=$(gh pr view "$n" --repo $R --json state,isDraft,baseRefName,headRefName,headRefOid --jq '"\(.state) \(.isDraft) \(.baseRefName) \(.headRefName) \(.headRefOid)"' 2>/dev/null)
  # Git forbids * ? [ in a ref name, so the unquoted split cannot glob.
  set -- $s; state=${1:-}; draft=${2:-}; base=${3:-}; head=${4:-}; sha=${5:-}
  [ -n "$sha" ] || { again "the pull request"; continue; }
  case "$state" in
  MERGED)
    if [ -z "$dry" ]; then echo "$n already merged"; after_merge once; fi
    merged=1; echo "DRY RUN: #$n is merged already; its checks are read as if it were open" ;;
  CLOSED) echo "STOP: #$n is closed, not merged"; exit 1 ;;
  esac
  if [ "$state $draft" = "OPEN true" ]; then
    if [ -n "$dry" ]; then echo "DRY RUN: #$n is a draft: would mark it ready (a draft runs no CI) and wait for its run"; dry_wait; fi
    gh pr ready "$n" --repo $R >/dev/null 2>&1 || { echo "STOP: $n is a draft and could not be marked ready"; exit 1; }
    echo "$(now) $n marked ready (a draft runs no CI)"
    sleep 120; continue
  fi
  # A dispatched Step 7 UI run on this head commit, if there is one (newest first).
  uj=""
  id=$(gh run list --repo $R --workflow ui.yml --event workflow_dispatch --branch "$head" --commit "$sha" --limit 1 --json databaseId --jq '.[0].databaseId // empty' 2>/dev/null) || { again "the dispatched runs"; continue; }
  if [ -n "$id" ]; then
    ui_sha=$sha
    uj=$(gh run view "$id" --repo $R --json databaseId,headSha,status,conclusion,url,jobs --jq '{databaseId,headSha,status,conclusion,url,jobs:[.jobs[]|{name,status,conclusion,startedAt,completedAt,url}]}' 2>/dev/null) || { again "run $id"; continue; }
  fi
  j=$( { gh pr view "$n" --repo $R --json statusCheckRollup,baseRefName,headRefOid,files,changedFiles 2>/dev/null; printf '%s\n' "$uj"; } | "$PY" -I "$SP/land_checks.py" ${merged:+--merged}) || { again "its checks"; continue; }
  j=$(printf '%s' "$j" | tr -d '\r')
  v=$(field "$j" 1)
  bad=$(field "$j" 3); cancelled=$(field "$j" 4)
  gate=$(field "$j" 6); gate_url=$(field "$j" 7)
  # The checks belong to the head the SAME answer names. If the head moved between the two reads
  # above, $sha is not the commit these checks are of: read again.
  [ "$(printf '%s\n' "$j" | awk -F'\t' '$1=="HEAD"{print $2}')" = "$sha" ] || { again "a head that moved between two reads"; continue; }
  fails=0
  legs=$(printf '%s\n' "$j" | grep -c "^LEG$TAB")
  case "$v" in LEGACY|UNWATCHED) ;; *) twice="" ;; esac
  case "$v" in UI|CANCELLED|FAILED|GATE|HEAVY|LAND|LEGACY|UNWATCHED) idle=0 ;; esac
  [ -z "$dry" ] || { echo "#$n: head $sha, base $base, verdict $v, $legs checks counted:"; show_legs; }
  case "$v" in
  UI)
    # Everything else is green, but this head has no Step 7 UI run and should have one: the GUI
    # code it carries was never built. Dispatch one on the head branch, once per head commit;
    # workflow_dispatch makes markdown_only.sh answer code=true, so every shell builds.
    if [ -n "$dry" ]; then echo "DRY RUN: #$n has no Step 7 UI run on $sha and is owed one: would dispatch ui.yml on $head and wait for it"; dry_wait; fi
    if [ "$ui_sha" != "$sha" ]; then
      gh workflow run ui.yml --repo $R --ref "$head" >/dev/null 2>&1 || { echo "STOP: $n: could not dispatch Step 7 UI on $head"; exit 1; }
      echo "$(now) $n: Step 7 UI dispatched on $head (its head had no GUI shell run, and its change is one Step 7 UI builds)"
      ui_sha=$sha; ui_waits=0
    else
      ui_waits=$((ui_waits + 1))
      [ $ui_waits -lt 10 ] || { echo "STOP: $n: Step 7 UI was dispatched on $head but no run on $sha appeared"; exit 1; }
    fi ;;
  CANCELLED)
    # A cancelled job (its time limit, or a runner taken away) has proved nothing: it is neither a
    # pass nor a failure of the change. #637 merged on 18 November with its macOS window job
    # cancelled at 15 minutes, because 20 others had passed. Rerun it once; a second cancellation
    # stops the landing.
    w=$("$PY" -I "$SP/land_read.py" why --repo "$R" --label "#$n" $cancelled | tr -d '\r')
    echo "$(now) #$n has cancelled checks:"; account "$w"
    if [ -z "$cancel_rerun_done" ]; then
      if [ -n "$dry" ]; then echo "DRY RUN: would rerun the cancelled jobs once (runs $(field "$w" 3)) and print these rows for collab/win/RERUNS.md:"; rows "$w" "land_top.sh would rerun the cancelled jobs once"; dry_wait; fi
      for r in $(echo "$cancelled" | tr ' ' '\n' | grep -oE "runs/[0-9]+" | cut -d/ -f2 | sort -u); do gh run rerun $r --repo $R --failed >/dev/null 2>&1 && echo "$(now) rerun $r (cancelled job)"; done
      echo "for collab/win/RERUNS.md:"; rows "$w" "land_top.sh reran the cancelled jobs once"
      cancel_rerun_done=1; sleep 300; continue
    fi
    echo "STOP: $n has cancelled checks after a rerun: $cancelled"; exit 1 ;;
  FAILED)
    # Why each one failed: the tests ctest names, or a runner fault. Only a runner fault with no
    # failing test is rerun here, once. A failing test is the lead's to read.
    w=$("$PY" -I "$SP/land_read.py" why --repo "$R" --label "#$n" $bad | tr -d '\r')
    echo "$(now) #$n has failed checks:"; account "$w"
    if [ "$(field "$w" 2)" = 1 ] && [ -z "$rerun_done" ]; then
      if [ -n "$dry" ]; then echo "DRY RUN: every failure is a runner fault: would rerun once (runs $(field "$w" 3)) and print these rows for collab/win/RERUNS.md:"; rows "$w" "land_top.sh would rerun the failed jobs once (runner fault)"; dry_wait; fi
      for r in $(field "$w" 3); do gh run rerun $r --repo $R --failed >/dev/null 2>&1 && echo "$(now) rerun $r (runner fault)"; done
      echo "for collab/win/RERUNS.md:"; rows "$w" "land_top.sh reran the failed jobs once (runner fault)"
      rerun_done=1; sleep 300; continue
    fi
    echo "STOP: $n has failed checks: $bad"
    echo "  A rerun needs its line in collab/win/RERUNS.md first, naming the failing test; a second"
    echo "  failure of the same test opens a register row. The rows, their last cell for the lead:"
    rows "$w" "WHAT WAS DONE"
    exit 1 ;;
  GATE)
    # The gate failed and no leg says why: read the gate's own log.
    echo "STOP: $n: gate is $gate and no other check failed: $gate_url"; exit 1 ;;
  HEAVY)
    echo "STOP: #$n: its newest adi_daw run built code without the heavy macOS legs:"
    printf '%s\n' "$j" | awk -F'\t' '$1=="MISSING"{print "    " $2}'
    echo "  ci.yml runs them for a pull request only when it carries the label full-ci as the run"
    echo "  starts. Without them main's own run, after the merge, is the first to try them."
    echo "  What to do: give #$n the label full-ci, then push an empty commit to $head"
    echo "  (git commit --allow-empty), so a run starts that sees the label. A label alone starts no"
    echo "  run, and a label given as the pull request is opened is not in its first run (#857's"
    echo "  first run had none of the two). Then run land_top.sh $n again."
    echo "  When no leg at all was built (a skipped 'matrix.name' among its checks), the label does"
    echo "  not help: #$n comes from a fork, or its changed files could not all be read (gh lists 100)."
    echo "  Bring its commits in through a branch of this repository. (Or its base was changed after"
    echo "  the run: then the empty commit does help.)"
    ng=$(not_green_legs); [ -z "$ng" ] || { echo "  Its checks that are not green now:"; echo "$ng"; }
    exit 1 ;;
  LAND|LEGACY|UNWATCHED)
    if [ "$v" != LAND ] && [ "$twice" != "$v" ]; then
      twice=$v
      if [ -z "$dry" ]; then sleep 180; continue; fi
      echo "DRY RUN: $v counts only when two polls in a row say it; this is one"
    fi
    if [ "$said" != "$v $sha" ]; then
      # Once for each head, not on every poll while main's own run is waited for.
      said="$v $sha"
      [ -n "$dry" ] || { echo "$(now) #$n: $v at head $sha, base $base, $legs checks counted:"; show_legs; }
      [ "$v" != LEGACY ] || echo "$n: no gate check on its newest run; landed on the old count"
      if [ "$v" = UNWATCHED ]; then
        bar
        echo "#$n LANDS WITH NO BUILD AND NO TEST: every file it changes is outside the paths ci.yml and"
        echo "ui.yml watch, so neither started a run, and none will come."
        bar
      fi
      # What no run built: this head together with the commits of main it does not contain.
      behind=$(gh api "repos/$R/compare/main...$sha" --jq .behind_by 2>/dev/null)
      echo "#$n: commits on main that this head does not contain: ${behind:-not read}. Its checks ran merged into '$base' as that was when they started; main's own run after the merge is the first build of the two together."
    fi
    if [ -n "$merged" ]; then
      echo "DRY RUN: had #$n been open, main would be read here (as above) and merge_stack.sh --sha $sha $n would run"
      after_merge once
    fi
    main_gate
    case $? in
    1) if [ -n "$dry" ]; then echo "DRY RUN: would wait for main's own run, then read #$n again"; dry_wait; fi
       sleep 180; continue ;;
    2) [ -n "$dry" ] || exit 1; would_stop=1; echo "DRY RUN: would STOP here; reading on" ;;
    esac
    if [ -n "$dry" ]; then
      # Its dry run ends non-zero when it can see that the real one would stop: the head moved, or
      # N conflicts with main. Then nothing would merge, and this must not answer "would land".
      sh "$SP/merge_stack.sh" --dry-run --sha "$sha" "$n" || { echo "DRY RUN: merge_stack.sh would stop, so #$n would not merge"; exit 1; }
      echo "DRY RUN: after the merge it would wait for main's own run on the merge commit, print it leg by leg, and exit non-zero unless every leg is green"
      [ -z "$would_stop" ] || exit 1
      exit 0
    fi
    sh "$SP/merge_stack.sh" --sha "$sha" "$n" || { s=$(gh pr view "$n" --repo $R --json state --jq .state); [ "$s" = "MERGED" ] && echo "$n merged after all" || { echo "STOP: $n did not merge ($s)"; exit 1; }; }
    after_merge ;;
  *)
    # WAIT, or an answer this script does not know: nothing decisive yet.
    if [ "$legs" = 0 ]; then
      empty=$((empty + 1))
      [ $empty -lt 10 ] || { echo "STOP: #$n has had no check at all for $empty polls. No run started: its files may be ones no workflow watches while it is a stack top, or GitHub is not starting runs."; exit 1; }
    else empty=0; fi
    if [ -n "$dry" ]; then echo "DRY RUN: #$n is not decided yet ($v, gate $gate): would wait"; ng=$(not_green_legs); [ -z "$ng" ] || echo "$ng"; dry_wait; fi
    # Checks there, none of them running, and still no verdict: nothing left can change the answer
    # but a new run, and none is coming. A pull request that changes only ui.yml is one: Step 7 UI
    # passes, ci.yml does not watch the file, so there is no gate and never will be.
    if [ "$legs" != 0 ] && [ "$(field "$j" 2)" = 0 ]; then
      idle=$((idle + 1))
      if [ $idle -ge 10 ]; then
        echo "STOP: #$n: its $legs checks have all ended and do not decide it ($v, gate $gate), $idle polls in a row."
        echo "  Nothing is running that could. Gate 'none' means ci.yml has no run on this head: no file"
        echo "  it changes is in ci.yml's paths, or GitHub started none. Its checks:"
        show_legs
        echo "  The lead's override, when no gate is owed: merge_stack.sh --checks-not-read $n"
        exit 1
      fi
    else idle=0; fi ;;
  esac
  sleep 180
done
