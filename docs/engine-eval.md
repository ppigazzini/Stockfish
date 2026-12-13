# The evaluation

`src/engine/evaluate.h`, `src/engine/evaluate.cpp`, `src/engine/nnue/` -- the feature
transformer, the accumulator, the layers, and the feature sets under
`src/engine/nnue/features/`.

A neural network evaluates the position. `evaluate.cpp` turns its output into the value the
search uses.

Audience: evaluation and NNUE.

## Where each thing lives

| Question | File | Symbol |
|---|---|---|
| what the search calls | `engine/evaluate.cpp` | `Eval::evaluate` |
| how the raw evaluation is produced | `nnue/network.cpp` | `Network::evaluate` |
| dimensions and layer order | `nnue/nnue_architecture.h` | `L1`, `L2`, `L3`, `NetworkArchitecture` |
| the accumulator and its stack | `nnue/nnue_accumulator.h` | `Accumulator`, `AccumulatorStack` |
| the refresh cache | `nnue/nnue_accumulator.h` | `AccumulatorCaches`, its `Entry` |
| accumulator to layer input | `nnue/nnue_feature_transformer.h` | `FeatureTransformer`, its `transform` |
| which inputs the sparse layer skips | `nnue/nnz_helper.h` | `NNZInfo` |
| the file format and its bounds | `nnue/network.cpp`, `nnue/nnue_common.h` | `read_header`, `read_little_endian` |
| the per-ISA kernels | `nnue/simd.h` | one arm per `USE_*` macro |

## The network, shape first

```
                        accumulator, L1 = 1024 per perspective
features (3 sets) ----> pairwise-multiply each half -> 512 u8 per perspective
                        concatenated, side to move first  ->  1024 u8

1024 -> fc_0 -> L2 ----(SqrClippedReLU || ClippedReLU)---> 2*L2 --.
                                                                  |
     2*L2 -> fc_1 -> L3 --(SqrClippedReLU || ClippedReLU)-> 2*L3 --+-> fc_2 -> 1
```

Two things in that picture are easy to get wrong, and both are in
`NetworkArchitecture::propagate`.

**`fc_2` reads the `fc_0` activations as well as the `fc_1` ones.** Its declared input width is
`FC_0_OUTPUTS * 2 + FC_1_OUTPUTS * 2`, and both activation pairs are written into the same
`concat_buffer`, so the second layer is skipped over rather than passed through. A second skip sits
on top of that: `propagate` adds `fc_0_out[L2-2] - fc_0_out[L2-1]` to `fc_2`'s single output before
scaling. Treating this as a plain chain is the mistake that makes a layer look removable.

**`L1` is the accumulator's width AND `fc_0`'s input width, and that is arithmetic rather than
identity.** `FeatureTransformer::transform` multiplies the low half of a perspective's `L1`
accumulator by its high half, shifts by 7, and packs to `u8` -- 512 outputs per perspective -- then
concatenates the two perspectives. Halving and doubling cancel. Change `L1` and both widths move
together; change the pairing and only one does.

Everything is integer arithmetic. `nnue_common.h` fixes the types -- `BiasType = i16`,
`WeightType = i8`, `ThreatWeightType = i8`, `TransformedFeatureType = u8` -- and
`WeightScaleBits` fixes where the binary point sits, so a layer is a multiply and a shift rather
than floating point. That is what makes the forward pass affordable at every leaf.

**Every feature-transformer weight row is `i8` and the accumulator is `i16`**, so a row is
widened as it is added. On x86 with SSSE3 or better the widening is paid once per TWO rows:
`apply_feature_pair` in `nnue_accumulator.cpp` interleaves the bytes of two rows with an
unpack and sums each pair with one `maddubs` against a vector of ones, which is one shuffle
where a sign extension per row was two. `apply_combined_features` pairs the rows of each sign
within a feature set and, when the piece-square rows are odd in number, pairs the last of them
with the first threat or pawn-pair row, so at most one row per sign is widened alone. `simd.h` defines `USE_PAIRED_WIDENING_ADD`
where the kernel applies. There the rows stay in file order: the unpack undoes exactly the block
order `packus` needs, so `FeatureTransformer::permute_weights` moves only the biases, and moves
the rows too only where the kernel does not apply.

**There are thirty-two of everything after the transformer.** `Network` holds
`NetworkArchitecture network[LayerStacks]` and `Network::evaluate` picks one from the piece
count and the two queens: `(pos.count<ALL_PIECES>() - 1) / 4` is the piece-count bucket, scaled
by four, and the low two bits say whether the side to move and its opponent each still have a
queen. A change to the bucket formula changes which of thirty-two weight sets a position is
evaluated by, so it is a network-format change and not a tuning tweak.

The selected stack's output, divided by `OutputScale`, is the whole raw evaluation:
`FeatureTransformer::transform` writes the activations and returns no term of its own, so nothing
reaches the evaluation except through the bucket's stack. The activations do not depend on the
bucket, which is what lets `Network::trace_evaluate` transform once and propagate the same buffer
through all thirty-two stacks.

## The accumulator is the whole design

The first layer is enormous -- 1024 outputs over a feature space of tens of thousands of inputs --
and evaluating it from scratch at every node would dominate everything else.

It is never evaluated from scratch. The accumulator holds that layer's output for the current
position, and a move **updates** it: features that turned off are subtracted, features that turned
on are added. A move changes a handful of features, so the update is a few vector operations
instead of a full matrix multiply.

This is why `Position::do_move` records a `DirtyPiece`: the update needs to know exactly what
changed, and reconstructing that from two board states would cost more than the update saves.

`src/engine/nnue/nnue_accumulator.cpp` is the largest file under `src/engine/nnue/` because this is
where the engine's time goes:

```sh
wc -l src/engine/nnue/*.cpp src/engine/nnue/*.h src/engine/nnue/*/*.* | sort -n | tail -5
```

**The stack** holds one `AccumulatorState` per ply -- `MaxSize = MAX_PLY + 1` -- so unmaking a move
is a `pop()`, which only decrements `size`. **Evaluation is lazy**: an accumulator is brought up to
date only when someone asks for it, so plies pruned without being evaluated never pay.
`find_last_usable_accumulator` walks back to the nearest usable state, which is either a computed
one or the state just before a change that forces a refresh.

Bringing that state forward is not a two-way choice. `AccumulatorStack::evaluate_side` picks between
three, and `AccumulatorStack::evaluate` has a fast path when both perspectives are already computed:

```mermaid
flowchart TD
    E["AccumulatorStack::evaluate"] --> B{"last usable accumulator<br/>computed for BOTH sides?"}
    B -->|yes| FB["forward_update_incremental_both"]
    B -->|no| S["evaluate_side, per perspective"]
    S --> C{"last usable accumulator<br/>computed for this side?"}
    C -->|yes| F["forward_update_incremental<br/>walk forward from it"]
    C -->|no| H{"own king moved, piece-square block unchanged,<br/>prev ply computed, enough pieces,<br/>same board half, add_sq == SQ_NONE?"}
    H -->|yes| HY["update_accumulator_hybrid"]
    H -->|no| R["update_accumulator_refresh_cache<br/>then backward_update_incremental"]
```

**Any move of the perspective's own king ends the incremental chain, whatever square it moves to,
and so does any move that changes that perspective's piece-square block.** The refresh predicate is
the whole condition, and it tests nothing else:

```sh
sed -n '/^bool K32H3::requires_refresh/,/^}/p' src/engine/nnue/features/k32h3.cpp
```

It returns true for `diff.pc == make_piece(perspective, KING)`, and when the block the
accumulator was computed under differs from the block after the move. Every feature in all three
sets is indexed relative to that king's square -- `make_index` takes `ksq` in `k32h3`,
`full_threats` and `pp_3wide` alike -- so a king move renumbers the entire input space for that
side. The piece-square set also selects its weights by block, so a change of block swaps the whole
set's weight rows. Do not read `KingBuckets` as the boundary: `SQ_E1` and `SQ_E2` sit in
different buckets and both are refreshes, because the bucket is not what the predicate looks at.

**The mirror is what the hybrid guard tests, and it is a different question.** The guard is
`(int(dirtyPiece.from) & 0b100) == (int(dirtyPiece.to) & 0b100)` -- bit 2 of the square index, the
file bit separating a-d from e-h. Each feature set carries an `OrientTBL` keyed on that bit, so a
king crossing it flips the orientation of every threat and pawn-pair index too, and the
already-computed threat deltas the hybrid path carries forward from the previous ply would be in
the wrong orientation. Inside one half those deltas stay valid, so the path is available.

**What the hybrid path actually does** (`update_accumulator_hybrid`) is start from
`accumulators[size - 2]` -- the **previous ply**, not two back -- subtract the refresh-cache entry
for the old king square, add the entry for the new one, apply the threat and pawn-pair deltas
incrementally, and refresh both cache entries on the way through. Its four remaining guards:

- the block the previous ply was computed under equals the block now -- a king that captures the
  opponent's queen, or its last heavy piece, changes the block every piece-square weight row is
  chosen by, and both cache entries the path reads were computed under the other one;
- `accumulators[size - 2].computed[perspective]`, the previous ply it starts from;
- `pos.count<ALL_PIECES>() >= MIN_PC_COUNT_HYBRID`, a function-local `constexpr` in
  `evaluate_side` -- below that piece count a plain refresh is cheap enough that the extra
  bookkeeping does not pay, which makes this an opening and middlegame optimisation;
- `dirtyPiece.add_sq == SQ_NONE`, spelled in the source as `// excludes castling`. Castling is the
  one king move that also places a second piece, and `types.h` says so at `DirtyPiece`:
  *castling uses add_sq and remove_sq to remove and add the rook*.

**The refresh cache** (`AccumulatorCaches`) is what makes the last branch affordable. It is
per-Worker and indexed `[block][square][colour]`, so 384 entries. Each `Entry` holds an
accumulation and the `pieces` array and `pieceBB` it was computed from, so a refresh diffs against
that cached board rather than starting from the biases -- usually a handful of features rather
than all of them. The idea is Luecx's, from Koivisto, and the header calls it by its usual
name, Finny tables.

**An unseeded cache is indeterminate memory, not an empty one.** `AccumulatorCaches()` is the
defaulted constructor and `entries` is a plain array of POD `Entry`, so every accumulation holds
whatever the allocation held until `clear(network)` writes the feature transformer's biases over
it. A `Worker` is built before a net is necessarily resident -- `Engine` sizes the pool while
`networkFile` is still empty -- so `Worker::ensure_network_replicated` is what seeds it, and it must
run before the worker evaluates anything.

## The feature sets

Three, under `src/engine/nnue/features/`, all feeding **one** accumulator:

| Set | Alias in `nnue_architecture.h` | What it encodes | `Dimensions` |
|---|---|---|---|
| `K32H3` | `PSQFeatureSet` | (block, king square, piece, piece square) | `NumBlocks * BlockDimensions` |
| `FullThreats` | `ThreatFeatureSet` | which piece attacks which | a literal in `full_threats.h` |
| `PP_3Wide` | `PairFeatureSet` | pawn-pair structure | `PawnIds * (PawnIds - 1) / 2` |

The accumulator is computed twice, once from each side's point of view, and `transform` reads
the side to move's half first. "K32" is the king's square in 32 buckets: the header states the
convention as *position mirrored such that king is always on e..h files*, so `KingBuckets` folds
the a-d files onto e-h and `OrientTBL` mirrors every square with it. "H3" is the heavy material,
in three blocks: no rook or queen on the board, some rook or queen but none of the opponent's
queens, and an opponent queen. `K32H3::block` computes it per perspective, and each block is a
`BlockDimensions`-wide slice of the set -- 32 king buckets of `PS_NB` -- so `Dimensions` is three
of them. A feature's index is relative to its block: `make_index` knows nothing of the block, and
`FeatureTransformer::psq_weights(block)` picks the block's weight rows.

The threat and pair weights share one array. `FeatureTransformer` keeps `weights` for the
`K32H3` half and `threatAndPpWeights` for the other two concatenated, reached through
`threatWeightData()` and `pawnPairWeightData()`. The concatenation is load-bearing and is asserted
where it can be seen:

```sh
grep -n 'PairFeatureSet::IndexBase == ThreatFeatureSet::Dimensions' \
  src/engine/nnue/nnue_feature_transformer.h
```

`PP_3Wide::IndexBase` is a literal in `pp_3wide.h` and `FullThreats::Dimensions` is a literal in
`full_threats.h`; the `static_assert` is the only thing holding the two literals together, and
without it a pawn-pair index would silently address threat weights.

Because there are three sets, `do_move` maintains three dirty records, not one. `types.h` groups
them:

```cpp
struct Dirties {
    DirtyPiece     dirtyPiece;
    DirtyThreats   dirtyThreats;
    DirtyPawnPairs dirtyPawnPairs;
};
```

`AccumulatorState` inherits both `Accumulator` and `Dirties`, which is why every path above reaches
`latest().dirtyPiece` without a second lookup.

The threat list needs a bound, and `types.h` works it out beside `DirtyThreatList`:

> A piece can be involved in at most 8 outgoing attacks and 16 incoming attacks. Moving a
> piece also can reveal at most 8 discovered attacks. This implies that a non-castling move
> can change at most (8 + 16) \* 3 + 8 = 80 features.

The same comment computes 36 for a castling move, so 80 is the binding case. `DirtyThreatList` is
sized 96 -- 80 plus 16 spare, so that vectorised stores near the end of the list can write past it
without bounds checking. Shrinking it to 80 is therefore a buffer overrun, not a saving.

## The layers, and the sparsity trick

`fc_0` is `AffineTransformSparseInput`. After the pairwise transform most of its 1024 `u8` inputs
are **zero**, and multiplying by zero is work that can be skipped.

**The transformer builds the index list; the layer only consumes it.**
`FeatureTransformer::transform` takes an `NNZInfo<L1>&` out-parameter and fills it through
`nnzInfo.make_cursor(p)` while it is
already holding each output vector in a register; `fc_0.propagate` reads `nnzInfo.nnz` and
`nnzInfo.count`. Putting the scan in the layer would mean loading the whole transformed vector a
second time. The entries index non-zero **chunks** of four inputs, not individual inputs --
`u16 nnz[Dimensions / 4]` in `nnz_helper.h` -- so the granularity the layer skips at is four
columns.

The activation after `fc_0` and again after `fc_1` is a concatenation of two functions of the same
input -- `SqrClippedReLU` (`nnue/layers/sqr_clipped_relu.h`) alongside `ClippedReLU`
(`nnue/layers/clipped_relu.h`) -- so the network gets a quadratic term without a second layer. Under `USE_PAIR_ACTIVATIONS` both are produced by one `propagate_pair` call instead of
two `propagate` calls; the values are the same either way.

`src/engine/nnue/simd.h` carries the vector kernels, with an arm per ISA (`USE_AVX2`, `USE_SSE41`,
`USE_SSSE3`, `USE_NEON`, `USE_LASX`, `USE_LSX`, and a scalar fallback). **Which arm compiles changes
the instruction sequence but must not change the result**: every architecture in the compile matrix
has to reproduce the same bench signature, and that is what catches a saturation or narrowing that
behaves differently at one vector width.

`permute_weights()` ties a kernel to the in-memory layout, not to the file. The file holds the
weights in the network's own order, and `FeatureTransformer::read_parameters` permutes them into the
order `packus` reads -- the biases always, the rows only without the widening unpack, which reads
them in file order. Nothing writes them back: `export_net` writes the bytes
of the embedded file, not the resident transformer.

## `evaluate.cpp` -- from network output to a search value

`Network::evaluate` returns the selected stack's output, and `Eval::evaluate` passes that raw value
to `scale_evaluation`, which adjusts it in four steps. Read the current arithmetic from the
functions rather than from here, because every constant in them is tuned and moves with the next
SPSA patch:

```sh
sed -n '/^static int simple_eval/,/^}/p;/^Value scale_evaluation(.*) {$/,/^}/p' src/engine/evaluate.cpp
```

What survives tuning is the shape, and each step is doing something specific:

- **Alignment** weighs the network against `simple_eval`, the material balance from the side to
  move. Both are squashed into [-1024, 1024] and multiplied, so the product is positive where the
  network agrees with the material and negative where it sees compensation the material does not.
  Agreement moves the evaluation away from zero and disagreement pulls it towards zero: a
  straightforward position is trusted beyond its nominal score, a compensated one short of it.
- **The material scale** multiplies the blended value by a factor that grows with the material on
  the board, both sides' pawns and pieces alike.
- **The fifty-move damping** scales the value down by `pos.rule50_count()`: an advantage that cannot
  be converted before the rule draws the game is not worth its nominal value.
- **The clamp** is `std::clamp(v, VALUE_TB_LOSS_IN_MAX_PLY + 1, VALUE_TB_WIN_IN_MAX_PLY - 1)`, which
  keeps the evaluation **strictly** inside the tablebase band, so an estimate can never be read as a
  proven verdict or a mate. [tablebases.md](tablebases.md) shows the other side of that band.

`scale_evaluation` reads the position and nothing else, so the final figure `eval` prints is the one
every thread searches with.

`assert(!pos.checkers())` -- **the evaluation is never called in check.** The network is not trained
on positions in check, and the search always resolves the check first. `Eval::trace` returns
`"Final evaluation: none (in check)"` rather than asserting, because `eval` is a user command.

## The net file

`Network::read_parameters` reads a fixed header and then one section per weight block, each section
checked against its own hash by `Detail::read_parameters`:

| Bytes | Field | Checked by |
|---|---|---|
| 0-3 | `Version` (`nnue_common.h`) | `read_header` |
| 4-7 | architecture hash | `read_parameters`, against `Network::hash` |
| 8-11 | description length | grown against the stream, never trusted |
| 12.. | description | -- |
| then | `FeatureTransformer` section | its own hash word |
| then | `NetworkArchitecture` x `LayerStacks` | one hash word each |

The description length is the one field a reader would naively `resize()` on. It is a `u32`
straight out of the file, so the loop in `read_header` grows the string in 4 KiB chunks and
refuses as soon as the stream delivers fewer bytes than the header promised. **A declared length
is not evidence; a delivered byte is.** The obvious `tellg`/`seekg` form would also have refused
the shipped network, whose `MemoryBuffer` implements no seeking.

`read_parameters` ends on `stream.peek() == eof`, so trailing bytes are a refusal too.

**A failed read has already overwritten the live network.** Sections are read straight into the
resident object, so a file with a good `FeatureTransformer` and a bad later section leaves the net
half one file and half the other. `load_external` and `load_internal` answer that by clearing
`evalFile.current` and `netDescription` on failure: the engine then either reloads on the next
selection or refuses to search, and both are states this seam already knows how to be in.

### Every array is plain little-endian

`FeatureTransformer::read_parameters` reads its four arrays with `read_little_endian` and nothing
else: no compression, no magic string, no byte count. The transformer's weight rows are `i8`, so
there is nothing a variable-length encoding would shorten.

Both affine layers read every weight one at a time through `read_little_endian<WeightType>`:

```sh
grep -n 'read_little_endian<WeightType>' \
  src/engine/nnue/layers/affine_transform.h \
  src/engine/nnue/layers/affine_transform_sparse_input.h
```

so what looks like a four-line helper is the inner loop of a net load. Two properties of it are
deliberate and neither is obvious.

**The bytes land in a `u8[]` and the result is `memcpy`'d out.** `IsLittleEndian` is a runtime bool
rather than a constant, so reading straight into the result on one arm compiled *two* `stream.read`
call sites; one array serves both, and the arms differ only in how they assemble it.

**That array is zero-initialised and the result is not.** A short read writes fewer bytes than asked
and sets `failbit`, leaving whatever the storage held -- and reading the object back is then an
indeterminate-value read. Zeroing a byte array before the read makes those bytes 0 with no branch
and no test of the stream, which is what a test would have cost: `stream`'s `operator bool` calls
`fail()`, and `fail()` lives in the **virtual** base `basic_ios`, so reaching it needs a vtable
vbase-offset traversal. `gcount()` is a plain member of `basic_istream` and would have been cheaper;
neither is needed.

The reason to care is not tidiness. `read_header` takes this result as the description length
and `Network::read_parameters` as a section hash, so a truncated net would otherwise be judged
by an indeterminate number. Zeroing the *result* instead is a different shape and was measured
to cost, by perturbing what gets inlined in this header; the figure and the command that
produced it are in the comment above `read_little_endian` in `nnue_common.h`.

### Where the net comes from

The default network name lives in `evaluate.h` as `EvalFileDefaultName`, the Makefile greps it out
of that header, and `scripts/net.sh` fetches and verifies it. `EvalFile` can point at another at
runtime, through the option's `OnChange` in `src/shell/engine.cpp`.

How it gets into the binary depends on which binary:

| build | mechanism |
|---|---|
| ordinary | `INCBIN(EmbeddedNNUE, EvalFileDefaultName)` in `nnue/network.cpp` |
| universal | `#embed EvalFileDefaultName` in `universal/nnue_embed.cpp`, guarded by `__has_embed`, falling back to a generated `network_dump.inc` |
| macOS x86-64 slice | neither: the net is embedded only in the arm64 slice, and the x86 slice `mmap`s it out of its own executable at an offset patched in after the link by `src/universal/patch_x86_slice.sh` |

`#embed` is a C++26 feature used as an extension, so `universal/nnue_embed.cpp` compiles at
`-std=c++20` with `-Wno-c++26-extensions`. The per-architecture entry object beside it takes
`-std=c++20` and not the warning flag -- it uses no `#embed` -- while the rest of the engine is
`-std=c++17`.

The `padding` variable beside the array is not decoration: `#embed` yields exactly the file's bytes,
while `network_dump.inc` is a C string literal with a trailing NUL, so `gEmbeddedNNUESize` subtracts
1 in the fallback path and 0 in the `#embed` path.

Either way the network is in the image, and it dominates the binary's size:

```sh
ls -l src/stockfish src/*.nnue
```

**The engine resolves `EvalFile` relative to the working directory.** Running from anywhere but
`src/` finds no external net and produces an unrelated but entirely plausible number.

## The gates

| gate | what it proves here | owned by |
|---|---|---|
| `tests/fuzz.py --harness net` | a corrupt network is refused rather than loaded and reported as an opinion | [tooling-ci.md](tooling-ci.md) |
