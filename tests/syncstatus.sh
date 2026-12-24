#!/bin/bash
# Every upstream commit up to the pin is on this branch, once and in order.
#
# Upstream's commits are taken one at a time, each as one `sync(scope): ... (<sha>)`
# commit that also moves tests/UPSTREAM_BASE to it. Nothing in git ties the two
# histories together: a commit skipped, taken twice or taken out of order leaves a
# tree that builds, benches and passes every other gate until the missing change
# is the one that matters. This reads the record and compares:
#
#   1. THE PIN is a full commit id on upstream's master, at or after the fork point.
#   2. THE LIST. The ids in the sync subjects since the fork point are upstream's
#      commits from there to the pin: the same ones, in the same order.
#   3. EACH SYNC COMMIT moves the pin to the commit it names and keeps its author.
#   4. THE ANCHOR. The newest `Bench:` footer here is the newest one at the pin.
#
# What it cannot see is whether a commit was carried well: a body that refuses a
# part says so in prose. It prints how many upstream commits are not carried yet,
# and that is a worklist, not a finding.
#
# Usage: syncstatus.sh [<upstream-ref>]     default: upstream/master, else master
#
# Exit codes:  0 clean   1 findings   2 skipped

set -u
set -o pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$ROOT" || exit 2

skip() { echo "syncstatus: SKIPPED -- $*" >&2; exit 2; }

git rev-parse --git-dir >/dev/null 2>&1 || skip "not a repository"
REF=${1:-}
if [ -z "$REF" ]; then
    for r in refs/remotes/upstream/master refs/heads/master; do
        git rev-parse -q --verify "$r" >/dev/null && { REF=$r; break; }
    done
fi
[ -n "$REF" ] || skip "no upstream/master and no master to read upstream from"
git rev-parse -q --verify "$REF^{commit}" >/dev/null || skip "$REF is not a commit here"

rc=0
note() { echo "syncstatus: $*"; rc=1; }

PIN=$(tr -d '[:space:]' < tests/UPSTREAM_BASE)
[[ $PIN =~ ^[0-9a-f]{40}$ ]] || { note "tests/UPSTREAM_BASE is not one full commit id"; exit 1; }
git cat-file -e "$PIN^{commit}" 2>/dev/null \
    || skip "the pin ${PIN:0:9} is not in this clone; fetch upstream's master"
FORK=$(git merge-base HEAD "$REF") || skip "HEAD and $REF share no history"
git merge-base --is-ancestor "$PIN" "$REF" || { note "the pin ${PIN:0:9} is not on $REF"; exit 1; }
git merge-base --is-ancestor "$FORK" "$PIN" || { note "the pin is behind the fork point ${FORK:0:9}"; exit 1; }

WANT=$(git rev-list --reverse --topo-order "$FORK..$PIN")
GOT=""
while IFS=$'\t' read -r commit author subject; do
    short=${commit:0:9}
    if ! [[ $subject =~ \(([0-9a-f]{9})\)$ ]]; then
        note "$short names no upstream commit: $subject"
        continue
    fi
    sha=$(git rev-parse -q --verify "${BASH_REMATCH[1]}^{commit}") \
        || { note "$short names ${BASH_REMATCH[1]}, which is no commit"; continue; }
    GOT+="$sha"$'\n'
    [ "$(git show "$commit:tests/UPSTREAM_BASE" 2>/dev/null | tr -d '[:space:]')" = "$sha" ] \
        || note "$short carries ${sha:0:9} and leaves the pin elsewhere"
    [ "$(git show -s --format=%an "$sha")" = "$author" ] \
        || note "$short is by $author, and ${sha:0:9} by $(git show -s --format=%an "$sha")"
done < <(git log --reverse --topo-order --format='%H%x09%an%x09%s' "$FORK..HEAD" \
         | awk -F'\t' '$3 ~ /^sync(\([^)]*\))?!?: /')
GOT=${GOT%$'\n'}

if [ "$WANT" != "$GOT" ]; then
    note "the sync commits are not upstream's from ${FORK:0:9} to ${PIN:0:9} (< upstream, > here):"
    diff <(cut -c1-9 <<< "$WANT") <(cut -c1-9 <<< "$GOT") | grep '^[<>]' | head -20
fi

# A here-string, not a pipe from git log: `grep -m1` closes the pipe on the first
# match and git log dies of SIGPIPE, which pipefail reports as a failure.
anchor() {
    local bodies
    bodies=$(git log --format=%b "$1")
    grep -m1 -oE '^Bench: *[1-9][0-9]{5,7}$' <<< "$bodies" | grep -oE '[0-9]+'
}
HERE=$(anchor HEAD || true)
THERE=$(anchor "$PIN" || true)
[ "$HERE" = "$THERE" ] || note "the anchor is ${HERE:-none} here and ${THERE:-none} at the pin"

echo "syncstatus: pin ${PIN:0:9}, $(grep -c . <<< "$WANT") upstream commit(s) since the fork point ${FORK:0:9}, anchor ${HERE:-none}"
echo "syncstatus: $(git rev-list --count "$PIN..$REF") commit(s) of ${REF#refs/*/} not carried yet"
git log --reverse --format='  %h %s' "$PIN..$REF" | head -40
[ "$rc" = 0 ] && echo "syncstatus: clean"
exit "$rc"
