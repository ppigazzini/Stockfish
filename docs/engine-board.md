# The board

`src/engine/types.h`, `src/engine/bitboard.h`, `src/engine/bitboard.cpp`, `src/engine/attacks.h`,
`src/engine/attacks.cpp`, `src/engine/geometry.h`, `src/engine/zobrist.h`, `src/engine/position.h`,
`src/engine/position.cpp`, `src/engine/movegen.h`, `src/engine/movegen.cpp`.

Everything the search stands on: the value domain, square sets, attack generation, the
mutable board, and the move generator.

Audience: board and movegen.

## Where a question lands

| question | file | symbol |
|---|---|---|
| what is a move, in bits | `types.h` | `Move` |
| is this 16-bit word a real move | `types.h` | `Move::is_ok`, against `Move::none` / `Move::null` |
| what does the search see as one position | `position.h` | `Position::key`, `StateInfo` |
| what a move changes, so NNUE can follow | `types.h` | `Dirties`, `DirtyPiece`, `DirtyThreats` |
| which squares does a slider attack | `attacks.h` | `Attacks::attacks_bb`, `Attacks::both_attacks_bb` |
| which of my pieces may not move | `position.h` | `Position::blockers_for_king`, `Position::pinners` |
| is a move off the transposition table legal here | `position.cpp` | `Position::legal` |
| which squares does the side not to move attack | `position.h` | `Position::threats_by` |
| does it give check | `position.cpp` | `Position::gives_check` |
| make and unmake | `position.cpp` | `Position::do_move`, `Position::undo_move` |
| is this a draw | `position.cpp` | `Position::is_draw`, `Position::is_repetition`, `Position::upcoming_repetition` |
| is this capture sequence worth it | `position.cpp` | `Position::see_ge` |
| generate the legal moves | `movegen.cpp` | `generate<GenType>`, `MoveList<GenType>` |
| where the castling rook actually is | `position.h` | `Position::castling_rook_square`, `Position::castling_impeded` |

## Startup: nothing to build

The board builds no table at run time. Every one it reads is `constexpr` and exists before
`main`: `PseudoAttacks`, the slider table `DualMagics` and its rank table, the line tables
`LineBB`, `BetweenBB` and `inverse_RayPassBB`, the Zobrist keys (`Zobrist::generate_keys` in
`zobrist.h`, which `Zobrist::material` also reads for the material key), and the repetition
table below.
`Position::set` reads the line tables to compute blockers and pins, and there is no order to get
wrong: `src/shell/main.cpp` calls no initialiser before the first position is set.

```sh
grep -n 'extern constexpr' src/engine/attacks.cpp
```

## `types.h` -- the value domain

Fixed-width enums for what has a fixed range -- `Color`, `CastlingRights`, `Bound`, `PieceType`,
`Piece`, `Square`, `Direction`, `File`, `Rank`, `MoveType` -- and plain aliases for what is
computed with: `Value`, `Bitboard`, `Depth`, `Key`.

```sh
grep -n '^enum' src/engine/types.h        # the ten, in declaration order
```

`Key` is the transposition key, and `Position::key()` and `Position::prefetch_key()` are the only
public accessors returning one. The pawn, minor-piece, material and non-pawn keys are stored raw in
`StateInfo` but reached only through accessors returning `TypedKey<KeySpace>`, so outside
`position.cpp` they cannot substitute for one another; see [type-design.md](type-design.md).

The encodings are load-bearing rather than arbitrary:

- `Piece` is `colour << 3 | type`, so `type_of` is `& 7` and `color_of` is `>> 3`, and `~pc`
  (flip colour) is `^ 8`. `NO_PIECE` is zero, so `color_of(NO_PIECE)` would answer `WHITE`
  rather than fail; the `assert` in `color_of` is the only thing that says so, and `-DNDEBUG`
  is what ships.
- `Square` is `rank << 3 | file`, so `flip_rank` is `^ SQ_A8` and `flip_file` is `^ SQ_H1`.
- `relative_square(c, s)` is `s ^ (c * 56)` -- a branch-free board flip. `relative_rank(c, r)`
  is `r ^ (c * 7)` for the same reason.
- A `Move` is 16 bits: destination in 0-5, origin in 6-11, promotion type minus `KNIGHT` in
  12-13, a two-bit `MoveType` in 14-15. `Move::none()` and `Move::null()` are sneaked in as
  origin equal to destination, which no real move produces -- and that is what `Move::is_ok()`
  tests. The search reads it as "was there a previous move at all": `(ss - 1)->currentMove`
  after a null move is `Move::null()`, whose `to_sq()` would index a table at square 1, so
  `search.cpp` tests `is_ok()` before using it as an index (`git grep -n 'currentMove).is_ok'
  -- src`).
- `Move::FromSqShift` and `Move::ToSqShift` exist because `movegen.cpp` assembles moves in
  vector lanes rather than through the constructor, and needs the field offsets as constants.

`SQ_NONE` is an in-band 65th value of `Square`. The free `is_ok(Square)` tests it and appears
almost entirely inside `assert`s -- the code is written so that a square is known to be on the
board by construction. Its one real use is `Attacks::safe_destination`, which is how a leaper
table refuses to wrap off the edge. It is a different function from `Move::is_ok()`.

```sh
git grep -n 'is_ok(' -- src | grep -v assert     # the non-assert uses, all but one on Move
```

`using Depth = int` is deliberate. A depth-scaled product feeds a history bonus, two score
margins, a move count, a history magnitude and a reduction denominator -- six different
codomains -- so a type carrying depth through arithmetic would need six output types, which
is the same as needing none.

`types.h` ends with `#include "../shell/tune.h"` placed **after** its own `#endif`, deliberately
outside the include guard, so the tuning macros are visible anywhere `types.h` reaches. That is
how a developer drops a `TUNE(...)` line beside a constant without adding an include. It is also
the one engine-to-shell include in the tree, and the sole entry in `tests/depcheck.baseline`.

## `bitboard.h` -- square sets

A `Bitboard` is a `u64`, one bit per square, LSB = a1. Shifts and masks do the geometry:
`shift(b, dir)` covers the eight directions plus the two double pushes, `shift(b, NORTH)` is
`<< 8`, and the file masks are what stop an east or west shift wrapping onto the far edge. Drop a
mask and the generator produces a move from h4 to a5, and nothing downstream tests a generated
move again.

`pop_lsb` is how every move loop advances, so it is written as `lsb(b)` followed by `b &= b - 1`
and nothing else -- a `tzcnt`/`blsr` pair where the ISA has them. Anything added to it is added
to every iteration of every move loop in the engine. `least_significant_square_bb` is the same
bit without the index, for callers that only want the mask.

`lsb` and `msb` carry a GCC/Clang arm, two MSVC arms and `#error "Compiler not supported."`;
`popcount` has the same two arms and no `#error`, so a third toolchain fails at `lsb` rather than
at the first thing it cannot compile. `constexpr_popcount` beside them is the form a compile-time
table can call, and `src/engine/nnue/features/full_threats.cpp` is its only caller.

`bitboard.cpp` holds only `Bitboards::pretty`, the ASCII dump used from a debugger.

## `attacks.h` -- slider attacks, one struct on every tier

Leapers (king, knight, pawn) come out of `PseudoAttacks`, a `constexpr` table built at compile
time. Sliders are `DualMagic`, one per square in `DualMagics`, also `constexpr`, and **every tier
uses it**. What a tier changes is how `both_attacks_bb(Square, Bitboard)` computes, chosen inside
the function:

| compiled when | how |
|---|---|
| `USE_GFNI_RANK` | hyperbola quintessence on all four rays in the four 64-bit lanes of one 256-bit vector, with a full bit reversal |
| `USE_AVX2` | the same on the diagonal, antidiagonal and file lanes with a byte reversal; the rank from `RankAttacks` |
| `__wasm_simd128__` | the same in two 128-bit vectors, the diagonals in one and the file in the other |
| otherwise | the same in scalar arithmetic, one mask at a time |

```sh
grep -n 'if.*USE_GFNI_RANK\|elif defined' src/engine/attacks.h
```

**There is no PEXT slider path.** `-DUSE_PEXT` is still a real build switch -- `src/Makefile`
sets it for the bmi2 and later x86-64 tiers -- but nothing in attack generation reads it: the
`pext(b, m)` macro in `types.h` has no consumer at all, and `HasPext` reaches only the compiler
banner in `src/platform/misc.cpp`. This is a gap, not a design. Do not add a PEXT row to the table
above on the strength of the macro existing.

```sh
git grep -n 'pext\|HasPext' -- src | grep -v Makefile
```

Hyperbola quintessence computes attacks arithmetically from a reversal, and **the rank is the one
direction a byte reversal cannot serve**. File, diagonal and antidiagonal put every square in a
different byte, so reversing bytes reverses them; a rank's eight squares share one byte. So every
path but one takes the rank from `RankAttacks` in `attacks.cpp`, `RankAttacks[occ6][file]`, indexed
by the six inner bits of the rank occupancy (the edge squares never change the attack set) and the
slider's file, `alignas(64) constexpr`, and shifts the row into the slider's rank. The exception is
a GFNI host -- `x86-64-avx512icl` is the one enumerated tier that passes `-mgfni` -- where
`vgf2p8affineqb` reverses the bits inside each byte, the byte shuffle and that together are a full
bit reversal, and the rank is solved in the vector's fourth lane (`USE_GFNI_RANK`). The table
compiles out there.

`both_attacks_bb` returns the bishop and rook attack sets for one square in a single call.
`DualMagic` is four bitboards and `alignas(32)`, because the AVX2 paths load a square's entry as
one aligned 256-bit vector: dropping the alignment turns a legal aligned load into a fault. **The
order of the four is a contract too.** Without GFNI it is diagonal, antidiagonal, file and the
square itself, which the hyperbola subtracts: the wasm path loads `maskDiag` and `maskAntidiag` as
one 128-bit pair, so those two are adjacent. Under `USE_GFNI_RANK` it is diagonal, file,
antidiagonal and rank, so that one OR of the two 128-bit halves folds the bishop lanes (0 and 2)
and the rook lanes (1 and 3), and the square is made from `s` where it is needed.

Five call sites in `position.cpp` want both sets and get them from one call --
`set_extra_bitboards`, `attackers_to`, `gives_check`, `update_piece_threats` and `see_ge`:

```sh
grep -n 'both_attacks_bb' src/engine/position.cpp
```

At `x86-64-avx512icl` `update_piece_threats` is a second body, which reads no attack table.
`geometry.h` permutes the board into **rays from the focus square**, eight bytes to a direction with
the knight's square first, so the closest piece on every ray is one subtraction and an xor. The
threats that appear, disappear or are uncovered come out as masks over those 64 bytes, already
filtered by `OutgoingInclusions` and `IncomingInclusions` to the pairs the net has a feature for.
`move_piece` and `swap_piece` call `update_piece_threats_on_move` and
`update_piece_threats_on_mutate` there, which do both halves of the change from one load of the
board. The two bodies must list the same threats, in any order, and the bench signature across the
tiers is what holds that.

`Attacks::attacks_bb(pt, s, occupied)` makes the same call and keeps one half. The half it drops
is dead code only where the call is inlined -- an out-of-line copy computes both -- which is why
`both_attacks_bb` is `sf_always_inline`.

**Which implementation is compiled changes the code but not the answer.** Every tier must produce
the same attack sets, and what holds that is the compile matrix benching one signature after every
architecture build it does ([tooling-ci.md](tooling-ci.md)).

`LineBB`, `BetweenBB` and `inverse_RayPassBB` are `constexpr` as well, so nothing in this file is
built at run time; `diag_mask_bb` and `antidiag_mask_bb` read their masks out of `DualMagics`.
`between_bb(s1, s2)` **includes `s2`** for every ordered pair, aligned or not -- the `| s2` sits
outside the line mask in `BetweenBB`'s initialiser, and a `static_assert` beside it holds that --
which is what lets the evasion generator use it as a target mask and thereby include capturing
the checker, and what makes `Position::upcoming_repetition`'s `between_bb(s1, s2) ^ s2` a removal.

## `position.h` / `position.cpp` -- the board

`Position` holds the piece array, the by-type and by-colour bitboards, per-piece counts, the
castling rights mask, rook squares and paths, the side to move, the game ply, the Chess960 flag,
one scratch `Dirties`, and its own state history: `stateInfos[MAX_HIST]`, a ring indexed by
`stateIdx`, with `st` pointing at the current entry. Everything else about the position lives in
that ring, which makes a `Position` large -- the engine puts the ones it makes in passing on the
heap.

### `StateInfo` and the copy boundary

State that cannot be recomputed cheaply is copied per move; state that can be is not. **The
member order in `StateInfo` is what implements that split**, because `do_move` copies with

```cpp
std::memcpy(st, previousSt, offsetof(StateInfo, key));
```

`key` is the first member below the `// Not copied when making a move` comment, so it is the
boundary itself. Add a member above `key` and it is copied; add it below and it must be written
unconditionally by `do_move` before anything reads it, or a node inherits the parent's value.
Neither mistake is a compile error and neither is a fault -- the first costs a copy per node, the
second is a wrong search. `do_null_move` copies further, up to `blockersForKing`, because it
recomputes less.

```sh
sed -n '/^struct StateInfo/,/^};/p' src/engine/position.h
```

Repetition detection walks the ring backwards by index, `(stateIdx - i) & (MAX_HIST - 1)`, and
every walk is bounded by `StateInfo::repWindow`: the plies since the last capture, pawn move or
null move, which `do_move` clamps at `MAX_HIST - 1`, because a walk longer than the ring reads
entries the game has already overwritten. Fifty-move detection walks nothing; `is_draw` reads
`rule50`. `types.h` asserts that `MAX_HIST` covers the search's depth plus the fifty-move window.
That it is a power of two, which the mask depends on, is a comment beside it and is not
asserted: a value that is not one compiles, and the mask then reads the wrong entries.

A position is copied whole or not at all. `copy_from` takes the board and the ring together and
repoints `st` into the copy's own ring; the memberwise copy it uses is private, because a plain
copy would leave both objects writing one history. `copy_state_infos` copies the ring alone.

### `do_move` and `undo_move`

Two overloads. The short one -- `do_move(m)`, which computes `givesCheck` itself and records
into a scratch `Dirties` -- is for perft, the shell replaying a game, the tablebase prober, and
the search's moves that feed no evaluation: Step 6's TT look-ahead, `syzygy_extend_pv` and
`extract_ponder_from_tt`. The node takes the long one, which additionally carries `givesCheck`
(already computed by the caller), the `Dirties&` NNUE record, and a `const SharedHistories*` for
the prefetches.

`do_move` maintains the incremental state: the Zobrist key, the pawn/minor/non-pawn/material keys,
the check information, and the dirty-piece record. It also issues the history prefetches from the
point the child's keys become final -- inside `do_move` rather than at the caller, because that is
where the lead time is longest. The exceptions are issued by the search's own `do_move` before
the make: the transposition prefetch, from `prefetch_key`, which predicts the child's key from the
move alone and so starts the load earlier still, and the continuation-correction entries at
`(ss - 1)`, `(ss - 3)` and `(ss - 5)`, which need only the moved piece and the destination. The
history prefetches run after the side to move flips: the keys the correction rows are indexed by
fold the side into their low bit, so a prefetch issued before the flip loads the neighbouring
row. The correction-history prefetches are written out at the call site rather than wrapped in a
helper: a function whose only effect is a prefetch has no observable effect, so the compiler may
delete the call, and prefetches silently missing score as an *improvement* on the instruction
axis ([tooling-ci.md](tooling-ci.md)).

`undo_move` restores by stepping `stateIdx` back one and reversing the placement; it does not
restore the non-copied half, which the next `do_move` recomputes.

### Repetition, and why it is a hash table

`upcoming_repetition` answers a harder question than "have we seen this position": it asks whether
the side to move *can force* a repetition, which lets the search cut off before playing it. It
still walks the state ring, two plies at a time, but at each candidate distance the question
"is the difference between these two keys a single reversible move, and which one" is answered by
a table probe rather than by generating moves -- Marcel van Kervinck's upcoming-repetition
algorithm. The table is `repetitionTable` in `position.cpp`, `REPETITION_TABLE_SIZE` slots indexed
by `repetition_hash`, laid out by Robin Hood hashing: each slot records how far its key sits from
its home slot, so a probe stops at the first slot whose distance is smaller than its own.

**A key match is verified, not trusted.** The move's path must be empty, and swapping its two
squares in the current `piecePlacement` must give the earlier state's, so a Zobrist collision
cannot report a repetition that is not one.

The table is a pure function of the Zobrist keys (`zobrist.h`) and `PseudoAttacks`, both
`constexpr`, so it is generated and `static_assert`ed at compile time, with no startup order to
get wrong.

### `see_ge` -- static exchange evaluation

`Position::see_ge(m, threshold)` answers "is the exchange on this square worth at least this
threshold" without searching it, by alternately removing the least valuable attacker. It is what
separates a good capture from a bad one in the move picker, and what several pruning rules consult
before discarding a move. It is a *bound* test, not a value: it returns a `bool` and gives no
number back, so a caller wanting the size of the exchange has to bisect it.

## `movegen.cpp` -- the generator

`generate<Type>` is instantiated for `CAPTURES`, `QUIETS` and `EVASIONS`, each `static_assert`ing
it is not `ALL`; `generate<ALL>` is a separate explicit specialisation that returns the evasions in
check and otherwise the captures followed by the quiets, with nothing filtered out. `MoveList<Type>`
in `movegen.h` is the wrapper that owns the buffer.

Only the pawn generator is templated on colour, which is what folds its push directions and
promotion ranks to constants. `generate_moves` and `generate_list` take the colour at run time, so
each `GenType` is one instantiation of them rather than two.

**Legal by construction.** Every list the generator returns is legal, so no generated move is
tested again. `Position::legal` is for a move that did not come from the generator -- the
transposition move, which a 21-bit key collision or a racing write can make unplayable:

```sh
grep -rn 'pos.legal(' src/engine/
```

Each piece answers for its own king in a mask:

- **a pinned piece** -- `generate_moves` walks a type's unpinned pieces and then its pinned ones,
  cutting a pinned piece's targets to `line_bb(ksq, from)`. A pinned knight is never walked, since
  no knight move stays on a line.
- **a pawn** -- `generate_pawn_moves` builds three masks from `blockers_for_king(Us)`: a pinned pawn
  pushes only on its king's file and captures only along its king's diagonal or anti-diagonal
  (`Attacks::diag_mask_bb`, `Attacks::antidiag_mask_bb`), en passant included.
- **the king** -- its targets lose `threats_by(ALL_PIECES)`, the squares the side not to move
  attacks. `compute_threats`, run by the first `threats_by` after `set_extra_bitboards` clears
  them, computes them with that king removed from the occupancy, so a king in check cannot step
  back along the checking ray: with the king in the occupancy the ray stops at the king and the
  square behind it reads as safe.
- **castling** -- emitted with the quiets only, so never in check, and only when the path is empty,
  no square of `between_bb(ksq, to)` -- the king's destination included -- is threatened, and the
  castling rook is not a blocker for its own king.
  That last test is **unconditional**, not gated on Chess960: `Position::set` adopts the first rook
  it meets walking in from the corner, so a sloppy castling field records a 960 rook square on a
  board the option calls standard. In standard geometry a corner rook lies on no line between its
  own king and any slider, so there the test can never reject. `tests/cases/castling.uci` is that
  board under both options.

The capture list and the quiet list of one picker share their slider attack sets through
`SliderCache`, **positionally**: the k-th set the capture list writes is the k-th the quiet list
reads. That holds only while both walk the pieces in the same order -- bishops, rooks, queens, each
type's unpinned pieces before its pinned ones, each by ascending square -- so a change to that walk
in one list and not the other hands a piece another piece's attacks, and every move it then
generates is still well-formed. The qsearch and ProbCut capture lists have no quiet list after
them, and whether they fill the cache anyway is chosen per compiler, by what each one's inliner
makes cheaper: `SF_QCAPTURE_FILLS_SLIDERS` in `movegen.h`.

**Under check, evasions are one set.** No capture/quiet split: there are few evasions and omitting
any is unsound. Under *double* check `generate_list` skips the non-king generators entirely, because
no interposition or capture can answer two checkers. Otherwise the target mask is
`between_bb(ksq, lsb(checkers))`, which includes the checker's own square, so captures of the
checker are in the same sweep.

### En passant, the capture the masks cannot see

The pin masks keep a pinned pawn on its pin line. They cannot see the **rank pin**: an en-passant
capture empties two squares of one rank, so a pawn that is no blocker for its king while the
captured pawn stands beside it can still uncover that king along the rank. Nothing in the generator
tests for it. What keeps that capture off the list is that **`st->epSquare` is only ever written
when a legal en-passant capture exists.** Both writers do that check: `Position::set` walks every
attacking pawn and clears the square unless one of them can capture without exposing its king, and
`do_move` sets it after a double push only when the push uncovers no check on the enemy king --
the pushed pawn was not a blocker for it, or stood on its file -- and a capturing pawn is not a
blocker for that king, or lies on the line from the king through the new en-passant square --
judged on the blockers of the position before the push, where the captured pawn was not yet on
the rank.

```sh
grep -n 'epSquare *=' src/engine/position.cpp
```

### What `legal()` checks

`Position::legal(m)` takes an arbitrary 16-bit move and says whether it is one the generator would
produce here. A move that is not `NORMAL` -- castling, en passant, a promotion -- goes the slow way,
`MoveList<ALL>(*this).contains(m)`, and is right by construction. A `NORMAL` move is checked
directly: the moving piece is the side to move's, the destination holds none of its pieces, the
geometry is the piece's (a pawn's push, double push or capture), and then

- **a king move** -- the destination is not in `threats_by(ALL_PIECES)`, the same x-ray set the
  generator uses;
- **anything else** -- in double check nothing is legal; in single check the destination must be
  on `between_bb(ksq, checker)`; and the piece must not be a blocker for its own king unless it
  moves along the ray to or from that king.

### `MAX_MOVES` is a buffer contract, not a headroom number

`MAX_MOVES` is 256 in `types.h`, which is above the 218 legal moves of the record position, so a
move list is a fixed array and the generator never allocates. On `USE_AVX512ICL` it is also a
**hard requirement**: `splat_moves` writes a full 512-bit register -- 32 moves -- regardless of
how many squares the bitboard held, so the buffer must have 32 slots past the worst case. A
`static_assert` in `movegen.cpp` states it, and it is the only thing that does; the function is
never told where the buffer ends and cannot check.

```sh
grep -n 'static_assert(MAX_MOVES' src/engine/movegen.cpp
```

A caller that hands `splat_moves` a pointer with fewer than 32 slots behind it corrupts whatever
follows, on one architecture, with no assert to hit.

## Chess960

Castling is stored as rights plus the rook's origin square (`castlingRookSquare`) and the squares
that must be empty (`castlingPath`), so king and rook may start anywhere on the back rank and may
pass through each other's squares. A castling move is encoded as **king takes own rook**, which is
unambiguous where "king moves two squares" is not.

`move_to_uci(m, chess960)` is where that meets the outside world: with `chess960` false it
rewrites the destination to the king's own destination, on the g- or c-file, because that is the
only form a non-Chess960 GUI accepts.

This is why `tests/perft.sh` carries Chess960 rows: standard-chess castling hides an entire class
of bug, and the same FEN means two different positions under the two dialects.

## The gates

| gate | what it proves here | owned by |
|---|---|---|
| `tests/perft.sh` | move generation is right, in both dialects | this page |

```sh
./tests/perft.sh
```

Node counts at depth, over standard and Chess960 positions. Most of the rows are Chess960 for
the reason above: standard-chess castling hides a whole class of bug, and the same FEN means two
different positions under the two dialects.

The counts are **facts about chess**, not a golden. A mismatch is always a movegen bug and never
an update candidate.

**It cannot see a key that desyncs and resyncs**, because perft counts leaves -- a position whose
Zobrist key goes wrong and comes back right generates the same moves and reaches the same total.
Neither can the anchor, which is a fixed position list. Nothing in the tree proves the key
faithful ([tooling-ci.md](tooling-ci.md)).

`tests/uci_driver.py perft` reads the same positions and the same expected counts out of this
script rather than a copy, and speaks UCI directly for a host with no `expect`. It is not the
substitute in CI, where `expect` is installed and the script itself is what runs.
