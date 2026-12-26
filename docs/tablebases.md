# Endgame tablebases

`src/platform/syzygy/tbprobe.h`, `src/platform/syzygy/tbprobe.cpp`, and the seam that reaches them,
`src/engine/tb_source.h`.

Syzygy tablebases give a **proven** result for positions with few enough pieces: whether the
side to move wins, draws or loses, and under DTZ how many moves until an irreversible move
must be made. Where a table answers, the search does not have to.

Audience: tablebase probing.

## Where each thing lives

| Question | File | Symbol |
|---|---|---|
| what the engine is allowed to ask | `engine/tb_source.h` | `TbSource`, `Config`, `WDLScore`, `ProbeState`, `Rule50`, `RankDTZ` |
| who fills the seam | `shell/engine.cpp` | `tb_probe_wdl`, `tb_max_cardinality`, `tb_rank_root` |
| ranking the root move list | `platform/thread.cpp` | `ThreadPool::start_thinking` |
| ranking, and the cardinality clamp | `platform/syzygy/tbprobe.cpp` | `Tablebases::rank_root_moves` |
| the DTZ and WDL root passes | `platform/syzygy/tbprobe.cpp` | `root_probe`, `root_probe_wdl` |
| the in-search probe | `engine/search.cpp` | Step 7 of `Worker::search` |
| extending a PV to mate | `engine/search.cpp` | `syzygy_extend_pv` |
| finding and opening a file | `platform/syzygy/tbprobe.cpp` | `TBFile`, `TBFile::map`, `TBTables` |
| parsing a table header | `platform/syzygy/tbprobe.cpp` | `set` (the template), `set_groups`, `set_sizes`, `set_dtz_map` |
| decoding a symbol | `platform/syzygy/tbprobe.cpp` | `decompress_pairs` |
| refusing a bad file | `tests/malformed.sh` | one fixture per field |

## Two questions, two tables

**WDL** -- win, draw or loss, five values including the cursed variants:

```cpp
WDLLoss = -2, WDLBlessedLoss = -1, WDLDraw = 0, WDLCursedWin = 1, WDLWin = 2
```

A *cursed* win is a win the fifty-move rule takes away; a *blessed* loss is a loss the rule
rescues. They exist because the tables are generated under two rules at once, and an engine
that collapsed them would claim wins it cannot convert.

**DTZ** -- distance to zeroing move. WDL says who wins; DTZ says how to make progress without
running the halfmove clock out. The search only needs DTZ at the root, where the move actually
gets played, and `Tablebases::probe_dtz` carries the sign and off-by-one rules in a comment
above itself that is longer than most functions here. Read it before touching the ranking.

## Where the search uses them

**At the root**, before any thread starts: `ThreadPool::start_thinking` builds `rootMoves` and calls
`Tablebases::rank_root_moves` **directly**, not through the seam -- both are platform code. The
result is one `Tablebases::Config` copied into every `Worker` as `w.tbConfig`.

`rank_root_moves` **ranks; it does not filter**. `root_probe` writes a `tbRank` and a `tbScore` onto
each root move and nothing is erased, then `rank_root_moves` stable-sorts by `tbRank`. The narrowing
happens in the MultiPV loop of `iterative_deepening`, which searches the root moves in the groups
`same_tb_group` draws: all winning moves are one group, all losing moves are one, and drawing moves
are grouped by equal `tbRank`. A win group therefore holds moves of different DTZ, which lets the
search find a shorter mate behind any of them.

**The played move is not left to the score alone.** Unless the first line carries an exact mate
score, `promote_best_tb_move` rotates the group's best `tbRank` to the front, so a tablebase win
still converts at depth 1. It is also why `Skill::pick_best` recomputes its score range explicitly:
the first root move need not be the best scored one.

**The root result usually turns the in-search probe off.** When `config.rootInTB` holds and either
DTZ was available or the root is not winning, `rank_root_moves` sets `config.cardinality = 0` -- so
Step 7 below short-circuits for the whole search. Probing during the search is what happens when the
DTZ tables are missing and the side to move is winning, which is the only case where the search
still has to find the conversion itself.

**Inside the search**, Step 7:

```cpp
if (!rootNode && !excludedMove && tbConfig.cardinality)
{
    int piecesCount = pos.count<ALL_PIECES>();
    if (piecesCount <= tbConfig.cardinality
        && (piecesCount < tbConfig.cardinality || depth >= tbConfig.probeDepth)
        && pos.rule50_count() == 0 && !pos.can_castle(ANY_CASTLING))
```

Every clause is load-bearing:

- `tbConfig.cardinality` is zero when no `SyzygyPath` is set, so with no tables configured
  the probe costs one predictable branch per node and nothing else.
- `rule50_count() == 0` -- the tables are generated ignoring the fifty-move rule, so a verdict
  is only sound when the clock has just been reset.
- `!can_castle(ANY_CASTLING)` -- the tables do not model castling rights at all.
- The `probeDepth` clause probes shallower positions only at the exact cardinality, because a
  probe is a disk read and doing it at every shallow node costs more than it saves.

A WDL hit scores as `VALUE_TB - ss->ply` -- above any evaluation, below any mate -- so the
search can tell a proven result from an estimate. `VALUE_TB` and the
`VALUE_TB_WIN_IN_MAX_PLY` band in `types.h` reserve that range, and
[engine-eval.md](engine-eval.md) shows the evaluation clamped to stay out of it.
`tbConfig.useRule50` decides the threshold the verdict is compared against: set, `WDLCursedWin`
falls in the draw arm and scores `VALUE_DRAW + 2`; clear, it clears the threshold and scores as a
proven win.

**`probe_wdl` must write `*result` on every path.** The Step 7 caller branches on it to decide
whether the returned `WDLScore` is a verdict at all, so a prober that returns without writing turns
an unrelated value into a cutoff and stores a fabricated score in the transposition table. The
caller seeds `err = FAIL` before the call for exactly that reason; the bundled prober writes `OK`
first and the seed is what protects an injected one. Nothing else catches it -- see below on why
`bench` cannot.

## The seam

The prober is **platform code the engine reaches through a seam**. `engine/tb_source.h`
declares the three hooks the search needs -- `max_cardinality`, `probe_wdl`, `rank_root_moves`
-- along with the types they speak (`Config`, `WDLScore`, `ProbeState`, `Rule50`, `RankDTZ`),
and `platform/syzygy/tbprobe.h` re-exports those types by including it, so the prober and its
callers agree on one definition.

`Rule50` and `RankDTZ` are scoped enums over `bool`, and they live in the engine header rather than
the prober's because `rankDTZ` is in `rank_root_moves`'s function-pointer type: it crosses the seam,
so the search names it. **Neither converts to the other and neither converts to `bool`**, which is
the property that matters at the call site. `root_probe` takes both, adjacent; inverting the first
changes the verdict a table gives, inverting the second changes whether DTZ ranking happens at all,
and a pair of plain `bool`s in that position would let a transposition compile.

Unregistered the source answers **no tablebases loaded**, which is exactly true of an engine
with none: the search's `tbConfig.cardinality != 0` guard short-circuits before the call. That
is why `bench` cannot measure this seam -- with `SyzygyPath` empty it measures the guard. See
[architecture.md](architecture.md).

## The files

Most of `tbprobe.cpp` sits inside one anonymous namespace, and it is the only part of the
engine that **parses a file the project did not write**.

`Tablebases::init` splits `SyzygyPath` on `:` (`;` on Windows) into `TBFile::Paths`, builds the
indexing tables, and then enumerates every material combination up to `TBPIECES` pieces, adding a
`TBTable` for each name a path holds. Nothing is mapped yet: `MaxCardinality` is a count of files
found. The mapping happens on the first probe, in `TBFile::map`, and three things are checked there
before a byte of content is read:

| Check | Value | On failure |
|---|---|---|
| file name | `KQvK.rtbw` for WDL, `.rtbz` for DTZ | the file is not found, so the table is absent |
| size | `st_size % 64 == 16` | "Corrupt tablebase file", exit 1 |
| magic, first 4 bytes | `71 E8 23 5D` WDL, `D7 66 0C A5` DTZ | "Corrupted table in file", exit 1 |

**A table the engine cannot use ends it.** `unusable_table` prints the reason to stderr and exits 1,
for the two checks above, for a header `set` refuses and for a file the system will not map. The
user named the directory, so an engine that dropped the table and played on would be playing without
what it was told to use. A table that is absent is not an error: the probe reports `FAIL` and the
search goes on.

**The exit is `std::_Exit`, because it runs on a search thread.** The first *probe* is what finds the
table, so `exit()` there would wait for the lock on stdin that the UCI thread holds until the next
command, and would run `~TBTable`, which unmaps the tables the other search threads are reading: the
engine hangs or dies on a signal.

The mapping is `MAP_SHARED`, `PROT_READ`, with `madvise(MADV_RANDOM)`: the tables are paged in on
demand and never read end to end.

Past the magic, the data is a header describing a compressed body. The template `set` drives the
whole parse -- `grep -n 'bool set(T& e' src/platform/syzygy/tbprobe.cpp` -- and returns false the
moment a span leaves the mapping. Under it, `set_groups` reads the piece order and computes the
index space, `set_sizes` reads the block geometry and the Huffman alphabet,
`set_dtz_map` reads the DTZ value map, and the three span arrays -- `sparseIndex[]`, `blockLength[]`
and the data blocks themselves -- are bounded once against the end of the mapping and then used
through the pointer and size stored beside them. A probe therefore walks a compressed block rather
than reading an entry directly. That is why the code is dense: it is a decompressor, not a lookup.

## What a probe costs, and which axis can see it

`decompress_pairs` is the hottest symbol a probing search has. Nothing on the bench list reaches it,
so it has to be measured on a corpus and a position list written for that:

```sh
./tests/tbfetch.sh --men 4     # -> tests/syzygy-34man,   pairs with tests/tbprobe.fens
./tests/tbfetch.sh --men 5     # -> resources/syzygy-5man, pairs with tests/tbprobe5.fens
```

**The corpus and the positions must match.** Every gate below defaults `--fens` to
`tests/tbprobe.fens`, which is 4-man: running those against a 5-man corpus probes the small tables
and leaves the big one unread, which measures the decoder on the wrong data.

```sh
cd src && ../tests/perfbudget.sh --syzygy ../tests/syzygy-34man --comp gcc --pgo <base-rev>
valgrind --tool=callgrind --dump-instr=yes ./stockfish bench 16 1 14 <bench-file> depth
```

The second is what makes the cost attributable per instruction rather than per function, and it
is the reason to reach for it before optimising: **the loop's shape is not what its source
suggests.** Decoding one symbol needs its length, and finding that length by walking `base64[]`
cost more than everything else in the function put together.

The length comes from one load. A code no longer than K bits owns a whole number of buckets of
the bitstream word's top K bits, because `base64[]` is right-padded to 64 bits -- so `lenTab[]`
maps those bits straight to a length, exactly rather than approximately. K is `lenTabBits`, the
table's own `maxSymLen` under the `LenTabMaxBits` cap, and the lengths past the cap keep the walk
and say so with `NoFastLen`.

**The walk that remains does not start over.** A length under the cap owns a whole number of
buckets, so a bucket `lenTab[]` declined holds no word of any length the table covers.
`escapeLen` is where the scan resumes: `lenTabBits - minSymLen + 1`, floored at 0 and **clamped to
the last `base64[]` entry**, which `resize` leaves zero and which is therefore what stops the walk.
The clamp is what makes the index safe; there is no argument that the escape cannot be reached.
Everything else the loop needs per symbol is a function of that length alone and is held per length,
inline in `PairsData` as `symBaseOf[]` and `shiftOf[]`.

**Inline is a register decision, not a style one.** The loop holds fifteen registers with
nothing spare, so a table behind a pointer costs it one and a spill costs more than the table
saves; reached off `d` each folds into its own load's addressing. Treat any change here as an
experiment and measure it: a per-length table that reads as free costs 5% when the compiler
materialises the address instead of folding it, and freeing a register gets it spent elsewhere
rather than banked.

**Both cache-aware gates can probe**, and both resolve their default `--fens` relative to the
current directory, so run them from the repository root rather than from `src/`:

```sh
./tests/perfdecomp.sh   --syzygy tests/syzygy-34man   # per-component Ir and misses
./tests/perfcounters.sh --syzygy tests/syzygy-34man   # the PMU, all tiers
```

They load the tables and search a position list that reaches this code, so a change here that trades
footprint for instructions is measured on the axis that can see the trade rather than on the one
that reports it with the wrong sign. `tests/perfcomponents.tsv` carries the `tablebase probe` row
they decompose into, and on a default profile that row reports MATCHED NOTHING -- which is the
point: it makes the absence visible instead of letting a bound placed inside `decompress_pairs`
read as free.

One component in isolation still wants the hand recipe:

```sh
valgrind --tool=callgrind --cache-sim=yes --branch-sim=yes ./stockfish bench 16 1 14 <f> depth
```

## Untrusted input

**A tablebase answer is exact, so "close" is meaningless.** An index computed one off does not
return an approximately right verdict; it returns a confident wrong one, and the search will
believe it. That property makes this the highest-consequence code in the tree per line.

The table bytes are untrusted input: they are read from disk, and nothing in the engine
produced them. Syzygy files come off public mirrors, so a bad one is something a user reaches
without doing anything wrong.

**Every field the reader takes from the file is bounded before it is used**, and one flipped
byte in a downloaded table is a case the reader has to answer rather than crash on. The header
is checked at load; the block walk and both bitstream reads are clamped; and a `base64[]` table
that is not a canonical Huffman code, a pairing that closes a loop, a flags byte contradicting
the material, a declared symbol count larger than the domain that indexes it, an empty
`blockLength[]`, a block narrower than the bitstream word and a symmetric pawn DTZ table that
claims to store black to move are all refused.
`tests/malformed.sh` is what holds that, one fixture per field. It builds under
`sanitize="address undefined" debug=yes`, so an out-of-bounds read the shipped build would absorb
into mmap page padding is reported rather than survived, and it exits 2 rather than 0 when the 3-man
corpus is absent -- a skip is not a pass.

**Prefer a refusal at load to a test in a loop, and the alphabet is the example.** A symbol is
built from `base64[]` and `lowestSym[]`, both file data, so it can name an entry past
`symlen[]`. `set_sizes` derives the largest symbol each length can reach -- the walk stops at
the first length whose base the word clears, which bounds the word, and both tables are in hand
-- and refuses a table that could leave the domain. The decode loop then indexes with the value
straight from the file and tests nothing. **The two refusals above it exist for the same
reason and one of them is why the clamp is safe**: `blockLength[]`'s size is `blocksNum +
padding`, two file bytes, so a reader that clamps with `size - 1` on an unsigned needs the zero
refused rather than assumed.

An assert cannot carry any of this. `-DNDEBUG` deletes it from every shipped binary, so the
configuration that checks is the debug one and the configuration that walks off the end is the
one players run.

**The bounds are O(1) in the file's size, and that is a constraint rather than an
optimisation.** The tables are mmapped and paged in on demand, so a pass that walked
`sparseIndex[]` or `blockLength[]` would force a whole 6-man table resident and defeat the
laziness the reader is built on. Compare the ends, never the contents -- with a division, since
`count * stride` in `u64` wraps for a pair a crafted file can name, and a bound that wraps is a
bound the file walks straight through.

**Two different flags bytes are claims about the parse, and they are checked separately.**

The **table** flags byte is the first byte after the magic. Its `Split` and `HasPawns` bits are a
claim about a layout the reader has already sized from the material it asked for -- `sides` and
`maxFile` come from `e.key != e.key2` and `e.hasPawns` -- so `set` refuses a file whose flags
disagree with its own name rather than parsing on. `tests/malformed.sh`'s `flags-vs-material`
fixture is that byte, at offset 4 of the smallest table.

The **`PairsData`** flags byte is `set_sizes`'s first read, and `TBFlag::SingleValue` is 128: a
table storing one value for its whole material stops the parse after two bytes -- the flags and
the value -- so on the smallest table nothing after offset 11 is read at all. Clear that bit and
an 80-byte file goes down the full decode path, where every span it then describes lies past the
mapping.
`tests/malformed.sh`'s `corpus-flags` fixture clears it in a real `KNvK.rtbw`, which is the shape a
bad download actually produces.

Its `STM` bit is the third claim, and the one a file can make with every span in bounds. A DTZ
table stores one side to move, and `check_dtz_stm` answers `CHANGE_STM` for the other, which
sends `probe_dtz` into a one-ply search. A **symmetric** table (`key == key2`) stores white to
move only, and `do_probe_table` maps every position of one to white -- so a symmetric DTZ file
with pawns that sets the bit answers "the other side" for BOTH sides, and that one-ply search
recurses until the stack is gone. A pawnless one is exempt from the test and cannot loop. `set`
refuses the file at load, where the contradiction is first visible; upstream reads it and
segfaults. Every real table has the bit clear: `KPvKP.rtbz`, the only symmetric pawn table up to
five men, carries `0x02` on all four files. `tests/malformed.sh`'s `symmetric-dtz-black` is that
file, and `symmetric-dtz-white`, its twin with the bit clear, must load in silence -- the control
that fails a refusal of every symmetric pawn table.

## Extending a PV into the tables

`syzygy_extend_pv` (`src/engine/search.cpp`) runs from `output_pv` for any root move with a
tablebase score that is not a mate. It has two steps and they answer different questions.

**Step 1 truncates.** It walks the search's own PV and, at each ply, calls `rank_root_moves` on the
legal moves and keeps going only while the PV move's `tbRank` equals the best one's. The first ply
where they differ ends the PV. A repetition or a fifty-move draw along the way also ends it, because
a shown PV that draws is not a PV for a win.

**Step 2 extends to mate**, playing the top-ranked (minimal-DTZ) move each ply until there are no
legal moves. It plays a move only when the ranking read DTZ (`Config::dtzRanked`), so with WDL
tables alone the shown PV is the one step 1 verified. A best move that only draws ends the line as
a draw when nothing would end it later: without DTZ, or with `Syzygy50MoveRule` off, where the
final test for a drawn position asks for a repetition alone. The result is *a possible
continuation, not a proven mating line*: DTZ-optimal play gives optimal mates only for simple
endgames. The loop's own `while (rootMove.pv.size() < MAX_PLY)` is the only length bound.
`RootMove::pv` is a `RootPVMoves`, a `std::vector<Move>` that reserves `MAX_PLY` and grows past it,
so nothing about the storage stops the walk; what stops it mattering is the consumer.
`iterative_deepening` copies a root PV into a `PVMoves`, a fixed `Move[MAX_PLY + 1]`, and
`PVMoves::operator=` clamps at `MAX_PLY` and drops the tail without a word. Relax the guard and the
extension prints a line the next iteration silently truncates, or never ends where the tables, the
clock and the fifty-move rule all leave it running.

This is where the prober meets the clock. The whole function budgets itself against
`Move Overhead` over twice the PV count, a fraction of a millisecond at the bottom of the
option's range, so it compares in microseconds through the `clock.h` seam. See
[architecture.md](architecture.md). The budget is armed only when
`limits.use_time_management()` holds and `nodestime` is off, so under `go infinite`, `go depth`,
`go movetime` and a nodes-denominated clock it never fires and the only bounds are the tables
running out and `MAX_PLY`. It is also tested once before the first `do_move`, so a caller already
past the budget extends nothing.

## Configuration

`SyzygyPath` sets the search path, `SyzygyProbeLimit` caps the piece count,
`SyzygyProbeDepth` sets the `probeDepth` the Step 7 guard compares against, and
`Syzygy50MoveRule` reaches Step 7 as `tbConfig.useRule50` and `root_probe` as `Rule50`. All four are
registered in `Engine::Engine` ([shell.md](shell.md)).

`Tablebases::init` runs on the `SyzygyPath` option's `OnChange` callback and again from
`Engine::search_clear`, and it is what discovers which tables actually exist. **The option is
a ceiling, not the value.** `rank_root_moves` starts `config.cardinality` at
`SyzygyProbeLimit` and then clamps it down to `MaxCardinality`, which `init` derived from the
files it found, so asking for 7-man tables that are not on disk configures 0 rather than a
probe that fails per node. The clamp also zeroes `probeDepth`, so tables smaller than the limit are
searched from depth 0.

With no path set, nothing is discovered, no probe fires, and the bench signature is
unaffected. That is the property that keeps an unconfigured engine identical to one built
without the feature.

**A build without the feature has no prober at all.** `syzygy=no` passes `-DNO_TABLEBASES`, and
both `wasm32` ARCHs set it in `src/Makefile`. `tbprobe.cpp` then compiles stubs: `init` finds
nothing and prints no `Found` line, `MaxCardinality` stays 0, `probe_wdl` and `probe_dtz` write
`FAIL`, and `rank_root_moves` returns a default `Config`, whose cardinality is zero. `SyzygyPath`
is still an option there and takes any path without a word. The wasm lanes build it and bench
it, which probes nothing; no gate on this page runs against it.

```sh
grep -n 'syzygy = no\|NO_TABLEBASES' src/Makefile
```

## The gates

| gate | what it proves here | owned by |
|---|---|---|
| `tests/tbfetch.sh` | the corpus every other row needs, verified by magic rather than by HTTP status | this page |
| `tests/malformed.sh` | a known-bad table still stops the engine, with a diagnostic | this page |
| `tests/tbpv.py` | the PV extension stops at `MAX_PLY` and terminates | this page |
| `tests/fuzz.py --harness tb` | mutated bytes reach the decoder, and one table's corruption does not reach another's verdict | [tooling-ci.md](tooling-ci.md) |

### `tests/tbfetch.sh`

Fetches the tablebases from the mirror `TB_MIRROR` names, and verifies each file by its
**magic** rather than by HTTP status. `--men 3` fetches the 3-man stems the fuzz
corpus uses; `--men 4` adds the 4-man ones into `tests/syzygy-34man`, which is what `golden.sh`
plays its tablebase cases against. Both are small enough to cache in a lane and neither is
worth carrying in git:

```sh
./tests/tbfetch.sh --men 3 && ./tests/tbfetch.sh --men 4 && du -sh tests/syzygy-3man tests/syzygy-34man
```

**`--men 5` is not the 5-man set.** It is one 5-man stem, `KNNvKP`, plus the four a capture from
it can reach, which is the closure a probe needs and 23 MB of which one stem is 99%. It lands
under `resources/`, the scratch tree `.gitignore` covers wholesale, rather than beside a 12 KB
corpus in `tests/`. `tbpv.py` below needs exactly it -- adding stems changes what the sweep
reproduces -- and so does `golden.sh`'s `tablebase5` case: it is the only corpus here with a DTZ
past 100, so its cursed wins and blessed losses are the only positions on which the prober adds
the hundred and ranks a root under `Syzygy50MoveRule`. The case pins `d`'s two rows on five of
them and the root move with the rule on and off.

**Separate directories, because what a corpus CONTAINS is part of what a test using it
records.** `MaxCardinality` reads 3 or 4 depending on which is there and the engine prints the
file count in its own output, so a 3-man corpus under the 4-man path makes a suite expecting the
larger one block until its timeout on a line that cannot come.

The magic check is what separates a bad download from a bad table. A mirror that answers a
missing file with a body -- an error page, a redirect to a landing page -- otherwise gets that
body stored as a table, and it fails much later inside the decoder, where it reads as a corrupt
table rather than a bad download.

### `tests/malformed.sh`

Assert that a **known-bad** input is still refused.

```sh
./tests/malformed.sh                    # builds its own sanitized engine
./tests/malformed.sh --exe path/to/sf   # test a binary you built
```

Nothing else in this tree asks that question. `signature.sh` is the anchor and it is green with
every parser defect this gate covers live, because the bench reads no file the engine did not
ship with. `fuzz.py` looks for input that is bad in a way nobody has described yet, on a
nightly budget, and is explicitly not a merge gate. Between them sits the case that matters
most for a fix: **a file refused yesterday must be refused today.**

One fixture per field the reader trusts. They are generators and byte lists rather than
committed blobs, because the interesting thing about a fixture here is *which field is wrong*
and a blob hides that:

```sh
./tests/malformed.sh 2>&1 | tail -1     # the count, and how many skipped for want of a corpus
```

| fixture | the field | what it reached |
|---|---|---|
| `symbol-oob` | `btree[0].Right` = 2048 with one symbol declared | an out-of-bounds heap **write** through `symlen[]` |
| `negative-resize` | `minSymLen` 255, `maxSymLen` 0 | `base64.resize()` of about 1.8e19 |
| `block-shift` | the block-size byte = 200 | `1ULL << 200` |
| `base64-shift` | `minSymLen` 0 | a right-pad shift of exactly 64 |
| `btree-past-end` | 65535 symbols declared by an 80-byte file | a `btree[]` span outside the mapping |
| `corpus-flags` | `KNvK.rtbw` byte 10 cleared | an 80-byte file sent down the full decode path, every span past the mapping |
| `symbol-past-end` | 8 bytes of `KQvK.rtbw` | a symbol outside the 12-bit alphabet `symlen[]` and `btree[]` are sized for |
| `huffman-noncanon` | 8 bytes of `KRvK.rtbw`, `lowestSym[]` stops descending | a `base64[]` search over a code that is not canonical |
| `cyclic-btree` | a pairing that closes a loop | unbounded recursion in `set_symlen` |
| `flags-vs-material` | the `Split`/`HasPawns` bits against the material asked for | a file laid out to one plan and read to another |
| `bitstream-walk` | a block index from the padded region of `blockLength[]` | a forward stream walk leaving the mapping at both ends |
| `sparse-block` | the first `SparseEntry` block index = `0xFFFFFFFF` | a block far past `blockLengthSize` |
| `short-table` | `KQvK.rtbw` cut to 80 bytes, a size a table may have | a block span outside the mapping, with every field in its domain |
| `worker-refusal` | `KRvK.rtbw` one byte short, reached by a capture with four threads searching | an `exit()` that hangs on stdin or unmaps the tables under the other threads |
| `symmetric-dtz-black` | a `KPvKP` pair whose DTZ file sets `STM` on every file | `probe_dtz` recursing until ASan's stack-overflow; exit 139 from upstream |
| `symmetric-dtz-white` | the same pair with `STM` clear, as every real table has it | nothing -- the control: it must load without a diagnostic |
| `alloc-failure` | 16 threads with 128 MB of address space left | an allocation the host refuses, rather than a corrupt file |

The last is a different question from the rest -- it asks what the engine does when the
allocator says no, which no mutated file can provoke -- and it is here because the answer has
the same shape: a diagnostic, never a signal or a hang.

The four preceding it were found by `fuzz.py`'s `tb` harness and are replayed as the exact byte
edits it made. Three of them need the 3-man corpus and **skip visibly** without it; a skip is
counted separately from a pass, because a fixture that did not run has not refused anything.

**These need no synthetic mutation: the defect is the mutation.** Every one was red on the tree
that carried the defect it covers, and the commit that closed it records that output. That is
the rule for adding one -- a fixture that has never been seen red is a fixture nobody has shown
can fail.

A refusal is four things and all four are checked: it prints a diagnostic naming the file, the process
ends by itself with exit 1, **it plays no move**, and no sanitizer reports anything. The gate leaves
stdin open and quiet while it waits, because an exit that hangs on the stdin lock ends as soon as the
next command arrives. `sparse-block` is judged on survival instead: nothing in the format says its
block index is wrong, so the reader cannot refuse it and must stay inside `blockLength[]`.

It builds its own engine under `sanitize="address undefined" debug=yes`, from the **working
tree** rather than from `HEAD`, because the gate exists to be run on a change before that change
is a commit. Sanitized on purpose: the tables are `mmap`ed and a read just past the end lands in
the page's zero padding, so the shipped build absorbs exactly the class of defect this gate is
for. **A gate for refusals has to be stricter than the binary it protects**, or it certifies the
reads it cannot see. `corpus-flags` SKIPS loudly without `tbfetch.sh`'s corpus rather than
passing.

### `tests/tbpv.py`

Walk the tablebase PV extension against the **`MAX_PLY` bound its consumers keep**.

```sh
./tests/tbfetch.sh --men 5              # 23 MB, once
python3 tests/tbpv.py                   # 350 positions, about 7 seconds
python3 tests/tbpv.py --bin path/to/sf  # a binary you built
```

`syzygy_extend_pv`'s step 2 appends one move per iteration to `RootMove::pv`, a growable
`RootPVMoves`, and its other three exits are all conditional on the position: `rule50 && is_draw`
is constant-false with `Syzygy50MoveRule` off, `time_abort()` is constant-false whenever
`use_time_management()` is false -- `go infinite`, `go movetime`, `go depth`, which is how a GUI
analyses -- and under `nodestime`, and the tables run out only where the walk leaves them. The
loop's `MAX_PLY` guard is the length bound, and nothing else supplies one: the vector grows, and
the `PVMoves` a root PV is copied into clamps at `MAX_PLY` without saying so.

Dispatched by `sanitizers.yml`, whose corpus step is `continue-on-error`, so a mirror outage
costs this gate its run and not the workflow -- and the gate then SKIPs rather than passing.

**No other gate can fail on this.** `bench` probes no tablebases, so the anchor, both perf gates
and every sanitizer row stay green while the bound is missing. That is the hole this fills.

Two assertions, and they age differently. The engine must answer every position -- a walk with no
bound either outgrows what its consumers keep or does not terminate, and this catches the
second. And no `pv` may exceed `MAX_PLY`, read out of `src/engine/types.h` rather than pinned
here, which is the one that stays true whatever the search does around it.

**The sweep is a reproduction, and reproductions rot.** `tests/tbpv.fens` is 350 seeded KNNvKP
positions driven through one engine with no `ucinewgame` between them -- the state one search
leaves is part of what the next is driven with -- and position 350 is where it reached the
unbounded walk. It does that only through the corpus `--men 5` fetches: add stems and the same
sweep passes on the same defect, because richer tables hand the search different scores and a
different PV to extend. So the gate SKIPS, loudly, when the corpus it is handed is not that one,
and a clean run means "this sequence found nothing" rather than "the bound holds".
