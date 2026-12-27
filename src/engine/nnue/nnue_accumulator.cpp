/*
  Stockfish, a UCI chess playing engine derived from Glaurung 2.1
  Copyright (C) 2004-2026 The Stockfish developers (see AUTHORS file)

  Stockfish is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Stockfish is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "nnue_accumulator.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <new>
#include <type_traits>  // IWYU pragma: keep

// One per tier, because the dirty-piece comparison has a branch per tier and
// each reaches for a different intrinsic family.
#if defined(USE_AVX2)
    #include <immintrin.h>
#elif defined(USE_SSE2)
    #include <emmintrin.h>
#endif

#include "../bitboard.h"
#include "../position.h"
#include "../types.h"
#include "nnue_architecture.h"
#include "nnue_common.h"
#include "../compiler.h"
#include "nnue_feature_transformer.h"  // IWYU pragma: keep
#include "simd.h"
#include "../basetypes.h"
// Kept: sf_always_inline, which expands to the `inline` KEYWORD and an
// ATTRIBUTE, neither of which leaves an AST node for IWYU to attribute a use
// to. It asks for this header on a tier where the SIMD branches are compiled
// and asks to drop it on one where they are not, and the second answer is the
// wrong one -- load_tile carries the macro whatever the tier. Same
// reason engine/attacks.h keeps compiler.h.

namespace Stockfish::Eval::NNUE {

using namespace SIMD;

namespace {

template<bool Forward>
void update_accumulator_incremental(Color                     perspective,
                                    const FeatureTransformer& featureTransformer,
                                    const Square              ksq,
                                    int                       psqBlock,
                                    AccumulatorState&         target_state,
                                    const AccumulatorState&   computed);

void update_accumulator_incremental_both(const FeatureTransformer& featureTransformer,
                                         Square                    white_ksq,
                                         Square                    black_ksq,
                                         int                       whiteBlock,
                                         int                       blackBlock,
                                         AccumulatorState&         target_state,
                                         const AccumulatorState&   computed);

void update_accumulator_refresh_cache(Color                     perspective,
                                      const FeatureTransformer& featureTransformer,
                                      const Position&           pos,
                                      AccumulatorState&         accumulatorState,
                                      AccumulatorCaches&        cache);

#ifndef NDEBUG
bool accumulator_law_holds(const Position&           pos,
                           const FeatureTransformer& featureTransformer,
                           const AccumulatorState&   state,
                           const AccumulatorCaches&  cache);
#endif
}

const AccumulatorState& AccumulatorStack::latest() const noexcept { return accumulators[size - 1]; }

AccumulatorState& AccumulatorStack::mut_latest() noexcept { return accumulators[size - 1]; }

void AccumulatorStack::reset() noexcept {
    accumulators[0].dirtyPiece = {};
    new (&accumulators[0].dirtyThreats) DirtyThreats;
    new (&accumulators[0].dirtyPawnPairs) DirtyPawnPairs;
    accumulators[0].computed.fill(false);
    size = 1;
}

Dirties& AccumulatorStack::push(const Position& pos) noexcept {
    assert(size < MaxSize);
    auto& st = accumulators[size];
    st.computed.fill(false);
    st.blockBefore = PSQFeatureSet::block_state(pos);
    new (&st.dirtyThreats) DirtyThreats;
    new (&st.dirtyPawnPairs) DirtyPawnPairs;
    size++;
    return st;
}

void AccumulatorStack::pop() noexcept {
    assert(size > 1);
    size--;
}

void AccumulatorStack::evaluate(const Position&           pos,
                                const FeatureTransformer& featureTransformer,
                                // Silence spurious warning on GCC 10
                                [[maybe_unused]] AccumulatorCaches& cache) noexcept {
    const usize last_white = find_last_usable_accumulator(WHITE, pos);
    const usize last_black = find_last_usable_accumulator(BLACK, pos);

    if (accumulators[last_white].computed[WHITE] && accumulators[last_black].computed[BLACK])
        forward_update_incremental_both(pos, featureTransformer, last_white, last_black);
    else
    {
        evaluate_side(WHITE, pos, featureTransformer, cache, last_white);
        evaluate_side(BLACK, pos, featureTransformer, cache, last_black);
    }

    // The `#ifndef` is not redundant beside the `assert`. Without it the shipping
    // translation unit carries a null statement where the assert expands to nothing;
    // with it, `-E -P` under `-DNDEBUG` is byte-identical to a file without the law,
    // so its cost needs no measurement. docs/performance.md step 5.
#ifndef NDEBUG
    assert(accumulator_law_holds(pos, featureTransformer, latest(), cache));
#endif
}

void AccumulatorStack::evaluate_side(Color                     perspective,
                                     const Position&           pos,
                                     const FeatureTransformer& featureTransformer,
                                     AccumulatorCaches&        cache,
                                     usize                     last_usable_accum) noexcept {

    if (accumulators[last_usable_accum].computed[perspective]
        || try_hybrid_update(perspective, pos, featureTransformer, cache, last_usable_accum))
        forward_update_incremental(perspective, pos, featureTransformer, last_usable_accum);

    else
    {
        update_accumulator_refresh_cache(perspective, featureTransformer, pos, mut_latest(), cache);
        backward_update_incremental(perspective, pos, featureTransformer, last_usable_accum);
    }
}

// Find the earliest usable accumulator, this can either be a computed accumulator or the accumulator
// state just after a change that requires full refresh.
usize AccumulatorStack::find_last_usable_accumulator(Color           perspective,
                                                     const Position& pos) const noexcept {
    return find_last_usable_accumulator(perspective, PSQFeatureSet::block(pos, perspective),
                                        size - 1);
}

usize AccumulatorStack::find_last_usable_accumulator(Color perspective,
                                                     int   psqBlock,
                                                     usize idx) const noexcept {

    // All traversed states must use the same block.
    for (usize curr_idx = idx; curr_idx > 0; curr_idx--)
    {
        if (accumulators[curr_idx].computed[perspective])
            return curr_idx;

        const auto& dirtyPiece = accumulators[curr_idx].dirtyPiece;
        const int   before     = accumulators[curr_idx].blockBefore[perspective];

        // Threat feature set refreshes require a king move across the center, i.e.,
        // a subset of halfka refreshes
        if (PSQFeatureSet::requires_refresh(dirtyPiece, perspective, before, psqBlock))
            return curr_idx;
    }

    return 0;
}

void AccumulatorStack::forward_update_incremental(Color                     perspective,
                                                  const Position&           pos,
                                                  const FeatureTransformer& featureTransformer,
                                                  const usize               begin) noexcept {

    forward_update_incremental(perspective, pos.square<KING>(perspective),
                               PSQFeatureSet::block(pos, perspective), featureTransformer, begin,
                               size);

    assert(latest().computed[perspective]);
}

void AccumulatorStack::forward_update_incremental(Color                     perspective,
                                                  Square                    ksq,
                                                  int                       psqBlock,
                                                  const FeatureTransformer& featureTransformer,
                                                  const usize               begin,
                                                  const usize               end) noexcept {

    assert(begin < accumulators.size());
    assert(end <= size);
    assert(accumulators[begin].computed[perspective]);

    for (usize next = begin + 1; next < end; next++)
        update_accumulator_incremental<true>(perspective, featureTransformer, ksq, psqBlock,
                                             accumulators[next], accumulators[next - 1]);
}

void AccumulatorStack::backward_update_incremental(Color                     perspective,
                                                   const Position&           pos,
                                                   const FeatureTransformer& featureTransformer,
                                                   const usize               end) noexcept {

    assert(end < accumulators.size());
    assert(end < size);
    assert(latest().computed[perspective]);

    const Square ksq      = pos.square<KING>(perspective);
    const int    psqBlock = PSQFeatureSet::block(pos, perspective);

    for (i64 next = i64(size) - 2; next >= i64(end); next--)
        update_accumulator_incremental<false>(perspective, featureTransformer, ksq, psqBlock,
                                              accumulators[next], accumulators[next + 1]);

    assert(accumulators[end].computed[perspective]);
}

void AccumulatorStack::forward_update_incremental_both(const Position&           pos,
                                                       const FeatureTransformer& featureTransformer,
                                                       usize                     white_begin,
                                                       usize black_begin) noexcept {

    assert(white_begin < size);
    assert(black_begin < size);
    assert(accumulators[white_begin].computed[WHITE]);
    assert(accumulators[black_begin].computed[BLACK]);

    const Square white_ksq    = pos.square<KING>(WHITE);
    const Square black_ksq    = pos.square<KING>(BLACK);
    const int    whiteBlock   = PSQFeatureSet::block(pos, WHITE);
    const int    blackBlock   = PSQFeatureSet::block(pos, BLACK);
    const usize  shared_begin = std::max(white_begin, black_begin);

    // Catch up the lagging perspective, then traverse the common suffix once.
    for (usize next = white_begin + 1; next <= shared_begin; ++next)
        update_accumulator_incremental<true>(WHITE, featureTransformer, white_ksq, whiteBlock,
                                             accumulators[next], accumulators[next - 1]);
    for (usize next = black_begin + 1; next <= shared_begin; ++next)
        update_accumulator_incremental<true>(BLACK, featureTransformer, black_ksq, blackBlock,
                                             accumulators[next], accumulators[next - 1]);

    for (usize next = shared_begin + 1; next < size; ++next)
        update_accumulator_incremental_both(featureTransformer, white_ksq, black_ksq, whiteBlock,
                                            blackBlock, accumulators[next], accumulators[next - 1]);

    assert(latest().computed[WHITE]);
    assert(latest().computed[BLACK]);
}

namespace {

constexpr IndexType Dimensions = FeatureTransformer::OutputDimensions;

#ifndef NDEBUG

// Check the relation that makes all three accumulator folds legal: the
// accumulator is the bias vector plus one weight row per active feature, summed
// in the free abelian group whose inverse is the sign update_accumulator gives a
// row. The incremental fold, the Finny refresh and the hybrid king move each
// produce that value by a different route, and every other assert in this file
// compares a `computed` flag or the shape of a DirtyPiece -- none compares a
// value.
//
// Nothing else in the tree relates the three. `signature.sh` is a golden node
// count: it says a number moved, not which fold moved it, and a fold that
// diverges only off its fixed position list leaves it green. `perft.sh` counts
// leaves and never evaluates. This assert is live in the `games.yml` lane,
// which plays a `debug=yes` build and greps for an assertion.
//
// Check ONE coordinate. A coordinate projection is itself a group homomorphism,
// so the law survives it at 1/Dimensions of the price, and a wrong, missing or
// extra ROW is wrong in essentially every one of its Dimensions entries -- so
// one coordinate catches it on the first checked call that sees it. The
// coordinate advances per checked call, so a search still sweeps the whole
// vector.
//
// Sum in unsigned words. Every vec_add_16 in simd.h is a WRAPPING add and none
// saturates, and addition modulo 2^16 is associative and commutative -- which
// is what lets this sum run in an order the engine's fold never uses.

// Check one call in LawStride, which is COPRIME to Dimensions so the checked
// calls still sweep every coordinate instead of settling on Dimensions/17 of
// them. Unstrided the law costs +21.3% of the search's instructions in the
// `debug=yes` lane, measured under callgrind at depth 6 against depth 4 to
// subtract startup; strided it costs +1.14%. Missing a violation for up to
// seventeen nodes costs nothing: an accumulator error persists in the stack and
// every later update carries it, so the check that catches it need not be the
// call that made it.
constexpr u32 LawStride = 17;
static_assert(Dimensions % LawStride != 0, "the stride must not divide Dimensions");

// Keep the counter thread-local. The sanitizer lane builds `debug=yes`, so
// ThreadSanitizer watches this counter while the asserts are live, and a shared
// one is a data race whether or not the value it carries matters.
thread_local u32 lawCounter = 0;

// The i8 rows are not stored in accumulator order. The accumulator, like the
// biases, carries PackusEpi16Order in blocks of 8 lanes. Without
// USE_PAIRED_WIDENING_ADD, FeatureTransformer::permute_weights moves the rows
// the same way, so lane j reads byte j. With it the rows stay in file order,
// because the unpack in apply_feature_pair is the inverse of the packus step:
// lane j reads the byte PackusEpi16Order names for its block.
i8 law_weight(const i8* row, IndexType j) {
    #if defined(USE_PAIRED_WIDENING_ADD)
    constexpr auto&     Order = FeatureTransformer::PackusEpi16Order;
    constexpr IndexType Chunk = 8 * IndexType(Order.size());
    const IndexType     block = (j % Chunk) / 8;
    return row[j - j % Chunk + 8 * IndexType(Order[block]) + j % 8];
    #else
    return row[j];
    #endif
}

// Sum the bias and the psq row of every occupied square at coordinate j.
// `pieces` is indexed by the squares of `occupied`, so the caller chooses
// whether that is the position or the snapshot a cache entry holds. The weight
// is an i8 and widens by sign extension, which is what every tier's fold does.
u16 law_psq_sum(const FeatureTransformer&           featureTransformer,
                const std::array<Piece, SQUARE_NB>& pieces,
                Bitboard                            occupied,
                Color                               perspective,
                Square                              ksq,
                int                                 psqBlock,
                IndexType                           j) {

    u16        acc        = u16(featureTransformer.biases[j]);
    const auto psqWeights = featureTransformer.psq_weights(psqBlock);

    while (occupied)
    {
        const Square    sq  = pop_lsb(occupied);
        const IndexType row = PSQFeatureSet::make_index(perspective, sq, pieces[sq], ksq);

        acc = u16(acc + u16(law_weight(&psqWeights[row * Dimensions], j)));
    }

    return acc;
}

// Check two laws per perspective:
//   1  accumulation[p][j] == bias[j] + the active psq, threat and pp rows at j
//   2  the Finny entry for the king square and the psq block
//      is that same sum over its own
//      `pieces` snapshot with no threat rows, and `pieceBB` is that snapshot's
//      occupancy. Two writers maintain that invariant by hand, and a stale
//      `pieces` or `pieceBB` corrupts every later refresh through the entry.
bool accumulator_law_holds(const Position&           pos,
                           const FeatureTransformer& featureTransformer,
                           const AccumulatorState&   state,
                           const AccumulatorCaches&  cache) {

    const u32 n = lawCounter++;
    if (n % LawStride != 0)
        return true;

    const IndexType j = IndexType(n % Dimensions);

    for (Color perspective : {WHITE, BLACK})
    {
        if (!state.computed[perspective])
            return false;

        const Square ksq      = pos.square<KING>(perspective);
        const int    psqBlock = PSQFeatureSet::block(pos, perspective);

        u16 acc = law_psq_sum(featureTransformer, pos.piece_array(), pos.pieces(), perspective, ksq,
                              psqBlock, j);

        const auto* thrWeights = featureTransformer.threatAndPpWeights.data();
        RowLists    lists;
        ThreatFeatureSet::list_active_rows(perspective, pos, thrWeights, lists);
        PairFeatureSet::list_active_rows(perspective, pos, thrWeights, lists);

        for (const i8** row = lists.removed; row != lists.added; ++row)
            acc = u16(acc + u16(law_weight(*row, j)));

        if (u16(state.accumulation[perspective][j]) != acc)
            return false;

        const auto& entry = cache[psqBlock][ksq][perspective];

        Bitboard entryOccupied = 0;
        for (Square sq = SQ_A1; sq <= SQ_H8; ++sq)
            if (entry.pieces[sq] != NO_PIECE)
                entryOccupied |= square_bb(sq);

        if (entryOccupied != entry.pieceBB)
            return false;

        const u16 entryAcc = law_psq_sum(featureTransformer, entry.pieces, entry.pieceBB,
                                         perspective, ksq, psqBlock, j);

        if (u16(entry.accumulation[j]) != entryAcc)
            return false;
    }

    return true;
}

#endif

#ifdef USE_RVV

struct Tiling {
    static constexpr int NumRegs = 1;
};

using Tile = vint16m8_t;

sf_always_inline Tile load_tile(IndexType j, const i16* data) {
    usize vl = __riscv_vsetvl_e16m8(Dimensions - j);
    return __riscv_vle16_v_i16m8(data + j, vl);
}

sf_always_inline void store_tile(IndexType j, i16* dest, Tile acc) {
    usize vl = __riscv_vsetvl_e16m8(Dimensions - j);
    __riscv_vse16_v_i16m8(dest + j, acc, vl);
}

sf_always_inline void increment_index(IndexType& j) { j += __riscv_vsetvl_e16m8(Dimensions - j); }

template<int sign>
sf_always_inline Tile apply_feature_single(IndexType j, Tile acc, const i8* data) {
    static_assert(sign == +1 || sign == -1);
    usize     vl         = __riscv_vsetvl_e16m8(Dimensions - j);
    vint8m4_t weight_vec = __riscv_vle8_v_i8m4(data, vl);
    if constexpr (sign == +1)
        acc = __riscv_vwadd_wv_i16m8(acc, weight_vec, vl);
    else
        acc = __riscv_vwsub_wv_i16m8(acc, weight_vec, vl);
    return acc;
}

#else  // VECTOR or non VECTOR

    #ifdef VECTOR

using Tiling = SIMDTiling<Dimensions, Dimensions>;

    #else

// Group adjacent weights so the compiler can vectorize across accumulator lanes.
struct Tiling {
    static constexpr int NumRegs    = Is64Bit ? 32 : 16;
    static constexpr int TileHeight = NumRegs;
    static_assert(Dimensions % TileHeight == 0);
};

using vec_t    = i16;
using vec_i8_t = i8;

        #define vec_add_16(a, b) ((a) + (b))
        #define vec_sub_16(a, b) ((a) - (b))
        #define vec_convert_8_16(a) (i16(a))

    #endif

struct Tile {
    #if defined(__GNUC__) && defined(USE_SSE2)
    // Hold the registers in the 16-bit lane type the additions use. With vec_t, GCC sees two
    // values per register and carries both through the loops, using extra moves and spills.
    typedef u16 Lanes __attribute__((vector_size(sizeof(vec_t))));

    struct Ref {
        Lanes& lanes;
        operator vec_t() const { return vec_t(lanes); }
        void operator=(vec_t v) { lanes = Lanes(v); }
    };

    Lanes inner[Tiling::NumRegs];
    Ref   operator[](int i) { return {inner[i]}; }
    #else
    vec_t inner[Tiling::NumRegs];
    auto& operator[](int i) { return inner[i]; }
    #endif
};

sf_always_inline Tile load_tile(IndexType j, const i16* data) {
    Tile  acc;
    auto* column = reinterpret_cast<const vec_t*>(&data[j]);
    UNROLLED_FOR (IndexType k = 0; k < Tiling::NumRegs; ++k)
        acc[k] = column[k];
    return acc;
}

sf_always_inline void store_tile(IndexType j, i16* dest, Tile acc) {
    auto* column = reinterpret_cast<vec_t*>(&dest[j]);
    UNROLLED_FOR (IndexType k = 0; k < Tiling::NumRegs; ++k)
        column[k] = acc[k];
}

sf_always_inline void increment_index(IndexType& j) { j += Tiling::TileHeight; }

// The tile loops below walk all changed weight rows together, one tile at a time,
// and the hardware prefetcher doesn't keep up with that many rows. Prefetch the
// next tile of a row while its current tile is being added. On a row's last tile
// this hits the next row, which is harmless since prefetches never fault. Rows of
// only two tiles (AVX-512) get no lead time from this and are faster without it,
// and so are AMD Zen 1/2, which only get builds without pext.
    #if defined(USE_PEXT)
sf_always_inline void prefetch_next_tile(const i8* data) {
    if constexpr (Dimensions / Tiling::TileHeight > 2)
        for (IndexType k = 0; k < Tiling::TileHeight; k += CacheLineSize)
            prefetch(data + Tiling::TileHeight + k);
}
    #else
[[maybe_unused]] void prefetch_next_tile(const i8*) {}
    #endif

template<int sign>
sf_always_inline Tile apply_feature_single([[maybe_unused]] IndexType j, Tile acc, const i8* data) {
    static_assert(sign == +1 || sign == -1);
    [[maybe_unused]] auto* column = reinterpret_cast<const vec_i8_t*>(data);
    #ifdef USE_NEON
    UNROLLED_FOR (IndexType k = 0; k < Tiling::NumRegs; k += 2)
    {
        if constexpr (sign == +1)
        {
            acc[k]     = vaddw_s8(acc[k], vget_low_s8(column[k / 2]));
            acc[k + 1] = vaddw_high_s8(acc[k + 1], column[k / 2]);
        }
        else
        {
            acc[k]     = vsubw_s8(acc[k], vget_low_s8(column[k / 2]));
            acc[k + 1] = vsubw_high_s8(acc[k + 1], column[k / 2]);
        }
    }
    #elif defined(USE_LSX) && !defined(USE_LASX)
    UNROLLED_FOR (IndexType k = 0; k < Tiling::NumRegs; k += 2)
    {
        if constexpr (sign == +1)
        {
            const __m128i weight = __lsx_vld(reinterpret_cast<const void*>(&column[k]), 0);
            acc[k]               = vec_add_16(acc[k], __lsx_vsllwil_h_b(weight, 0));
            acc[k + 1]           = vec_add_16(acc[k + 1], __lsx_vexth_h_b(weight));
        }
        else
        {
            const __m128i weight = __lsx_vld(reinterpret_cast<const void*>(&column[k]), 0);
            acc[k]               = vec_sub_16(acc[k], __lsx_vsllwil_h_b(weight, 0));
            acc[k + 1]           = vec_sub_16(acc[k + 1], __lsx_vexth_h_b(weight));
        }
    }
    #elif defined(USE_PAIRED_WIDENING_ADD) \
      || (defined(USE_SSE2) && !defined(__wasm__) && !defined(__VSX__))
    static_assert(Tiling::NumRegs % 2 == 0);
    prefetch_next_tile(data);
    const vec_t zero = vec_zero();
    UNROLLED_FOR (IndexType k = 0; k < Tiling::NumRegs; k += 2)
    {
        const vec_t weight = vec_load(reinterpret_cast<const vec_t*>(data) + k / 2);
        #if defined(USE_PAIRED_WIDENING_ADD)
        const vec_t lo = vec_srai_16(vec_unpacklo_8(zero, weight), 8);
        const vec_t hi = vec_srai_16(vec_unpackhi_8(zero, weight), 8);
        #else
        // Plain SSE2: one compare gives the sign bytes for both halves
        const vec_t signs = _mm_cmpgt_epi8(zero, weight);
        const vec_t lo    = vec_unpacklo_8(weight, signs);
        const vec_t hi    = vec_unpackhi_8(weight, signs);
        #endif
        if constexpr (sign == +1)
        {
            acc[k]     = vec_add_16(acc[k], lo);
            acc[k + 1] = vec_add_16(acc[k + 1], hi);
        }
        else
        {
            acc[k]     = vec_sub_16(acc[k], lo);
            acc[k + 1] = vec_sub_16(acc[k + 1], hi);
        }
    }
    #else
    UNROLLED_FOR (IndexType k = 0; k < Tiling::NumRegs; ++k)
        if constexpr (sign == +1)
            acc[k] = vec_add_16(acc[k], vec_convert_8_16(column[k]));
        else
            acc[k] = vec_sub_16(acc[k], vec_convert_8_16(column[k]));
    #endif
    return acc;
}

    #if defined(USE_PAIRED_WIDENING_ADD)

template<int sign>
sf_always_inline Tile apply_feature_pair(Tile acc, const i8* data0, const i8* data1) {
    static_assert(sign == +1 || sign == -1);
    static_assert(Tiling::NumRegs % 2 == 0);
    prefetch_next_tile(data0);
    prefetch_next_tile(data1);
    const vec_t ones = vec_set_8(1);
    UNROLLED_FOR (IndexType k = 0; k < Tiling::NumRegs; k += 2)
    {
        const vec_t w0 = vec_load(reinterpret_cast<const vec_t*>(data0) + k / 2);
        const vec_t w1 = vec_load(reinterpret_cast<const vec_t*>(data1) + k / 2);
        const vec_t lo = vec_maddubs_16(ones, vec_unpacklo_8(w0, w1));
        const vec_t hi = vec_maddubs_16(ones, vec_unpackhi_8(w0, w1));
        if constexpr (sign == +1)
        {
            acc[k]     = vec_add_16(acc[k], lo);
            acc[k + 1] = vec_add_16(acc[k + 1], hi);
        }
        else
        {
            acc[k]     = vec_sub_16(acc[k], lo);
            acc[k + 1] = vec_sub_16(acc[k + 1], hi);
        }
    }
    return acc;
}

// acc += add - sub in one maddubs per half. Bias both rows to u8 so maddubs' unsigned
// operand is valid; the bias cancels and |add - sub| <= 255 can't saturate.
sf_always_inline Tile apply_feature_diff(Tile acc, const i8* add, const i8* sub) {
    static_assert(Tiling::NumRegs % 2 == 0);
    prefetch_next_tile(add);
    prefetch_next_tile(sub);
    const vec_t bias  = vec_set_8(-128);
    const vec_t signs = vec_set_16(-255);  // i8 pairs (+1, -1)
        #if defined(__clang__)
            #pragma clang loop unroll(full)
        #elif defined(__GNUC__)
            #pragma GCC unroll(Tiling::NumRegs / 2)
        #endif
    for (IndexType k = 0; k < Tiling::NumRegs; k += 2)
    {
        const vec_t ua = vec_xor(vec_load(reinterpret_cast<const vec_t*>(add) + k / 2), bias);
        const vec_t us = vec_xor(vec_load(reinterpret_cast<const vec_t*>(sub) + k / 2), bias);
        acc[k]         = vec_add_16(acc[k], vec_maddubs_16(vec_unpacklo_8(ua, us), signs));
        acc[k + 1]     = vec_add_16(acc[k + 1], vec_maddubs_16(vec_unpackhi_8(ua, us), signs));
    }
    return acc;
}

    #endif

#endif

constexpr int MaxRows = RowLists::MaxRows;

static_assert(MaxRows
              == PSQFeatureSet::MaxActiveDimensions + ThreatFeatureSet::MaxActiveDimensions);
static_assert(RowLists::RowSize == Dimensions);

// All changes of accumulators go through this one function: its code is large, and there is
// nothing to gain from copies for the different kinds of updates, which would push each other and
// the rest of the search out of the instruction cache.
sf_never_inline void update_accumulator(const i16* from, i16* to, const RowLists& lists) {
    // First the rows to subtract, then those to add
    const i8* const* const removed = lists.removed;
    const i8* const* const added   = &lists.rows[MaxRows];
    const i8* const* const end     = lists.added;

#if defined(USE_PAIRED_WIDENING_ADD)
    // The odd row to subtract makes a pair with the first one to add
    const usize            oddRemoved   = usize(added - removed) % 2;
    const bool             mixed        = oddRemoved != 0 && added != end;
    const i8* const* const removedPairs = added - oddRemoved;
    const i8* const* const addedPairs   = end - usize(end - added - mixed) % 2;
#endif

    // AVX-512 has only two tiles. Unrolled, their offsets are constants, for which GCC otherwise
    // needs five registers and the stack.
#if defined(USE_AVX512) && defined(__GNUC__) && !defined(__clang__)
    #pragma GCC unroll 2
#endif
    for (IndexType j = 0; j < Dimensions; increment_index(j))
    {
        Tile             acc = load_tile(j, from);
        const i8* const* row = removed;

#if defined(USE_PAIRED_WIDENING_ADD)
        ROLLED_FOR (; row != removedPairs; row += 2)
            acc = apply_feature_pair<-1>(acc, row[0] + j, row[1] + j);

        if (mixed)
        {
            acc = apply_feature_diff(acc, row[1] + j, row[0] + j);
            row += 2;
        }
        else if (row != added)
            acc = apply_feature_single<-1>(j, acc, *row++ + j);

        ROLLED_FOR (; row != addedPairs; row += 2)
            acc = apply_feature_pair<+1>(acc, row[0] + j, row[1] + j);

        if (row != end)
            acc = apply_feature_single<+1>(j, acc, *row + j);
#else
        for (; row != added; ++row)
            acc = apply_feature_single<-1>(j, acc, *row + j);
        for (; row != end; ++row)
            acc = apply_feature_single<+1>(j, acc, *row + j);
#endif

        store_tile(j, to, acc);
    }
}

// acc += added - removed
void exchange_psq(i16* acc, const i16* removed, const i16* added) {
    for (IndexType j = 0; j < Dimensions; ++j)
        acc[j] = i16(acc[j] + added[j] - removed[j]);
}

template<bool Forward>
void update_accumulator_incremental(Color                     perspective,
                                    const FeatureTransformer& featureTransformer,
                                    const Square              ksq,
                                    int                       psqBlock,
                                    AccumulatorState&         target_state,
                                    const AccumulatorState&   computed) {

    assert(computed.computed[perspective]);
    assert(!target_state.computed[perspective]);

    const Dirties& dirties    = Forward ? target_state : computed;
    const auto*    psqWeights = featureTransformer.psq_weights(psqBlock);
    const auto*    thrWeights = featureTransformer.threatAndPpWeights.data();

    RowLists lists;
    PSQFeatureSet::list_changed_rows(perspective, ksq, dirties.dirtyPiece, psqWeights, lists,
                                     !Forward);
    ThreatFeatureSet::list_changed_rows(perspective, ksq, dirties.dirtyThreats, thrWeights, lists,
                                        !Forward);
    PairFeatureSet::list_changed_rows(perspective, ksq, dirties.dirtyPawnPairs, thrWeights, lists,
                                      !Forward);

    update_accumulator(computed.accumulation[perspective].data(),
                       target_state.accumulation[perspective].data(), lists);

    target_state.computed[perspective] = true;
}

void update_accumulator_incremental_both(const FeatureTransformer& featureTransformer,
                                         Square                    white_ksq,
                                         Square                    black_ksq,
                                         int                       whiteBlock,
                                         int                       blackBlock,
                                         AccumulatorState&         target_state,
                                         const AccumulatorState&   computed) {

    assert(computed.computed[WHITE]);
    assert(computed.computed[BLACK]);
    assert(!target_state.computed[WHITE]);
    assert(!target_state.computed[BLACK]);

    const auto* thrWeights = featureTransformer.threatAndPpWeights.data();
    RowLists    white, black;

    PSQFeatureSet::list_changed_rows(WHITE, white_ksq, target_state.dirtyPiece,
                                     featureTransformer.psq_weights(whiteBlock), white, false);
    PSQFeatureSet::list_changed_rows(BLACK, black_ksq, target_state.dirtyPiece,
                                     featureTransformer.psq_weights(blackBlock), black, false);
    ThreatFeatureSet::list_changed_rows_both(white_ksq, black_ksq, target_state.dirtyThreats,
                                             thrWeights, white, black);
    PairFeatureSet::list_changed_rows_both(white_ksq, black_ksq, target_state.dirtyPawnPairs,
                                           thrWeights, white, black);

    update_accumulator(computed.accumulation[WHITE].data(), target_state.accumulation[WHITE].data(),
                       white);
    update_accumulator(computed.accumulation[BLACK].data(), target_state.accumulation[BLACK].data(),
                       black);

    target_state.computed[WHITE] = true;
    target_state.computed[BLACK] = true;
}

Bitboard get_changed_pieces(const std::array<Piece, SQUARE_NB>& oldPieces,
                            const std::array<Piece, SQUARE_NB>& newPieces) {
#if defined(USE_AVX2)
    static_assert(sizeof(Piece) == 1);
    Bitboard sameBB = 0;

    for (int i = 0; i < 64; i += 32)
    {
        const __m256i old_v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&oldPieces[i]));
        const __m256i new_v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&newPieces[i]));
        const __m256i cmpEqual  = _mm256_cmpeq_epi8(old_v, new_v);
        const u32     equalMask = _mm256_movemask_epi8(cmpEqual);
        sameBB |= static_cast<Bitboard>(equalMask) << i;
    }
    return ~sameBB;
#elif defined(USE_LASX)
    static_assert(sizeof(Piece) == 1);

    Bitboard changed = 0;

    for (int i = 0; i < 64; i += 32)
    {
        const __m256i old_v = __lasx_xvld(reinterpret_cast<const void*>(&oldPieces[i]), 0);
        const __m256i new_v = __lasx_xvld(reinterpret_cast<const void*>(&newPieces[i]), 0);
        const __m256i diff  = __lasx_xvxor_v(old_v, new_v);
        const __m256i mask  = __lasx_xvmsknz_b(diff);
        const auto    lo    = __lasx_xvpickve2gr_d(mask, 0);
        const auto    hi    = __lasx_xvpickve2gr_d(mask, 2);

        changed |= (static_cast<Bitboard>(lo) | (static_cast<Bitboard>(hi) << 16)) << i;
    }

    return changed;
#elif defined(USE_LSX)
    static_assert(sizeof(Piece) == 1);

    Bitboard changed = 0;

    for (int i = 0; i < 64; i += 16)
    {
        const __m128i old_v = __lsx_vld(reinterpret_cast<const void*>(&oldPieces[i]), 0);
        const __m128i new_v = __lsx_vld(reinterpret_cast<const void*>(&newPieces[i]), 0);
        const __m128i diff  = __lsx_vxor_v(old_v, new_v);
        const __m128i mask  = __lsx_vmsknz_b(diff);

        changed |= static_cast<Bitboard>(__lsx_vpickve2gr_d(mask, 0)) << i;
    }

    return changed;
#elif defined(USE_NEON)
    uint8x16x4_t old_v = vld4q_u8(reinterpret_cast<const u8*>(oldPieces.data()));
    uint8x16x4_t new_v = vld4q_u8(reinterpret_cast<const u8*>(newPieces.data()));
    auto         cmp   = [=](const int i) { return vceqq_u8(old_v.val[i], new_v.val[i]); };

    uint8x16_t cmp0_1 = vsriq_n_u8(cmp(1), cmp(0), 1);
    uint8x16_t cmp2_3 = vsriq_n_u8(cmp(3), cmp(2), 1);
    uint8x16_t merged = vsriq_n_u8(cmp2_3, cmp0_1, 2);
    merged            = vsriq_n_u8(merged, merged, 4);
    uint8x8_t sameBB  = vshrn_n_u16(vreinterpretq_u16_u8(merged), 4);

    return ~vget_lane_u64(vreinterpret_u64_u8(sameBB), 0);
#elif defined(USE_SSE2)
    Bitboard sameBB = 0;

    for (int i = 0; i < 64; i += 16)
    {
        const __m128i old_v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&oldPieces[i]));
        const __m128i new_v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&newPieces[i]));
        const __m128i same  = _mm_cmpeq_epi8(old_v, new_v);

        sameBB |= static_cast<Bitboard>(_mm_movemask_epi8(same)) << i;
    }

    return ~sameBB;
#elif defined(USE_RVV)

    #define IMPL(mx, bx) \
        return __riscv_vmv_x_s_u64m1_u64(__riscv_vreinterpret_v_u8m1_u64m1( \
          __riscv_vreinterpret_v_b##bx##_u8m1(__riscv_vmsne_vv_i8m##mx##_b##bx( \
            __riscv_vle8_v_i8m##mx(reinterpret_cast<const i8*>(oldPieces.data()), 64), \
            __riscv_vle8_v_i8m##mx(reinterpret_cast<const i8*>(newPieces.data()), 64), 64))))


    usize vl = __riscv_vsetvlmax_e8m1();
    if (vl >= 64)
        IMPL(1, 8);
    else if (vl == 32)
        IMPL(2, 4);
    else
        IMPL(4, 2);

    #undef IMPL

#else
    Bitboard changed = 0;

    for (Square sq = SQUARE_ZERO; sq < SQUARE_NB; ++sq)
        changed |= static_cast<Bitboard>(oldPieces[sq] != newPieces[sq]) << sq;

    return changed;
#endif
}

// Brings an entry of the cache up to date with a board
void update_cache_entry(AccumulatorCaches::Entry&           entry,
                        Color                               perspective,
                        Square                              ksq,
                        const std::array<Piece, SQUARE_NB>& pieces,
                        Bitboard                            pieceBB,
                        const WeightType*                   weights) {
    const Bitboard changedBB = get_changed_pieces(entry.pieces, pieces);
    if (!changedBB)
        return;

    const Bitboard removedBB = changedBB & entry.pieceBB;
    const Bitboard addedBB   = changedBB & pieceBB;
    RowLists       lists;

#if defined(USE_AVX512ICL)
    PSQFeatureSet::IndexList removed, added;
    PSQFeatureSet::write_indices(entry.pieces, pieces, removedBB, addedBB, perspective, ksq,
                                 removed, added);

    for (const auto index : removed)
        lists.push_changed(weights, index, false);
    for (const auto index : added)
        lists.push_changed(weights, index, true);
#else
    const auto push = [&](Square sq, Piece pc, bool add) {
        const auto index = PSQFeatureSet::make_index(perspective, sq, pc, ksq);
        lists.push_changed(weights, index, add);
    };

    for (Bitboard r = removedBB; r;)
    {
        const Square sq = pop_lsb(r);
        push(sq, entry.pieces[sq], false);
    }

    for (Bitboard a = addedBB; a;)
    {
        const Square sq = pop_lsb(a);
        push(sq, pieces[sq], true);
    }
#endif

    update_accumulator(entry.accumulation.data(), entry.accumulation.data(), lists);

    entry.pieces  = pieces;
    entry.pieceBB = pieceBB;
}

void undo_dirty_piece(const DirtyPiece&             dirtyPiece,
                      std::array<Piece, SQUARE_NB>& pieces,
                      Bitboard&                     pieceBB) {
    if (dirtyPiece.to != SQ_NONE)
    {
        pieces[dirtyPiece.to] = NO_PIECE;
        pieceBB &= ~square_bb(dirtyPiece.to);
    }

    if (dirtyPiece.add_sq != SQ_NONE)
    {
        pieces[dirtyPiece.add_sq] = NO_PIECE;
        pieceBB &= ~square_bb(dirtyPiece.add_sq);
    }

    if (dirtyPiece.remove_sq != SQ_NONE)
    {
        pieces[dirtyPiece.remove_sq] = dirtyPiece.remove_pc;
        pieceBB |= square_bb(dirtyPiece.remove_sq);
    }

    pieces[dirtyPiece.from] = dirtyPiece.pc;
    pieceBB |= square_bb(dirtyPiece.from);
}

// HalfKA data comes from the Finny table entry, while the threats are built
// from the active threat features
void update_accumulator_refresh_cache(Color                     perspective,
                                      const FeatureTransformer& featureTransformer,
                                      const Position&           pos,
                                      AccumulatorState&         accumulator,
                                      AccumulatorCaches&        cache) {

    const int    psqBlock   = PSQFeatureSet::block(pos, perspective);
    const Square ksq        = pos.square<KING>(perspective);
    auto&        entry      = cache[psqBlock][ksq][perspective];
    const auto*  thrWeights = featureTransformer.threatAndPpWeights.data();

    update_cache_entry(entry, perspective, ksq, pos.piece_array(), pos.pieces(),
                       featureTransformer.psq_weights(psqBlock));

    RowLists lists;
    ThreatFeatureSet::list_active_rows(perspective, pos, thrWeights, lists);
    PairFeatureSet::list_active_rows(perspective, pos, thrWeights, lists);
    update_accumulator(entry.accumulation.data(), accumulator.accumulation[perspective].data(),
                       lists);

    accumulator.computed[perspective] = true;
}

}

// Updates accumulator for a king move or a block change, and also updates the
// accumulator cache for the old and new king position and block.
bool AccumulatorStack::try_hybrid_update(Color                     perspective,
                                         const Position&           pos,
                                         const FeatureTransformer& featureTransformer,
                                         AccumulatorCaches&        cache,
                                         usize                     idx) noexcept {

    constexpr int MIN_PC_COUNT_HYBRID = 15;

    if (idx == 0 || pos.count<ALL_PIECES>() < MIN_PC_COUNT_HYBRID)
        return false;

    auto&       target     = accumulators[idx];
    const auto& dirtyPiece = target.dirtyPiece;

    const Square ksq      = pos.square<KING>(perspective);
    const int    psqBlock = PSQFeatureSet::block(pos, perspective);
    const Square oldKsq   = dirtyPiece.pc == make_piece(perspective, KING) ? dirtyPiece.from : ksq;
    const int    oldBlock = target.blockBefore[perspective];

    if (((int(oldKsq) ^ int(ksq)) & FILE_E) || (oldKsq == ksq && oldBlock == psqBlock))
        return false;

    if (!accumulators[idx - 1].computed[perspective])
    {
        const usize begin = find_last_usable_accumulator(perspective, oldBlock, idx - 1);

        if (!accumulators[begin].computed[perspective])
            return false;

        forward_update_incremental(perspective, oldKsq, oldBlock, featureTransformer, begin, idx);
    }

    auto     pieces  = pos.piece_array();
    Bitboard pieceBB = pos.pieces();

    for (usize i = size - 1; i > idx; --i)
        undo_dirty_piece(accumulators[i].dirtyPiece, pieces, pieceBB);

    assert(accumulators[idx - 1].computed[perspective]);
    assert(!target.computed[perspective]);

    auto     previousPieces  = pieces;  // copies 64 bytes!
    Bitboard previousPieceBB = pieceBB;
    undo_dirty_piece(dirtyPiece, previousPieces, previousPieceBB);

    auto& oldEntry = cache[oldBlock][oldKsq][perspective];
    auto& newEntry = cache[psqBlock][ksq][perspective];

    update_cache_entry(oldEntry, perspective, oldKsq, previousPieces, previousPieceBB,
                       featureTransformer.psq_weights(oldBlock));
    update_cache_entry(newEntry, perspective, ksq, pieces, pieceBB,
                       featureTransformer.psq_weights(psqBlock));

    // Changing the threats and pp features of the old accumulator gives all the threats and pp
    // weights that we need
    const auto* thrWeights = featureTransformer.threatAndPpWeights.data();
    auto&       toAcc      = target.accumulation[perspective];

    RowLists lists;
    ThreatFeatureSet::list_changed_rows(perspective, ksq, target.dirtyThreats, thrWeights, lists,
                                        false);
    PairFeatureSet::list_changed_rows(perspective, ksq, target.dirtyPawnPairs, thrWeights, lists,
                                      false);
    update_accumulator(accumulators[idx - 1].accumulation[perspective].data(), toAcc.data(), lists);

    // But it has a whole bunch of psq weights for the wrong king bucket or block, which we need to
    // replace, with the help of the cached psq accumulations of both
    exchange_psq(toAcc.data(), oldEntry.accumulation.data(), newEntry.accumulation.data());

    target.computed[perspective] = true;

    return true;
}

}
