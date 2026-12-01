#!/bin/sh
# usage: merge_stack.sh [--dry-run] --sha SHA N          (how land_top.sh calls it)
#        merge_stack.sh [--dry-run] --checks-not-read N...   (the lead's override, said loudly)
#
# Merges pull request N onto main: ready, retarget to main, wait for mergeability, merge.
#
# IT MERGES ONLY THE COMMIT WHOSE CHECKS WERE READ (the landing rules of 30 November). SHA is the
# head commit land_top.sh read the checks of. This script stops when N's head is another commit, and
# hands the same SHA to GitHub (gh pr merge --match-head-commit), which refuses the merge when the
# head moved in between. Without --sha it does nothing: a merge by hand of a commit nobody read
# the checks of is what this refuses. --checks-not-read is the way round, for the lead alone: it
# merges each N at the head it has at this moment, pinned the same way, and says in capitals that no
# check was read.
#
# THE RETARGET IS CHECKED. A stack's top has another branch as its base, and a merge lands in the
# BASE. `gh pr edit --base main` used to be trusted; when it failed without a word the stack merged
# into the branch below it and main never got it. Now the base is read again after the retarget and
# the script stops unless it says main. It is read once more after the merge.
#
# WHAT A RETARGET DOES NOT DO: start a run. ci.yml and ui.yml run on opened, synchronize, reopened
# and ready_for_review, not on a changed base. So a stack top's checks are the ones that ran while
# its base was the branch below: GitHub built the top merged into THAT branch, with the workflow
# files of that merge. Nothing built the top merged into main as main is now. land_top.sh prints how
# many commits of main the head lacks, and waits for main's own run after the merge, which is the
# first build of the two together.
#
# --dry-run prints what it would do and changes nothing. It ends 1 where it can see that the real
# run would stop: another head than SHA, or a pull request into main that conflicts with main.
R=arieladi/Adi
usage() {
  echo "usage: merge_stack.sh [--dry-run] --sha SHA N" >&2
  echo "       merge_stack.sh [--dry-run] --checks-not-read N..." >&2
  exit 2
}
dry=""; sha=""; unread=""; prs=""
while [ $# -gt 0 ]; do
  case "$1" in
    --dry-run) dry=1 ;;
    --sha) [ $# -ge 2 ] || usage; sha=$2; shift ;;
    --sha=*) sha=${1#--sha=} ;;
    --checks-not-read) unread=1 ;;
    -*) usage ;;
    *) case "$1" in ''|*[!0-9]*) usage ;; esac; prs="$prs $1" ;;
  esac
  shift
done
[ -n "$prs" ] || usage
if [ -z "$sha" ] && [ -z "$unread" ]; then
  echo "STOP: merge_stack.sh merges only a commit whose checks were read, and was given none."
  echo "  Land through land_top.sh N: it reads the checks and main, and calls this with --sha."
  echo "  The lead's override, for a merge with no check read: merge_stack.sh --checks-not-read N..."
  exit 1
fi
if [ -n "$sha" ]; then
  [ -z "$unread" ] || { echo "STOP: --sha and --checks-not-read contradict each other"; exit 2; }
  case "$sha" in *[!0-9a-f]*) echo "STOP: --sha wants a full commit id, not '$sha'"; exit 2 ;; esac
  [ ${#sha} -eq 40 ] || { echo "STOP: --sha wants a full commit id (40 characters), not '$sha'"; exit 2; }
  set -- $prs
  [ $# -eq 1 ] || { echo "STOP: --sha names one commit, so one pull request; got:$prs"; exit 2; }
fi
[ -z "$dry" ] || echo "DRY RUN: merge_stack.sh reads only and changes nothing"

for n in $prs; do
  d=$(gh pr view "$n" --repo $R --json state,isDraft,baseRefName,headRefOid --jq '"\(.state) \(.isDraft) \(.baseRefName) \(.headRefOid)"' 2>/dev/null)
  state=$(echo "$d" | cut -d' ' -f1); draft=$(echo "$d" | cut -d' ' -f2)
  base=$(echo "$d" | cut -d' ' -f3); head=$(echo "$d" | cut -d' ' -f4)
  [ -n "$head" ] || { echo "STOP: could not read #$n"; exit 1; }
  case "$state" in
    MERGED) echo "$n already merged"; continue ;;
    OPEN) ;;
    *) echo "STOP: $n is $state"; exit 1 ;;
  esac
  want=$sha
  if [ -n "$unread" ]; then
    want=$head
    echo "=================================================================================="
    echo "MERGING #$n AT $head WITH NO CHECK READ, BY THE LEAD'S WORD (--checks-not-read)."
    echo "Nothing here looked at its checks, at main's own run, or at the heavy macOS legs."
    echo "=================================================================================="
  fi
  if [ "$head" != "$want" ]; then
    echo "STOP: $n: the checks were read on $want, and its head is now $head. Read the new head's checks."
    exit 1
  fi
  if [ "$draft" = true ]; then
    if [ -n "$dry" ]; then echo "DRY RUN: would mark $n ready"
    else gh pr ready "$n" --repo $R >/dev/null 2>&1 && echo "$n ready" || { echo "STOP: $n is a draft and could not be marked ready"; exit 1; }
    fi
  fi
  if [ "$base" != main ]; then
    if [ -n "$dry" ]; then
      echo "DRY RUN: would retarget $n from $base to main, read its base again, and stop unless it says main"
    else
      # The answer of this call is not the proof; the base read back is.
      gh pr edit "$n" --repo $R --base main >/dev/null 2>&1
      i=0; b=""
      while [ $i -lt 12 ]; do
        b=$(gh pr view "$n" --repo $R --json baseRefName --jq .baseRefName 2>/dev/null)
        [ "$b" = main ] && break
        sleep 5; i=$((i+1))
      done
      if [ "$b" != main ]; then
        echo "STOP: $n: the retarget to main did not happen: its base still reads '${b:-unreadable}', was $base."
        echo "  A merge now would land in that branch and not in main. Nothing was merged."
        exit 1
      fi
      echo "$n base -> main (was $base), read back: $b"
      echo "  its checks ran while the base was $base: nothing built this head merged into main"
    fi
  fi
  i=0; m=UNKNOWN
  while [ $i -lt 24 ]; do
    m=$(gh pr view "$n" --repo $R --json mergeable --jq .mergeable 2>/dev/null)
    [ -n "$m" ] && [ "$m" != UNKNOWN ] && break
    # GitHub works mergeability out when asked; a dry run asks a few times, not for two minutes.
    [ -z "$dry" ] || [ $i -lt 3 ] || break
    sleep 5; i=$((i+1))
  done
  if [ -n "$dry" ]; then
    echo "DRY RUN: $n reads ${m:-unreadable} against its base $base; anything but MERGEABLE against main would stop"
    # Against main that answer is the one the real run gets, so a conflict is a stop to say now.
    # Against another base it says nothing about main, and UNKNOWN is GitHub still working it out.
    if [ "$base" = main ] && [ -n "$m" ] && [ "$m" != MERGEABLE ] && [ "$m" != UNKNOWN ]; then
      echo "DRY RUN: would STOP: $n is $m against main, so nothing would merge"
      exit 1
    fi
    echo "DRY RUN: would run: gh pr merge $n --repo $R --merge --delete-branch=false --match-head-commit $want"
    echo "DRY RUN: would then read its state, its base and its merge commit, and stop unless MERGED into main"
    continue
  fi
  if [ "$m" != MERGEABLE ]; then echo "STOP: $n is ${m:-unreadable}"; exit 1; fi
  if err=$(gh pr merge "$n" --repo $R --merge --delete-branch=false --match-head-commit "$want" 2>&1 >/dev/null); then
    a=$(gh pr view "$n" --repo $R --json state,baseRefName,mergeCommit --jq '"\(.state) \(.baseRefName) \(.mergeCommit.oid // "")"' 2>/dev/null)
    s=$(echo "$a" | cut -d' ' -f1); b=$(echo "$a" | cut -d' ' -f2); mc=$(echo "$a" | cut -d' ' -f3)
    [ "$s" = MERGED ] || { echo "STOP: $n state ${s:-unreadable} after the merge call"; exit 1; }
    [ "$b" = main ] || { echo "STOP: $n MERGED INTO '$b', NOT INTO main (merge commit ${mc:-unknown})"; exit 1; }
    echo "$n merged ($s) into main as ${mc:-an unread commit}, head $want"
  else
    echo "STOP: merge of $n at $want failed: $(echo "$err" | tr '\n' ' ')"
    exit 1
  fi
done
if [ -n "$dry" ]; then echo "DRY RUN DONE: nothing was changed"; else echo "ALL DONE"; fi
