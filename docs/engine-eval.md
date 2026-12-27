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
widened as it is added. One function does it for every kind of update, `update_accumulator` in
`nnue_accumulator.cpp`. The feature sets push the address of each changed row into a `RowLists`:
the rows to subtract grow down from the middle of one array and the rows to add grow up, so the
function reads one run of addresses with the subtracted rows first. A push writes its row before it
knows whether the feature exists and moves the end only if it does, which is why the array is one
entry longer than its two halves.

On x86 with SSSE3 or better the widening is paid once per TWO rows: `apply_feature_pair` interleaves
the bytes of two rows of one sign with an unpack and sums each pair with one `maddubs` against a
vector of ones, which is one shuffle where a sign extension per row was two. An odd row to subtract
makes a pair with the first row to add in `apply_feature_diff`, so at most one row of an update is
widened alone. `simd.h` defines `USE_PAIRED_WIDENING_ADD` where the kernel applies. There the rows
stay in file order: the unpack undoes exactly the block order `packus` needs, so
`FeatureTransformer::permute_weights` moves only the biases, and moves the rows too only where the
kernel does not apply.

Upstream stores the rows with an offset of 128 instead, which lets one `maddubs` take two rows of any
signs. Adding the offset rewrites every weight while the net loads, and that is a sixth more startup
work than this branch does.

**There is one weight set after the transformer per stored layer stack.** `Network` holds
`NetworkArchitecture network[LayerStacks]`, and `Network::layer_stack` picks one in two steps. It
first computes one of `RawLayerStacks` slots from four features of the position: the piece count,
`(pos.count<ALL_PIECES>() - 1) / 4` scaled by four; two bits saying whether the side to move and
its opponent each still have a queen; whether the pawns stand on both board halves, on one, or
nowhere; and whether either side has two or more pieces other than pawns and king. It then maps
that slot through `layerStackIndex`, which the net file fills: a net stores only
`storedLayerStacks` of the slots and names, for every other slot, the stored one it falls back to.
How many a net stores is the file's, not the code's:

```sh
printf 'eval\nquit\n' | ./src/stockfish | grep -c '^|  *[0-9]'
```

A change to the slot formula changes which weight set a position is evaluated by, so it is a
network-format change and not a tuning tweak.

The selected stack's output is the whole raw evaluation; `NetworkArchitecture::propagate` rescales
its last layer itself, so that one unit of the trained output reads as 600.
`FeatureTransformer::transform` writes the activations and returns no term of its own, so nothing
reaches the evaluation except through the bucket's stack. The activations do not depend on the
bucket, which is what lets `Network::trace_evaluate` transform once and propagate the same buffer
through every stored stack.

## The accumulator is the whole design

The first layer is enormous -- 1024 outputs over `FeatureTransformer::InputDimensions` inputs,
more than a hundred thousand --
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
one or the state just after a change that forces a refresh.

Bringing that state forward is not a two-way choice. `AccumulatorStack::evaluate_side` picks between
three, and `AccumulatorStack::evaluate` has a fast path when both perspectives are already computed:

```mermaid
flowchart TD
    E["AccumulatorStack::evaluate"] --> B{"last usable accumulator<br/>computed for BOTH sides?"}
    B -->|yes| FB["forward_update_incremental_both"]
    B -->|no| S["evaluate_side, per perspective"]
    S --> C{"last usable accumulator<br/>computed for this side?"}
    C -->|yes| F["forward_update_incremental<br/>walk forward from it"]
    C -->|no| H{"try_hybrid_update: enough pieces,<br/>king square or block changed, same board half,<br/>a computed state behind it?"}
    H -->|yes| F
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
`(int(oldKsq) ^ int(ksq)) & FILE_E` -- bit 2 of the square index, the file bit separating a-d from
e-h, compared between the king square the previous state was computed under and the king square
now. The one `OrientTBL` in `nnue_common.h`, which all three feature sets index through, is keyed
on that bit, so a king crossing it flips the orientation of every threat and pawn-pair index too,
and the threat deltas the hybrid path carries forward from the previous ply would be in the wrong
orientation. Inside one half those deltas stay valid, so the path is available.

**What the hybrid path actually does** (`AccumulatorStack::try_hybrid_update`) is fill the state
the walk-back stopped at from the one before it -- the **previous ply**, not two back -- by adding
that ply's accumulation to the refresh-cache entry for the new king square and block, subtracting
the entry for the old king square and block, and applying that ply's threat and pawn-pair deltas.
Both cache entries are brought up to date on the way through, against the board as it stood at
each of the two plies, and `forward_update_incremental` then carries the result to the latest
ply. It covers a king move, castling included, and a change of block without one -- a capture of
the opponent's queen or last heavy piece changes the block every piece-square weight row is
chosen by. It declines, and the refresh runs instead, when:

- the state is the stack's first, or `pos.count<ALL_PIECES>()` is below `MIN_PC_COUNT_HYBRID`, a
  function-local `constexpr` in `try_hybrid_update` -- below that piece count a plain refresh is
  cheap enough that the extra bookkeeping does not pay, which makes this an opening and middlegame
  optimisation;
- the king crossed the half boundary above, or neither the king square nor the block changed;
- the previous ply is not computed and no computed state lies behind it under the old block --
  where one does, the path first walks forward to the previous ply from it.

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

`src/engine/nnue/simd.h` carries the vector kernels, with an arm per ISA family and a scalar
fallback. RVV has no arm there: its kernels are written out under `USE_RVV` in the files that use
them.

```sh
grep -n '^#ifdef USE_\|^#elif USE_\|^#else' src/engine/nnue/simd.h
```

**Which arm compiles changes the instruction sequence but must not change the result**: every
architecture in the compile matrix has to reproduce the same bench signature, and that is what
catches a saturation or narrowing that behaves differently at one vector width.

`permute_weights()` ties a kernel to the in-memory layout, not to the file. The file holds the
weights in the network's own order, and `FeatureTransformer::read_parameters` permutes them into the
order `packus` reads -- the biases always, the rows only without the widening unpack, which reads
them in file order. Nothing writes them back: `export_net` writes the bytes
of the embedded file, not the resident transformer.

## `evaluate.cpp` -- from network output to a search value

`Network::evaluate` returns the selected stack's output, and `Eval::evaluate` passes that raw value
to `scale_evaluation`, which adjusts it in three steps. Read the current arithmetic from the
function rather than from here, because every constant in it is tuned and moves with the next
SPSA patch:

```sh
sed -n '/^static Value scale_evaluation/,/^}/p' src/engine/evaluate.cpp
```

What survives tuning is the shape, and each step is doing something specific:

- **The material scale** multiplies the network's value by a factor that grows with the material
  on the board, both sides' pawns and pieces alike.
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
| 8-11 | description length | spent on the stream, never on an allocation |
| 12.. | description, which nothing reads | skipped |
| then | `LayerStackTableHash`, then `RawLayerStacks` | `read_parameters`, each against the build's own |
| then | stored stack count | `read_parameters`: at least 1, at most `LayerStacks` |
| then | `RawLayerStacks` fallback entries, `u16` each | `read_parameters`: each below `RawLayerStacks` and naming a slot that falls back to itself, and those slots counting exactly the stored stacks |
| then | `FeatureTransformer` section | its own hash word |
| then | `NetworkArchitecture` x the stored stack count | one hash word each |

The description length is a `u32` straight out of the file, so `read_header` spends it on
`stream.ignore`, which allocates nothing and stops where the bytes do. A header that promises more
than the file holds leaves `eofbit` set and is refused. **A declared length is not evidence; a
delivered byte is.** The obvious `tellg`/`seekg` form would also have refused the shipped network,
whose `MemoryBuffer` implements no seeking.

`read_parameters` ends on `stream.peek() == eof`, so trailing bytes are a refusal too.

**A failed read has already overwritten the live network.** Sections are read straight into the
resident object, so a file with a good `FeatureTransformer` and a bad later section leaves the net
half one file and half the other. `load_external` and `load_internal` answer that by clearing
`evalFile.current` on failure: the engine then either reloads on the next selection or refuses to
search, and both are states this seam already knows how to be in.

### Every array is plain little-endian

`FeatureTransformer::read_parameters` reads its four arrays with `read_little_endian` and nothing
else: no compression, no magic string, no byte count. The transformer's weight rows are `i8`, so
there is nothing a variable-length encoding would shorten.

Both affine layers read a whole weight block into a buffer with the bulk overload and then place each
weight through `get_weight_index`:

```sh
grep -n 'read_little_endian<WeightType>' \
  src/engine/nnue/layers/affine_transform.h \
  src/engine/nnue/layers/affine_transform_sparse_input.h
```

One `stream.read` serves the block on a little-endian host. A big-endian one, and every scalar field
of the header, goes through the single-value overload, and two properties of that one are deliberate.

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

The default network name lives in `evaluate.h` as `EvalFileDefaultName`, the Makefile reads it
out of that header with `sed`, and `scripts/net.sh` fetches and verifies it. `EvalFile` can point
at another at runtime, through the option's `OnChange` in `src/shell/engine.cpp`.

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

**A non-default `EvalFile` resolves against the working directory first**, then the binary's own
directory, then `DEFAULT_NNUE_DIRECTORY`; the default name loads the embedded net and opens no
file. A non-default name found nowhere is not replaced by the default: `Network::verify` prints
its `ERROR:` lines and ends the process at the next `go`, `eval` or `bench`.

## The gates

| gate | what it proves here | owned by |
|---|---|---|
| `tests/fuzz.py --harness net` | a corrupt network is refused rather than loaded and reported as an opinion | [tooling-ci.md](tooling-ci.md) |
