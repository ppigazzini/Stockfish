#!/bin/bash
# Play this branch against upstream at a fixed time control.
#
# The perf axes measure the engine's cost. This measures the only thing a player
# experiences: games. It builds both revisions, fetches and builds fastchess at
# the revision CI already pins, and plays a match at a fixed time control.
#
# WHAT A MATCH THIS SIZE ESTABLISHES. Not Elo. fastchess prints the error bar
# beside it; compare the two before quoting the figure, because at the game
# counts this gate is meant for the bar is wider than any refactor could move.
# What it does prove is that the engine PLAYS: no crash, no disconnect, no
# illegal move, no forfeit on time, over positions no bench list and no golden
# corpus contains.
#
# Read the liveness lines first and the score last. A score computed over games
# that did not play is a number about the box, not about the engine.
#
# TIMEOUTS ARE THE MEASUREMENT'S HEALTH, NOT A DETAIL. A forfeit on time is a
# game the loser did not play, and on a busy box both sides forfeit at random.
# A background build invalidates a match exactly as it invalidates npsab.sh.
# Any non-zero timeout count is reported as a rig fault, not folded into the
# score.
#
# For an actual strength claim, use fishtest. This is a gate, not a substitute.
#
# Exit codes:  0 played clean   1 a game failed to play   2 skipped

set -u
set -o pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$ROOT" || exit 2

GAMES=${GAMES:-100}
TC=${TC:-4+0.04}
CONCURRENCY=${CONCURRENCY:-4}
ARCH=${ARCH:-x86-64-avx2}
COMP=${COMP:-gcc}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
THREADS=${THREADS:-1}
HASH=${HASH:-16}
# Pin the revision .github/workflows/games.yml pins. A match played against a
# different fastchess is comparing tool behaviour as well as engines, and there
# is one place to bump when CI moves.
FASTCHESS_REF=${FASTCHESS_REF:-894616028492ae6114835195f14a899f6fa237d3}
CACHE=${CACHE:-${TMPDIR:-/tmp}/refish-fastchess}
SYZYGY=
# Empty means the book fastchess ships. It is balanced, which suits a liveness
# gate and suits nothing else: from an equal start most games draw, so the
# result carries almost no information per game. An unbalanced book gives one
# side a real edge in every opening and is what a strength measurement uses;
# pass one with --book. The two are not comparable to each other.
BOOK=${BOOK:-}
# What the two sides are CALLED in the report. This gate takes arbitrary
# revisions, so fixed project names label whatever it was pointed at: a match
# between two other branches came out recorded as refish against upstream.
NAME_BASE=${NAME_BASE:-upstream}
NAME_HEAD=${NAME_HEAD:-refish}

usage() {
    cat <<'EOF'
usage: tests/match.sh [<base-rev>] [<head-rev>] [options]

  <base-rev>       default: the commit in tests/UPSTREAM_BASE, the upstream pin
  <head-rev>       default: HEAD

  --games N        total games, rounded up to an even number (default 100)
  --tc SPEC        fastchess time control (default 4+0.04)
  --concurrency N  parallel games (default 4; more than the box has forfeits games)
  --arch ARCH      build architecture (default x86-64-avx2)
  --comp C         gcc or clang (default gcc)
  --threads N      UCI Threads per engine (default 1)
  --jobs N         parallel build jobs (default: nproc)
  --book FILE      opening book in EPD (default: the balanced one fastchess
                   ships; an unbalanced book is what a strength measurement uses)
  --syzygy DIR     give both engines this SyzygyPath. The bench list never
                   probes, so the tablebase reader is the one hot path no other
                   gate reaches under a clock
  --name-base NAME what to call the base side in the report (default upstream)
  --name-head NAME what to call the head side in the report (default refish)

A match cannot measure strength at the sizes this runs. It measures whether the
engine plays. Compare the Elo against the error bar fastchess prints beside it.
EOF
}

POS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --games)       GAMES=$2; shift 2 ;;
        --tc)          TC=$2; shift 2 ;;
        --concurrency) CONCURRENCY=$2; shift 2 ;;
        --arch)        ARCH=$2; shift 2 ;;
        --comp)        COMP=$2; shift 2 ;;
        --threads)     THREADS=$2; shift 2 ;;
        --jobs)        JOBS=$2; shift 2 ;;
        --book)        BOOK=$2; shift 2 ;;
        --syzygy)  SYZYGY=$2; shift 2 ;;
        --name-base)   NAME_BASE=$2; shift 2 ;;
        --name-head)   NAME_HEAD=$2; shift 2 ;;
        -h|--help)     usage; exit 0 ;;
        -*) echo "match: unknown argument: $1" >&2; usage >&2; exit 2 ;;
        *) POS+=("$1"); shift ;;
    esac
done

command -v git >/dev/null || { echo "match: SKIPPED -- no git" >&2; exit 2; }
command -v make >/dev/null || { echo "match: SKIPPED -- no make" >&2; exit 2; }

BASE=${POS[0]:-}
HEAD_REV=${POS[1]:-HEAD}
if [ -z "$BASE" ]; then
    BASE=$(tr -d '[:space:]' < tests/UPSTREAM_BASE)
    git cat-file -e "$BASE^{commit}" 2>/dev/null || {
        echo "match: SKIPPED -- the pin ${BASE:-<empty>} is not in this clone; fetch upstream" >&2
        exit 2; }
fi
BASE_SHA=$(git rev-parse --short "$BASE") || exit 2
HEAD_SHA=$(git rev-parse --short "$HEAD_REV") || exit 2

# Rounds of two, so each opening is played once from each side. An odd game
# count would give one side an extra white.
ROUNDS=$(( (GAMES + 1) / 2 ))

WORK=$(mktemp -d) || exit 2
# Set before exiting non-zero. The findings path tells the reader the log is the
# evidence, and this is what stops the trap from deleting it one line later:
# the two worktrees are gigabytes of build output and always go, the two logs
# are kilobytes and are the only reason anyone re-reads a failed match.
# A CLEAN match used to delete its own transcript. KEEP_LOGS was set only on the
# FINDINGS path, so the runs whose numbers are worth quoting -- every one that
# played cleanly -- had their log and their transcript rm -rf'd on exit, and the
# only surviving record of a 2000-game match was terminal scrollback. Dozens of
# matches were lost that way. It is inverted now: the evidence is kept whenever
# fastchess produced any, and a one-line summary is appended to a ledger so a
# sequence of matches accumulates without anyone remembering to write it down.
KEEP_LOGS=0
LEDGER=${SF_MATCH_LEDGER:-$ROOT/resources/matches.tsv}
# Both are read by cleanup(), which runs on EXIT from anywhere, and `set -u` is
# on: they are set here rather than beside their use so no early exit reaches an
# unbound name inside the trap.
STAMP=$(date -u +%Y%m%dT%H%M%SZ)
SAFE_TC=untimed
# shellcheck disable=SC2329
# invoked by `trap cleanup EXIT INT TERM` below, which shellcheck cannot see
cleanup() {
    for d in "$WORK"/wt-*; do
        [ -d "$d" ] && git worktree remove --force "$d" >/dev/null 2>&1
    done
    if [ "$KEEP_LOGS" = 1 ] && [ -s "$WORK/match.out" ]; then
        local evid
        # Beside the ledger, not in /tmp: a transcript the OS reaps in a week is
        # the same defect one line later.
        evid=$(dirname "$LEDGER")/match-evidence/$STAMP-${BASE_SHA:0:8}-${HEAD_SHA:0:8}-$SAFE_TC
        mkdir -p "$evid" && {
            cp "$WORK/match.log" "$WORK/match.out" "$evid/" 2>/dev/null
            echo "match: the log and the transcript are in $evid" >&2
        }
    fi
    rm -rf "$WORK"
}
trap cleanup EXIT

# ---------------------------------------------------------------- fastchess
if [ ! -x "$CACHE/fastchess" ]; then
    command -v curl >/dev/null || { echo "match: SKIPPED -- no curl to fetch fastchess" >&2; exit 2; }
    echo "match: fetching and building fastchess at $FASTCHESS_REF ..."
    rm -rf "$CACHE"
    mkdir -p "$CACHE" || exit 2
    if ! curl -fsSL "https://github.com/Disservin/fastchess/archive/${FASTCHESS_REF}.tar.gz" \
         | tar xz -C "$CACHE" --strip-components=1 > "$WORK/fetch.log" 2>&1; then
        echo "match: SKIPPED -- could not fetch fastchess (no network?)" >&2
        exit 2
    fi
    if ! ( cd "$CACHE" && make -j"$JOBS" ) > "$WORK/fcbuild.log" 2>&1; then
        echo "match: SKIPPED -- fastchess did not build" >&2
        tail -10 "$WORK/fcbuild.log" >&2
        exit 2
    fi
fi
if [ -z "$BOOK" ]; then
    BOOK="$CACHE/app/tests/data/openings.epd"
    BOOKKIND="balanced, bundled with fastchess"
else
    # Absolute, because fastchess is run from the scratch directory below and a
    # relative --book would resolve against that instead of the caller's cwd.
    BOOK="$(cd "$(dirname "$BOOK")" 2>/dev/null && pwd)/$(basename "$BOOK")"
    BOOKKIND="supplied"
fi
[ -f "$BOOK" ] || { echo "match: SKIPPED -- no opening book at $BOOK" >&2; exit 2; }

# ---------------------------------------------------------------- engines
build_side() {
    local side=$1
    local rev
    local dir
    rev=$([ "$side" = base ] && echo "$BASE_SHA" || echo "$HEAD_SHA")
    dir="$WORK/wt-$side"
    git worktree add --detach "$dir" "$rev" >/dev/null 2>&1 || return 1
    cp src/*.nnue "$dir/src/" 2>/dev/null
    ( cd "$dir/src" && make -j"$JOBS" profile-build ARCH="$ARCH" COMP="$COMP" ) \
      > "$WORK/build-$side.log" 2>&1 || return 1
    [ -x "$dir/src/stockfish" ]
}

echo "match: base=$BASE_SHA ($NAME_BASE)  head=$HEAD_SHA ($NAME_HEAD)"
echo "match: $((ROUNDS * 2)) games, tc=$TC, concurrency=$CONCURRENCY, arch=$ARCH, comp=$COMP, threads=$THREADS"
echo "match: book $(basename "$BOOK") ($BOOKKIND), $(wc -l < "$BOOK") positions"
echo "match: building both sides with profile-build, which is what ships ..."
build_side base || { echo "match: SKIPPED -- base did not build" >&2; tail -5 "$WORK/build-base.log" >&2; exit 2; }
build_side head || { echo "match: SKIPPED -- head did not build" >&2; tail -5 "$WORK/build-head.log" >&2; exit 2; }

hb=$(sha256sum "$WORK/wt-base/src/stockfish" | cut -c1-12)
hh=$(sha256sum "$WORK/wt-head/src/stockfish" | cut -c1-12)
echo "match: binaries  $NAME_BASE $hb   $NAME_HEAD $hh"
if [ "$hb" = "$hh" ] && [ "$BASE_SHA" != "$HEAD_SHA" ]; then
    echo "match: SKIPPED -- both sides are the same binary" >&2
    exit 2
fi

# An ABSOLUTE path, because fastchess runs the engines from its own working
# directory and a relative SyzygyPath would silently resolve to nothing there --
# which reads as a clean match that probed no table.
TB_OPT=()
if [ -n "$SYZYGY" ]; then
    [ -d "$SYZYGY" ] || { echo "match: SKIPPED -- --syzygy: no such directory: $SYZYGY" >&2; exit 2; }
    SYZYGY=$(cd "$SYZYGY" && pwd)
    ls "$SYZYGY"/*.rtbw >/dev/null 2>&1 \
        || { echo "match: SKIPPED -- --syzygy: no .rtbw in $SYZYGY -- run tests/tbfetch.sh" >&2; exit 2; }
    TB_OPT=(option.SyzygyPath="$SYZYGY")
    # shellcheck disable=SC2012
    # a gate-controlled corpus directory; the filenames are fixed and space-free
    echo "match: syzygy $SYZYGY ($(ls "$SYZYGY"/*.rtbw | wc -l) WDL tables)"
fi

# Both engines get the same options; a match that changed Hash between sides
# would measure the option, not the code.
echo
echo "match: playing ..."
set +e
# Run it from the scratch directory. fastchess autosaves a resume config into
# its working directory on exit, and this gate used to run from the repo root:
# every match left a config.json there, and one of them reached a commit.
( cd "$WORK" && "$CACHE/fastchess" \
    -engine name="$NAME_HEAD" cmd="$WORK/wt-head/src/stockfish" \
    -engine name="$NAME_BASE" cmd="$WORK/wt-base/src/stockfish" \
    -each proto=uci tc="$TC" option.Threads="$THREADS" option.Hash="$HASH" \
    "${TB_OPT[@]}" \
    -rounds "$ROUNDS" -games 2 -repeat \
    -concurrency "$CONCURRENCY" \
    -openings file="$BOOK" format=epd order=random \
    -srand "$(od -An -N4 -tu4 < /dev/urandom | tr -d ' ')" \
    -ratinginterval 0 -report penta=true \
    -log file="$WORK/match.log" ) \
    > "$WORK/match.out" 2>&1
rc=$?
set -e

# ---------------------------------------------------------------- liveness
echo
echo "== did every game actually get played? =="
fail=0
report() {  # label pattern file
    local n
    n=$(grep -ci "$2" "$3" 2>/dev/null || true)
    if [ "$n" = 0 ]; then
        printf "  ok      %-22s none\n" "$1"
    else
        printf "  FAULT   %-22s %s\n" "$1" "$n"
        fail=1
    fi
}
report "crashes / assertions" "assertion\|segmentation\|terminate called" "$WORK/match.log"
report "disconnects"          "disconnect"                                "$WORK/match.out"
report "illegal moves"        "illegal"                                   "$WORK/match.out"
report "timeouts"             "timeout"                                   "$WORK/match.out"

if [ "$rc" != 0 ]; then
    echo "  FAULT   fastchess exited $rc"
    tail -15 "$WORK/match.out" | sed 's/^/    /'
    fail=1
fi

# ---------------------------------------------------------------- score
echo
echo "== score =="
grep -E 'Score of|Elo|LOS|Games:|Points:|Ptnml' "$WORK/match.out" | tail -12 | sed 's/^/  /'

# ---------------------------------------------------------------- the ledger
# One line per completed match, appended. A field that fastchess did not print
# is written as "-" rather than left empty: an empty column silently shifts
# every column after it when anything reads the file back.
SAFE_TC=$(printf '%s' "$TC" | tr -c 'A-Za-z0-9.+_-' '_')
KEEP_LOGS=1
pick() { grep -aoE "$1" "$WORK/match.out" | tail -1 | sed -E "s/$2//" || true; }
# `Elo:` also matches inside `nElo:`, and the two sit on one line -- taking the
# last match wrote the normalised Elo into the Elo column. Anchor each one.
ELO=$(grep -aE '^[[:space:]]*Elo:' "$WORK/match.out" | tail -1 \
      | sed -E 's/^[[:space:]]*Elo: *//; s/,.*//' || true)
NELO=$(grep -aoE 'nElo: *-?[0-9.]+ \+/- *[0-9.]+' "$WORK/match.out" | tail -1 \
      | sed -E 's/nElo: *//' || true)
LOS=$(pick 'LOS: *[0-9.]+' 'LOS: *')
PTN=$(pick 'Ptnml\(0-2\): *\[[0-9, ]+\]' 'Ptnml\(0-2\): *')
PTS=$(pick 'Points: *[0-9.]+ *\([0-9.]+ *%\)' 'Points: *')
mkdir -p "$(dirname "$LEDGER")" 2>/dev/null
if [ ! -s "$LEDGER" ]; then
    printf 'utc\tbase\thead\ttc\tgames\tconc\tthreads\thash\tarch\tcomp\tbook\tsyzygy\telo\tnelo\tlos\tpoints\tptnml\tfaults\texit\n' \
        >> "$LEDGER"
fi
printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "$STAMP" "$BASE_SHA" "$HEAD_SHA" "$TC" "$((ROUNDS * 2))" "$CONCURRENCY" \
    "$THREADS" "$HASH" "$ARCH" "$COMP" "$(basename "$BOOK")" \
    "${SYZYGY:--}" "${ELO:--}" "${NELO:--}" "${LOS:--}" "${PTS:--}" "${PTN:--}" \
    "$fail" "$rc" >> "$LEDGER"
echo
echo "match: appended to $LEDGER"

echo
echo "match: base=$BASE_SHA head=$HEAD_SHA, $((ROUNDS * 2)) games at $TC"
if [ "$fail" != 0 ]; then
    echo "match: FINDINGS -- at least one game did not play cleanly"
    echo "match: the log is the evidence; re-run on an idle box before blaming the engine"
    exit 1
fi
echo "match: every game played -- no crash, no disconnect, no illegal move, no timeout"
echo "match: read the Elo against the error bar beside it before quoting either"
exit 0
