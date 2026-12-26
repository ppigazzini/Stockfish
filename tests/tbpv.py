#!/usr/bin/env python3
"""Check that a won line is printed to its end.

syzygy_extend_pv appends one move per iteration to RootMove::pv until the tables
have nothing more to say, and the line may be longer than MAX_PLY. Two things
can go wrong, and each has its assertion:

  the line is whole       a tablebase win is printed up to a mate, or up to a
                          pawn that may promote, which no table here answers
                          for. A walk cut short, by a length or by anything
                          else, stops inside the tables.
  the engine answers      every position gets its bestmove. A walk that does not
                          terminate, or that outgrows what holds it, gives none.

The sweep, tests/tbpv.fens, is 350 seeded KNNvKP positions, and position 350 is
where a fixed array once overflowed. No line of it reaches MAX_PLY, and neither
did any of 37,818 random positions over the same corpus: the longest was 191
moves. The first assertion does not need one that does.

Syzygy50MoveRule is off because that is what disarms the loop's other exit:
`rule50 && pos.is_draw(0)` is constant-false with it off, and time_abort() is
constant-false whenever use_time_management() is false -- `go depth` here, `go
infinite` and `go movetime` in a GUI.

Stdlib only, single thread, no ucinewgame between positions: the search state
one position leaves is part of what the next one is driven with.

Exit codes:  0 clean   1 findings   2 skipped
"""

import argparse
import re
import subprocess
import sys
import threading
import time
from pathlib import Path
from queue import Empty, Queue

REPO = Path(__file__).resolve().parents[1]
DEFAULT_BIN = REPO / "src" / "stockfish"
DEFAULT_TB = REPO / "resources" / "syzygy-5man"
DEFAULT_FENS = Path(__file__).resolve().parent / "tbpv.fens"

# The corpus this sweep reproduces through, as the engine counts it. A different
# count is a different corpus, and a different corpus is a different test.
EXPECTED_TABLES = 5


# A tablebase win or loss, exact: a mate score is the search's own line.
TB_SCORE = re.compile(r" score cp -?(?:19|20)\d{3} (?!lowerbound|upperbound).* pv (.+)")
PERFT = re.compile(r"^Nodes searched: (\d+)")
FEN = re.compile(r"^Fen: (\S+)")


def ranked(placement, names):
    """Whether the corpus answers for a position and for every move out of it.

    A promotion leaves for a table that is not here, so a pawn on its last step
    is where a line may end with moves still to play.
    """
    ranks = placement.split("/")
    if "P" in ranks[1] or "p" in ranks[6]:
        return False
    sides = [
        "".join(p for p in "KQRBNP" for c in placement if c == (p if white else p.lower()))
        for white in (True, False)
    ]
    return bool({"v".join(sides), "v".join(reversed(sides))} & names)


class Engine:
    def __init__(self, binary):
        self.proc = subprocess.Popen(
            [str(binary)],
            cwd=str(Path(binary).resolve().parent),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        if self.proc.stdin is None or self.proc.stdout is None:
            raise RuntimeError("engine pipes not created")
        self.stdin = self.proc.stdin
        self.stdout = self.proc.stdout
        self.lines = Queue()
        self.tail = []
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        for line in self.stdout:
            line = line.rstrip()
            self.tail.append(line)
            del self.tail[:-6]
            self.lines.put(line)

    def send(self, cmd):
        if self.proc.poll() is not None:
            return False
        try:
            self.stdin.write(cmd + "\n")
            self.stdin.flush()
            return True
        except (BrokenPipeError, ValueError):
            return False

    def wait_for(self, pattern, timeout, on_line=None):
        """Collect lines until one matches, the engine dies, or time runs out."""
        deadline = time.time() + timeout
        while True:
            if self.proc.poll() is not None:
                return "died"
            try:
                line = self.lines.get(timeout=0.1)
            except Empty:
                if time.time() > deadline:
                    return "timeout"
                continue
            if on_line:
                on_line(line)
            if pattern.match(line):
                return "ok"
            if time.time() > deadline:
                return "timeout"

    def close(self):
        self.send("quit")
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--bin", default=str(DEFAULT_BIN), help="engine binary")
    ap.add_argument("--syzygy", default=str(DEFAULT_TB), help="the --men 5 corpus")
    ap.add_argument("--fens", default=str(DEFAULT_FENS), help="the sweep")
    ap.add_argument("--depth", type=int, default=8, help="search depth per position")
    ap.add_argument("--timeout", type=float, default=20.0, help="seconds a position may take")
    a = ap.parse_args()

    # The corpus path is resolved here because the engine runs with src/ as its
    # working directory -- it resolves EvalFile from there -- so a relative
    # SyzygyPath from a caller's shell would name a directory that does not
    # exist and load nothing, which reads as "0 tables" rather than as a typo.
    binary, tb, fens = Path(a.bin), Path(a.syzygy).resolve(), Path(a.fens)
    if not binary.exists():
        print(f"tbpv: SKIPPED -- no engine at {binary}", file=sys.stderr)
        return 2
    if not tb.is_dir() or not list(tb.glob("*.rtbw")):
        print(f"tbpv: SKIPPED -- no corpus at {tb}; run tests/tbfetch.sh --men 5", file=sys.stderr)
        return 2
    if not fens.exists():
        print(f"tbpv: SKIPPED -- no sweep at {fens}", file=sys.stderr)
        return 2

    names = {t.stem for t in tb.glob("*.rtbw")}

    positions = [ln.strip() for ln in fens.read_text().splitlines()]
    positions = [ln for ln in positions if ln and not ln.startswith("#")]

    eng = Engine(binary)
    found = re.compile(r"^info string Found (\d+) WDL and (\d+) DTZ")
    tables = []
    eng.send(f"setoption name SyzygyPath value {tb}")
    eng.send("setoption name Syzygy50MoveRule value false")
    eng.send("setoption name Threads value 1")

    def note_tables(line):
        m = found.match(line)
        if m:
            tables.append(int(m.group(1)))

    eng.send("isready")
    if eng.wait_for(re.compile(r"^readyok"), 10.0, note_tables) != "ok":
        print("tbpv: SKIPPED -- engine did not answer isready", file=sys.stderr)
        eng.close()
        return 2

    if tables and tables[0] != EXPECTED_TABLES:
        print(
            f"tbpv: SKIPPED -- {tables[0]} WDL tables at {tb}, expected {EXPECTED_TABLES}.\n"
            "      This sweep reproduces through that corpus and no other; see the\n"
            "      note in tests/tbfetch.sh before widening it.",
            file=sys.stderr,
        )
        eng.close()
        return 2

    print(f"tbpv: {len(positions)} positions, depth {a.depth}, corpus {tb}")
    bestmove = re.compile(r"^bestmove\b")
    longest, longest_at = 0, ""
    won, short = 0, []
    started = time.time()

    for i, fen in enumerate(positions, 1):
        pv = []

        def measure(line, pv=pv):
            if " pv " in line:
                m = TB_SCORE.search(line)
                pv[:] = m.group(1).split() if m else []

        if not eng.send(f"position fen {fen}") or not eng.send(f"go depth {a.depth}"):
            print(f"tbpv: FINDING -- engine gone before position {i}: {fen}")
            print(f"       exit code {eng.proc.returncode}")
            return 1

        why = eng.wait_for(bestmove, a.timeout, measure)
        if why == "died":
            print(f"tbpv: FINDING -- engine died at position {i}: {fen}")
            print(f"       exit code {eng.proc.returncode} (negative is a signal)")
            for line in eng.tail:
                print("       ", line[:160])
            return 1
        if why == "timeout":
            print(f"tbpv: FINDING -- no bestmove within {a.timeout}s at position {i}: {fen}")
            for line in eng.tail:
                print("       ", line[:160])
            eng.proc.kill()
            return 1
        if not pv:
            continue

        won += 1
        if len(pv) > longest:
            longest, longest_at = len(pv), fen

        # Play the line and ask what is left: no move, or a position with no table
        end = {}

        def look(line, end=end):
            for key, pattern in (("moves", PERFT), ("fen", FEN)):
                m = pattern.match(line)
                if m:
                    end[key] = m.group(1)

        eng.send(f"position fen {fen} moves {' '.join(pv)}")
        eng.send("d")
        eng.send("go perft 1")
        if eng.wait_for(PERFT, a.timeout, look) != "ok" or "fen" not in end:
            print(f"tbpv: FINDING -- the line of position {i} does not play: {fen}")
            return 1
        if end["moves"] != "0" and ranked(end["fen"], names):
            short.append((i, fen, len(pv), end["fen"]))

    eng.close()
    elapsed = time.time() - started

    if short:
        i, fen, n, last = short[0]
        print(f"tbpv: FINDING -- {len(short)} of {won} won line(s) stop inside the tables")
        print(f"       first at position {i}: {n} moves, {fen}, up to {last}")
        return 1
    if not won:
        print("tbpv: FINDING -- no position printed a tablebase win, so nothing was checked")
        return 1

    print(f"tbpv: clean -- {won} won lines, all whole, longest {longest} moves, {elapsed:.1f}s")
    print(f"      longest at {longest_at}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
