#!/bin/bash
# Decompose the cost of two revisions per component, deterministically.
#
# tests/perfcounters.sh says WHETHER the machine executed the program
# differently. This says WHERE. It runs callgrind with the cache and branch
# simulators on both sides, sums self cost per symbol, groups the symbols into
# components (tests/perfcomponents.tsv) and prints instructions, D1 read misses
# and branch mispredicts for each -- with the winner named.
#
# EVERY NUMBER HERE IS DETERMINISTIC. callgrind simulates, so two runs of the
# same binary give the same counts and a component difference of any size is
# real rather than thermal noise. That is what pays for the simulator's
# order-of-magnitude slowdown, and it is why the depth stays small; the tie band
# below is about layout, not about measurement error.
#
# AND EVERY NUMBER HERE IS A MODEL. The cache simulator is a two-level
# approximation with a fixed geometry -- it is not this machine's cache, it
# cannot see the prefetcher, and it knows nothing about out-of-order execution.
# It ranks locality; it does not predict time. When the two axes disagree,
# tests/perfcounters.sh is measuring the hardware and this one is measuring a
# model of it.
#
# callgrind implements no AVX-512, so this tops out at avx2 -- which is exactly
# why perfcounters.sh exists beside it.
#
# Exit codes:  0 reported   1 VOID (the node counts differ), or a component matched
#              on one side only   2 skipped, or the profiles could not be grouped

set -u
set -o pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$ROOT" || exit 2

ARCH=${ARCH:-x86-64-avx2}
DEPTH=${DEPTH:-8}
TT=${TT:-16}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
COMP=${COMP:-gcc}
COMPONENTS=${COMPONENTS:-tests/perfcomponents.tsv}
SYZYGY=
FENS_OVERRIDE=
PGO=0
DEPTH_GIVEN=0

usage() {
    cat <<'EOF'
usage: tests/perfdecomp.sh [<base-rev>] [<head-rev>] [options]

  <base-rev>    default: the commit in tests/UPSTREAM_BASE, the upstream pin
  <head-rev>    default: HEAD

  --depth N     bench depth (default 8; callgrind simulates every instruction,
                so keep it small)
  --arch ARCH   build architecture (default x86-64-avx2; avx512 is not available
                to callgrind at all)
  --comp C      gcc or clang (default gcc)
  --syzygy DIR  decompose a PROBING workload instead of the bench list, with
                SyzygyPath pointed at DIR. The bench list opens no tablebase, so
                without this every tablebase row MATCHES NOTHING and the reader
                that a probing search spends a quarter of its time in is absent
                from the decomposition. An empty DIR SKIPS.
  --fens FILE   the positions the probing workload runs (default:
                tests/tbprobe.fens, which is 4-man). THE CORPUS AND THE POSITIONS
                ARE ONE CHOICE: 4-man positions against a 5-man corpus leave the
                big table unread, 5-man positions against a 3-4-man corpus find
                no table at all, and both run clean while decomposing something
                other than what the report says.
  --pgo         build both sides with profile-guided optimisation, which is what
                ships. Roughly 3x slower to build, and the only way this axis
                sees the lane a player runs.
  --jobs N      parallel build jobs (default: nproc)
EOF
}

POS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --depth) DEPTH=$2; DEPTH_GIVEN=1; shift 2 ;;
        --arch)  ARCH=$2; shift 2 ;;
        --comp)  COMP=$2; shift 2 ;;
        --syzygy) SYZYGY=$2; shift 2 ;;
        --fens)  FENS_OVERRIDE=$2; shift 2 ;;
        --pgo)   PGO=1; shift ;;
        --jobs)  JOBS=$2; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        -*) echo "perfdecomp: unknown argument: $1" >&2; usage >&2; exit 2 ;;
        *) POS+=("$1"); shift ;;
    esac
done

# A probing run wants depth, not breadth: the positions have few men and the
# search converges early. Keep this the same default tests/perfbudget.sh and
# tests/fingerprint.sh use, so a component split, an instruction ratio and a call
# count describe ONE workload rather than three.
[ -n "$SYZYGY" ] && [ "$DEPTH_GIVEN" = "0" ] && DEPTH=14

# --fens without --syzygy would name positions for a workload that never runs,
# and the run would silently decompose the bench list instead.
[ -z "$FENS_OVERRIDE" ] || [ -n "$SYZYGY" ] || {
    echo "perfdecomp: --fens names the probing workload's positions and needs --syzygy" >&2
    exit 2; }

command -v valgrind >/dev/null || { echo "perfdecomp: SKIPPED -- valgrind is not installed" >&2; exit 2; }
command -v python3 >/dev/null || { echo "perfdecomp: SKIPPED -- no python3" >&2; exit 2; }
[ -f "$COMPONENTS" ] || { echo "perfdecomp: SKIPPED -- no $COMPONENTS" >&2; exit 2; }

case "$ARCH" in
    *avx512*|*vnni512*)
        echo "perfdecomp: SKIPPED -- callgrind implements no AVX-512; use perfcounters.sh there" >&2
        exit 2 ;;
esac

BASE=${POS[0]:-}
HEAD_REV=${POS[1]:-HEAD}
if [ -z "$BASE" ]; then
    BASE=$(tr -d '[:space:]' < tests/UPSTREAM_BASE)
    git cat-file -e "$BASE^{commit}" 2>/dev/null || {
        echo "perfdecomp: SKIPPED -- the pin ${BASE:-<empty>} is not in this clone; fetch upstream" >&2
        exit 2; }
fi
BASE_SHA=$(git rev-parse --short "$BASE") || exit 2
HEAD_SHA=$(git rev-parse --short "$HEAD_REV") || exit 2

WORK=$(mktemp -d) || exit 2
# shellcheck disable=SC2329
# invoked by `trap cleanup EXIT INT TERM` below, which shellcheck cannot see
cleanup() {
    for d in "$WORK"/wt-*; do
        [ -d "$d" ] && git worktree remove --force "$d" >/dev/null 2>&1
    done
    rm -rf "$WORK"
}
trap cleanup EXIT

# ------------------------------------------------------- the probing workload
#
# BENCH_ARGS is empty for the default list and names a file for --syzygy. The
# file is assembled rather than committed, because its first line names a
# directory only the caller knows and a committed absolute path works on exactly
# one machine.
#
# An empty or missing corpus SKIPS. A probing decomposition taken with no tables
# loaded is the bench list wearing a different name, and every tablebase row
# would report MATCHED NOTHING while looking like a measured zero.
#
# WHAT IS INSIDE THE MEASURED REGION. The SyzygyPath line runs as the first bench
# command, so mapping the tables is decomposed too -- it lands in the tablebase
# rows beside the probing. That is honest for a per-component split, where the
# question is where the work is rather than what one change moved; read the
# `tablebase probe` row as reader plus loader on a probing profile.
BENCH_ARGS=()
if [ -n "$SYZYGY" ]; then
    SYZYGY_ABS=$(cd "$SYZYGY" 2>/dev/null && pwd) \
        || { echo "perfdecomp: SKIPPED -- --syzygy: no such directory: $SYZYGY" >&2; exit 2; }
    SYZYGY=$SYZYGY_ABS
    ls "$SYZYGY"/*.rtbw >/dev/null 2>&1 \
        || { echo "perfdecomp: SKIPPED -- --syzygy: no .rtbw in $SYZYGY -- run tests/tbfetch.sh" >&2; exit 2; }
    FENS=${FENS_OVERRIDE:-$PWD/tests/tbprobe.fens}
    [ -f "$FENS" ] \
        || { echo "perfdecomp: SKIPPED -- --syzygy: $FENS is missing" >&2; exit 2; }

    BENCH_FILE=$WORK/tbprobe.bench
    {
        echo "setoption name SyzygyPath value $SYZYGY"
        grep -vE '^[[:space:]]*#|^[[:space:]]*$' "$FENS"
    } > "$BENCH_FILE"
    [ "$(grep -cve '^setoption' "$BENCH_FILE")" != "0" ] \
        || { echo "perfdecomp: SKIPPED -- --syzygy: $FENS holds no positions" >&2; exit 2; }

    BENCH_ARGS=( "$BENCH_FILE" depth )
fi

echo "perfdecomp: base=$BASE_SHA head=$HEAD_SHA arch=$ARCH comp=$COMP depth=$DEPTH mode=$([ "$PGO" = 1 ] && echo pgo || echo O3) workload=$([ -n "$SYZYGY" ] && echo probing || echo bench-list)"
if [ -n "$SYZYGY" ]; then
    # The men count is read off the corpus rather than asserted in a sentence:
    # the sentence that said "4-man" was true when it was written and went false
    # the day a bigger corpus arrived. Block count scales with table size, so a
    # cost decomposed here bounds the same cost on anything bigger FROM BELOW.
    # shellcheck disable=SC2012
    # a gate-controlled corpus directory; the filenames are fixed and space-free
    CORPUS_MEN=$(ls "$SYZYGY"/*.rtbw | sed 's|.*/||; s|\.rtbw$||; s|v||' \
                 | awk '{ if (length($0) > m) m = length($0) } END { print m }')
    echo "perfdecomp: probing $(grep -cve '^setoption' "$BENCH_FILE") positions from $(basename "$FENS"), corpus ${CORPUS_MEN}-man ($SYZYGY)"
fi
echo

# The base is UPSTREAM's own commit by default, and the ports build and profile that commit
# too, so its binary and its profile are shared and taken once. Only without a profile: that
# build is the one this script's own recipe makes, byte for byte, and a PGO build is not.
# Anything else -- a refish base, a probing workload, no bash 4 -- is built and profiled here.
shared_profile() {
    local oracle
    local out
    [ "$PGO" = 0 ] && [ ${#BENCH_ARGS[@]} -eq 0 ] || return 1
    git merge-base --is-ancestor "$BASE_SHA" master 2>/dev/null || return 1
    oracle=$(ORACLE_COMP=$COMP ORACLE_ARCH=$ARCH ORACLE_JOBS=$JOBS \
             tests/upstream_oracle.sh "$BASE_SHA") || return 1
    out=$(tests/oracle_profile.sh "$oracle" "$TT" 1 "$DEPTH") || return 1
    cp "$out" "$WORK/cg.base" && cp "$out.log" "$WORK/run-base.log" || return 1
    cat "$out.nodes"
}

profile() {  # side -> writes $WORK/cg.$side, echoes the node count
    local side=$1
    local rev
    local dir
    rev=$([ "$side" = base ] && echo "$BASE_SHA" || echo "$HEAD_SHA")
    if [ "$side" = base ] && shared_profile; then return 0; fi
    dir="$WORK/wt-$side/src"
    git worktree add --detach "$WORK/wt-$side" "$rev" >/dev/null 2>&1 || return 1
    cp src/*.nnue "$WORK/wt-$side/src/" 2>/dev/null
    local target=build
    [ "$PGO" = 1 ] && target=profile-build
    ( cd "$dir" && make -j"$JOBS" "$target" ARCH="$ARCH" COMP="$COMP" ) \
      > "$WORK/build-$side.log" 2>&1 || return 1
    ( cd "$dir" && valgrind --tool=callgrind --callgrind-out-file="$WORK/cg.$side" \
        --cache-sim=yes --branch-sim=yes \
        ./stockfish bench "$TT" 1 "$DEPTH" "${BENCH_ARGS[@]}" ) \
      > "$WORK/run-$side.log" 2>&1 || return 1
    grep -oE 'Nodes searched *: *[0-9]+' "$WORK/run-$side.log" | grep -oE '[0-9]+$'
}

echo "  profiling base ($BASE_SHA) under callgrind ..."
nb=$(profile base) || { echo "perfdecomp: SKIPPED -- base did not build or profile" >&2; exit 2; }
echo "  profiling head ($HEAD_SHA) under callgrind ..."
nh=$(profile head) || { echo "perfdecomp: SKIPPED -- head did not build or profile" >&2; exit 2; }

if [ -z "$nb" ] || [ -z "$nh" ]; then
    echo "perfdecomp: SKIPPED -- a profile produced no node count" >&2
    exit 2
fi
if [ "$nb" != "$nh" ]; then
    echo "  VOID -- base searched $nb nodes, head searched $nh."
    echo "  A different tree is not a cheaper one. Fix the behaviour change first."
    exit 1
fi
echo "  nodes $nb on both sides"
echo

# Whole-program totals, from valgrind's own summary rather than re-derived.
echo "== whole program (arch=$ARCH, depth=$DEPTH) =="
for ev in "I   refs" "D1  misses" "LLd misses" "Branches" "Mispredicts"; do
    # Strip valgrind's `==PID==` prefix FIRST. Without that the first number on
    # the line is the process id, and every row reports the pid of each side --
    # which looks like a plausible near-1.0 ratio.
    # Take the number AFTER the colon. `D1  misses` contains a digit, so
    # matching the first number on the whole line reports 1 for that row.
    b=$(sed 's/^==[0-9]*== //' "$WORK/run-base.log" | grep -m1 "^$ev:" \
        | sed 's/^[^:]*: *//' | grep -oE '[0-9,]+' | head -1 | tr -d ',')
    h=$(sed 's/^==[0-9]*== //' "$WORK/run-head.log" | grep -m1 "^$ev:" \
        | sed 's/^[^:]*: *//' | grep -oE '[0-9,]+' | head -1 | tr -d ',')
    [ -n "$b" ] && [ -n "$h" ] && [ "$b" != 0 ] && \
      awk -v e="$ev" -v b="$b" -v h="$h" 'BEGIN{
        r=h/b; w=(r<0.9995)?"refish":((r>1.0005)?"upstream":"tie");
        printf "  %-13s %16d %16d  %.4f  %s\n", e, b, h, r, w }'
done

echo
echo "== per component =="
python3 tests/perfdecomp.py "$WORK/cg.base" "$WORK/cg.head" "$COMPONENTS"
rcpy=$?

echo
echo "perfdecomp: base=$BASE_SHA head=$HEAD_SHA arch=$ARCH comp=$COMP mode=$([ "$PGO" = 1 ] && echo pgo || echo O3) workload=$([ -n "$SYZYGY" ] && echo probing || echo bench-list)"
# Three outcomes, and they are not interchangeable. Collapsing them all to
# SKIPPED tells a reader "the tool was absent" when what happened is "the two
# profiles are not comparable", and hides a table that WAS printed.
case "$rcpy" in
    0) echo "perfdecomp: reported -- every figure is deterministic and every figure is a model"
       exit 0 ;;
    1) echo "perfdecomp: FINDINGS -- a component matched on one side only; that row is"
       echo "perfdecomp: marked X above and excluded from the verdict. The rest stands." >&2
       exit 1 ;;
    *) echo "perfdecomp: VOID -- the profiles could not be grouped; see the reason above" >&2
       exit 2 ;;
esac
