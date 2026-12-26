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

#include "movepick.h"

#include <algorithm>  // IWYU pragma: keep
#include <array>
#include <cassert>
#include <cstring>  // IWYU pragma: keep
// Kept: std::numeric_limits, used by MoveSorter below -- the branch compiled
// when the vector paths are. IWYU asks to drop it at every ARCH that takes
// the scalar path, and dropping it stops the tree building at the ones that
// do not.
#include <limits>  // IWYU pragma: keep
#include <type_traits>
#include <utility>

// bitboard.h is reached only from the AVX-512 sorter below, which calls lsb() on
// the vpcmpd hit mask. Below that tier nothing here needs it and IWYU says so at
// two of the three tiers the lane runs -- deleting it breaks the third.
#include "bitboard.h"  // IWYU pragma: keep
#include "compiler.h"
#include "position.h"
#include "basetypes.h"

#if defined(USE_AVX512) || defined(USE_AVX2)
    #include <immintrin.h>
#endif
#if defined(USE_AVX512ICL)
    #include <xmmintrin.h>  // _MM_SHUFFLE
#endif

// Spelled here rather than in compiler.h because one function needs it and the
// reason is local: MovePicker::generate_stage() has a single call site, which
// is the shape every inliner folds, and folding it is exactly what puts its
// frame back on the calls that do not use it.
#if defined(__GNUC__)
    #define SF_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
    #define SF_NOINLINE __declspec(noinline)
#else
    #define SF_NOINLINE
#endif

namespace Stockfish {

namespace {

// The quiet sort's limit is -quietSortScale * depth, and a good quiet is one
// scoring above goodQuietThreshold. The two are only ever COMPARED, never
// computed with together, so the comparison folds to a bound on depth: the limit
// reaches the threshold exactly when depth reaches ceil(14000 / 3560) = 4.
// Spelling it that way is what stops gcc keeping the multiply --
// `imul $0xfffff218,0x68(%rdi),%edx` and then a compare, on every GOOD_QUIET
// entry -- where a bound is one `cmpl` against the member it already has.
constexpr int   quietSortScale     = 3560;
constexpr int   goodQuietThreshold = -14000;
constexpr Depth goodQuietDepth = (-goodQuietThreshold + quietSortScale - 1) / quietSortScale;

enum Stages {
    // generate main search moves
    MAIN_TT,
    CAPTURE_INIT,
    GOOD_CAPTURE,
    QUIET_INIT,
    GOOD_QUIET,
    BAD_CAPTURE,
    BAD_QUIET,

    // generate evasion moves
    EVASION_TT,
    EVASION_INIT,
    EVASION,

    // generate probcut moves
    PROBCUT_TT,
    PROBCUT_INIT,
    PROBCUT,

    // generate qsearch moves
    QSEARCH_TT,
    QCAPTURE_INIT,
    QCAPTURE
};

// Fold the move-ordering weights into the lookup tables at compile time.
template<int Scale>
constexpr auto ScaledPieceValue = [] {
    std::array<int, PIECE_NB> values{};
    for (int i = 0; i < PIECE_NB; ++i)
        values[i] = Scale * PieceValue[i];
    return values;
}();

#ifdef USE_AVX512
// Sorts up to 16 moves.
struct MoveSorter {
    static constexpr int MAX_ELEMENTS = 16;

    // Set the uninitialized move values to INT_MIN, so that they sort less than any other move
    __m512i sortedValues = _mm512_set1_epi32(std::numeric_limits<int>::min());
    __m512i sortedMoves  = _mm512_setzero_si512();

    void insert(const ExtMove& m) {
        const __m512i move  = _mm512_set1_epi32(m.raw());
        const __m512i value = _mm512_set1_epi32(m.value);

        assert(m.value > std::numeric_limits<int>::min());
        const u16 below = _mm512_cmplt_epi32_mask(sortedValues, value);

        // min picks the new score at the insertion point and the previous lane's score after it.
        const __m512i predecessors = _mm512_alignr_epi32(sortedValues, value, 15);
        sortedValues = _mm512_mask_min_epi32(sortedValues, below, value, predecessors);
        sortedMoves  = _mm512_mask_expand_epi32(move, _kadd_mask16(below, -1), sortedMoves);
    }

    void write_sorted(ExtMove* moves, isize count) const {
        static_assert(sizeof(ExtMove) == 8);
        assert(count <= MAX_ELEMENTS);

        // Because values and moves are stored separately, we need to reassemble the ExtMoves
        auto write = [&](int offset, const __m512i indices) {
            const isize storeCount = count - offset;

            if (storeCount > 0)
            {
                const __m512i extMoves =
                  _mm512_permutex2var_epi32(sortedMoves, indices, sortedValues);
                _mm512_mask_storeu_epi64(moves + offset, (1 << storeCount) - 1, extMoves);
            }
        };

        write(0, _mm512_setr_epi32(0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23));
        write(8, _mm512_setr_epi32(8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31));
    }
};

    #ifdef USE_AVX512ICL

//           Original scored ExtMove array
//                         |
//               Load and deinterleave
//                         |
//          +--------------+--------------+
//          |                             |
//   Original moves                Original scores
//          |                             |
//          |                   Compare against limit
//          |                             |
//          |                 +-----------+-----------+
//          |                 |                       |
//          |           Selection mask           Encode keys
//          |                 |                 64 * score - i
//          |                 |                       |
//          |           Expand indices          Compress keys
//          |                 |                       |
//          |           Six parallel            Bitonic sort
//          |           compositions             and merges
//          |                 |                       |
//          |           Suffix indices          Prefix indices
//          |                 |                       |
//          |                 +-----------+-----------+
//          |                             |
//          |                    Final permutation
//          |                             |
//          +----------------+------------+
//                           |
//               Permute moves and scores
//                           |
//                  Reinterleave records
//                           |
//                 Original array updated

template<int Length, int Step = Length / 2>
sf_always_inline __m512i merge_quiet_keys(__m512i x) {
    constexpr auto Shuffle = Step == 1 || Step == 4 ? _MM_PERM_CDAB : _MM_PERM_BADC;
    constexpr u16  Maxima  = [] {
        u16 mask = 0;
        for (int i = 0; i < 16; ++i)
            if (bool(i & Length) == bool(i & Step))
                mask |= 1 << i;
        return mask;
    }();

    const __m512i y =
      Step < 4 ? _mm512_shuffle_epi32(x, Shuffle) : _mm512_shuffle_i32x4(x, x, Shuffle);
    const __m512i result = _mm512_mask_max_epi32(_mm512_min_epi32(x, y), Maxima, x, y);

    if constexpr (Step > 1)
        return merge_quiet_keys<Length, Step / 2>(result);
    else
        return result;
}

void route_quiets(ExtMove* dst, int n, int limit) {
    static_assert(sizeof(ExtMove) == 8);
    // Warning: ensure ExtMove[0:15] is data and ExtMove[32:63] is value

    assert(1 < n && n <= 64);

    __m512i         scores[4]{}, moves[4]{};
    alignas(64) int keys[64 + 16];
    u64             selected = 0;
    int             count    = 0;

    const __m512i lanes = _mm512_cvtepu8_epi32(_mm512_castsi512_si128(AllSquares));
    const __m512i odd   = _mm512_slli_epi32(lanes, 1);
    const __m512i even  = _mm512_add_epi32(odd, _mm512_set1_epi32(1));

    for (int i = 0; i < n; i += 16)
    {
        const __m512i index = _mm512_add_epi32(lanes, _mm512_set1_epi32(i));
        const u16     valid = _mm512_cmplt_epi32_mask(index, _mm512_set1_epi32(n));
        const __m512i lo    = _mm512_maskz_loadu_epi64(u8(valid), dst + i);
        const __m512i hi =
          _mm512_maskz_loadu_epi64(u8(_kshiftri_mask16(valid, 8)), dst + std::min(i + 8, n));
        moves[i / 16]      = _mm512_permutex2var_epi32(lo, odd, hi);
        const __m512i v    = _mm512_permutex2var_epi32(lo, even, hi);
        const u16     keep = _mm512_mask_cmpge_epi32_mask(valid, v, _mm512_set1_epi32(limit));
        scores[i / 16]     = v;
        selected |= u64(keep) << i;

        // The maximum possible quiet move score is 624000 thus every key fits
        // in the 32-bit range (64 * 624000 + 63 ~= 40M).
        const __m512i key = _mm512_sub_epi32(_mm512_slli_epi32(v, 6), index);
        _mm512_storeu_si512(keys + count, _mm512_maskz_compress_epi32(keep, key));
        count += popcount(keep);
    }
    _mm512_storeu_si512(keys + count, _mm512_set1_epi32(std::numeric_limits<int>::min()));

    // Suffix: Compute destinations of the moves that have a score below limit
    __m512i source = _mm512_mask_expand_epi8(AllSquares, selected, AllSquares);
    UNROLLED_FOR (int i = 0; i < 6; ++i)
        source = _mm512_permutexvar_epi8(source, source);

    const __m512i unused    = _mm512_set1_epi32(std::numeric_limits<int>::min());
    const __m512i reverse   = _mm512_sub_epi32(_mm512_set1_epi32(15), lanes);
    __m512i       sorted[4] = {unused, unused, unused, unused};

    // Prefix: Sort the keys with a bitonic network
    for (int i = 0; i < count; i += 16)
    {
        __m512i first =             //
          merge_quiet_keys<16>(     //
            merge_quiet_keys<8>(    //
              merge_quiet_keys<4>(  //
                merge_quiet_keys<2>(_mm512_load_si512(keys + i)))));

        for (int j = i / 16; j > 0; --j)
        {
            const __m512i last = _mm512_permutexvar_epi32(reverse, first);
            const __m512i prev = sorted[j - 1];
            sorted[j]          = merge_quiet_keys<16>(_mm512_min_epi32(prev, last));
            first              = merge_quiet_keys<16>(_mm512_max_epi32(prev, last));
        }
        sorted[0] = first;
    }

    // Combine the prefix and suffix
    for (int i = 0; i < n; i += 16)
    {
        const __m512i suffix = _mm512_cvtepu8_epi32(_mm512_castsi512_si128(source));
        source               = _mm512_shuffle_i32x4(source, source, _MM_SHUFFLE(0, 3, 2, 1));
        const __m512i prefix = sorted[i / 16];
        const __m512i slots = _mm512_mask_sub_epi32(suffix, _mm512_cmpgt_epi32_mask(prefix, unused),
                                                    _mm512_setzero_si512(), prefix);

        const auto gather = [&](const __m512i* table) {
            __m512i result = _mm512_permutex2var_epi32(table[0], slots, table[1]);
            if (n > 32)
            {
                const __m512i high = _mm512_permutex2var_epi32(table[2], slots, table[3]);
                result             = _mm512_mask_mov_epi32(
                  result, _mm512_test_epi32_mask(slots, _mm512_set1_epi32(32)), high);
            }
            return result;
        };

        MoveSorter{gather(scores), gather(moves)}.write_sorted(dst + i, std::min(16, n - i));
    }
}

    #endif  // USE_AVX512ICL

#elif defined(__GNUC__) && (defined(USE_SSE2) || defined(USE_NEON))
struct MoveSorter {
    static constexpr int MAX_ELEMENTS = 32;

    #ifdef USE_AVX2
    typedef int Vec __attribute__((vector_size(32)));
    #else
    typedef int Vec __attribute__((vector_size(16)));
    #endif
    static constexpr int LANES = sizeof(Vec) / sizeof(int);

    int     values[MAX_ELEMENTS];
    ExtMove moves[MAX_ELEMENTS];

    MoveSorter() {
        for (int& v : values)
            v = std::numeric_limits<int>::min();
    }

    template<int N>
    void write_ranked(ExtMove* dst, int n) const {
        constexpr int CHUNKS = N / LANES;
        Vec           vals[CHUNKS], index[CHUNKS];

        for (int k = 0; k < CHUNKS; ++k)
        {
            std::memcpy(&vals[k], values + k * LANES, sizeof(Vec));
            for (int l = 0; l < LANES; ++l)
                index[k][l] = k * LANES + l;
        }

        for (int i = 0; i < n; ++i)
        {
            const int v     = values[i];
            Vec       above = {};

            assert(v > std::numeric_limits<int>::min());
            for (int k = 0; k < CHUNKS; ++k)
                above -= Vec(vals[k] > v + Vec(index[k] < i));

            int rank = 0;
            for (int l = 0; l < LANES; ++l)
                rank += above[l];

            dst[rank] = moves[i];
        }
    }

    void write_sorted(ExtMove* dst, isize count) {
        assert(count <= MAX_ELEMENTS);

        if (count < MAX_ELEMENTS)
            values[count] = std::numeric_limits<int>::min();

        if (count <= 8)
            write_ranked<8>(dst, int(count));
        else if (count <= 16)
            write_ranked<16>(dst, int(count));
        else
            write_ranked<32>(dst, int(count));
    }
};
#endif

// Sort every move in the range, descending.
//
// This is the shape the call sites with no limit need, and naming it is what
// removes a copy they were paying per move. With no score able to fail,
// `sortedEnd` advances on every move and so tracks `p` exactly -- which makes
// `*p = *sortedEnd++` a copy of a slot onto itself. clang keeps it: at
// avx512icl the unrolled sorter reloads the eight bytes through a vector
// extract and a `shld` and stores them back, on every move of every capture and
// evasion list. The ladder below starts at the same slot the general form's
// `sortedEnd` would name, so the order out is the same order.
void sort_all(ExtMove* begin, ExtMove* end) {
    // With two moves only the second can displace the first. Keep ties stable.
    if (end - begin == 2)
    {
        if (begin[0] < begin[1])
            std::swap(begin[0], begin[1]);
        return;
    }

#ifdef USE_AVX512
    if (end - begin <= 1)
        return;

    MoveSorter     sorter;
    ExtMove* const sorterEnd =
      end - begin < MoveSorter::MAX_ELEMENTS ? end : begin + MoveSorter::MAX_ELEMENTS;

    ExtMove* p = begin;
    for (; p < sorterEnd; ++p)
        sorter.insert(*p);

    sorter.write_sorted(begin, p - begin);
    // Use scalar implementation for any remaining elements
// On x86 below AVX-512 the ladder sorts these lists. The vector-extension sorter
// takes about 2% of the search's mispredicts off it at sse41 and retires more
// instructions than it saves; the cycles that buys are below what a bench can
// resolve. NEON takes the sorter, which nothing on x86 measures.
#elif defined(__GNUC__) && defined(USE_NEON)
    if (end - begin <= 1)
        return;

    MoveSorter sorter;
    ExtMove*   p     = begin;
    isize      count = 0;
    for (; p < end && count < MoveSorter::MAX_ELEMENTS; ++p, ++count)
    {
        sorter.values[count] = p->value;
        sorter.moves[count]  = *p;
    }
    sorter.write_sorted(begin, count);
#else
    ExtMove* p = begin + 1;
#endif

    for (; p < end; ++p)
    {
        ExtMove tmp = *p, *q;
        for (q = p; q != begin && *(q - 1) < tmp; --q)
            *q = *(q - 1);
        *q = tmp;
    }
}

#if !defined(USE_AVX512) && !defined(USE_AVX2)
// Sort moves in descending order up to and including a given limit.
// The order of moves smaller than the limit is left unspecified.
void partial_insertion_sort(ExtMove* begin, ExtMove* end, int limit) {

    if (end - begin <= 1)
        return;

    ExtMove *sortedEnd = begin, *p = begin;

#if defined(__GNUC__) && (defined(USE_SSE2) || defined(USE_NEON))
    MoveSorter sorter;
    isize      count = 0;
    for (; p < end && count < MoveSorter::MAX_ELEMENTS; ++p)
    {
        const bool keep = p->value >= limit;

        sorter.values[count] = p->value;
        sorter.moves[count]  = *p;

        *p = p[(begin + count - p) & -isize(keep)];
        count += keep;
    }
    sorter.write_sorted(begin, count);
    sortedEnd = begin + count;
#endif

    for (; p < end; ++p)
        if (p->value >= limit)
        {
            ExtMove tmp = *p, *q;
            *p          = *sortedEnd;
            for (q = sortedEnd++; q != begin && *(q - 1) < tmp; --q)
                *q = *(q - 1);
            *q = tmp;
        }
}
#endif

#ifdef USE_AVX512
// The sort for the one call site that HAS a limit, where a score can fail and
// the walk cannot just run to the sorter's capacity.
//
// A scalar scan runs `p->value >= limit` once per move and branches on it --
// 33.9 moves a call at a 34% true rate, which is the band a predictor cannot
// learn. Here the test is a vpcmpd over eight moves at a time and there is no
// branch left to mispredict: what remains is a walk of the ~11.5 bits that came
// back set, a tzcnt and a blsr apiece.
//
// ExtMove is eight bytes with `value` in the upper half, so a 512-bit load holds
// eight of them with the values in the ODD 32-bit lanes; 0xAAAA drops the halves
// carrying the Move itself, and a set lane 2i+1 names move i of the block. The
// tail block is loaded maskz and its dead lanes are dropped from `live` as well,
// because a zeroed lane compares >= a negative limit and would otherwise read as
// a move that qualifies.
//
// A block's mask survives while that block is consumed for the reason the scalar
// scan can read a list it is permuting: the walk only ever WRITES positions it
// has already passed. At the k-th qualification, counting from zero,
// `*q = *sortedEnd++` stores to q and reads index k, and k <= q always, so no
// value ahead of the walk moves.
void sort_quiets(ExtMove* begin, ExtMove* end, int limit) {
    if (end - begin <= 1)
        return;

    #ifdef USE_AVX512ICL
    if (end - begin <= 64)
    {
        route_quiets(begin, int(end - begin), limit);
        return;
    }
    #endif

    ExtMove*      sortedEnd = begin;
    ExtMove*      p         = end;  // where the scan stops if the sorter never fills
    MoveSorter    sorter;
    const __m512i lim = _mm512_set1_epi32(limit);

    // Returns true when the sorter filled, leaving p at the move that did not fit.
    auto consume = [&](ExtMove* block, u32 hits) {
        while (hits)
        {
            ExtMove* q = block + (int(lsb(hits)) >> 1);

            if (sortedEnd - begin >= MoveSorter::MAX_ELEMENTS)  // sorter full
            {
                p = q;
                return true;
            }

            sorter.insert(*q);
            *q = *sortedEnd++;
            hits &= hits - 1;
        }
        return false;
    };

    // Whole blocks first. Eight moves is 64 bytes ending at or before `end`, so
    // the load is plain and every lane is a move -- neither a length test nor a
    // load mask reaches the common path.
    ExtMove* block = begin;
    for (; end - block >= 8; block += 8)
    {
        const u32 hits = u32(_mm512_cmpge_epi32_mask(_mm512_loadu_si512(block), lim)) & 0xAAAAu;

        if (consume(block, hits))
            goto tail;
    }

    if (block < end)
    {
        const isize   n = end - block;
        const __m512i v = _mm512_maskz_loadu_epi64(__mmask8((1u << n) - 1), block);
        const u32     live = 0xAAAAu & u32((u64(1) << (2 * n)) - 1);

        consume(block, u32(_mm512_cmpge_epi32_mask(v, lim)) & live);
    }

tail:
    sorter.write_sorted(begin, sortedEnd - begin);

    // Use scalar implementation for any remaining elements
    for (; p < end; ++p)
        if (p->value >= limit)
        {
            ExtMove tmp = *p, *q;
            *p          = *sortedEnd;
            for (q = sortedEnd++; q != begin && *(q - 1) < tmp; --q)
                *q = *(q - 1);
            *q = tmp;
        }
}
#elif defined(USE_AVX2)
// Rank up to 32 quiets: a move's place is the count of moves that go before it.
//
// The key is value * 32 - index. No two keys are equal and a tie keeps its order,
// so one compare a lane ranks a move, where a compare of the values alone needs a
// second one to settle the ties.
struct QuietSorter {
    static constexpr int MAX_ELEMENTS = 32;

    // Bounds the scores, so that no key overflows, and the padding, which must stay
    // below every key.
    static constexpr int SCORE_LIMIT = 1 << 25;

    // Two vectors of padding are stored past the last move
    ExtMove moves[MAX_ELEMENTS + 8];

    template<int CHUNKS>
    sf_always_inline void write_ranked(ExtMove* dst, int n) const {
        alignas(32) int keys[CHUNKS * 8];
        __m256i         key[CHUNKS];

        for (int k = 0; k < CHUNKS; ++k)
        {
            const auto*   m = reinterpret_cast<const float*>(moves + 8 * k);
            const __m256  v = _mm256_shuffle_ps(_mm256_loadu_ps(m), _mm256_loadu_ps(m + 8), 0xDD);
            const __m256i values = _mm256_permute4x64_epi64(_mm256_castps_si256(v), 0xD8);
            const __m256i index =
              _mm256_add_epi32(_mm256_set1_epi32(8 * k), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7));

            key[k] = _mm256_sub_epi32(_mm256_slli_epi32(values, 5), index);
            _mm256_store_si256(reinterpret_cast<__m256i*>(keys + 8 * k), key[k]);
        }

        for (int i = 0; i < n; ++i)
        {
            const __m256i v     = _mm256_set1_epi32(keys[i]);
            const auto    above = [&](int k) { return _mm256_cmpgt_epi32(key[k], v); };

            // Packing narrows a lane to CHUNKS-th of its width and scrambles the lane
            // order, which a count of the lanes does not see.
            int rank;
            if constexpr (CHUNKS == 1)
                rank = popcount(u32(_mm256_movemask_ps(_mm256_castsi256_ps(above(0)))));
            else if constexpr (CHUNKS == 2)
                rank =
                  popcount(u32(_mm256_movemask_epi8(_mm256_packs_epi32(above(0), above(1))))) / 2;
            else
                rank = popcount(u32(_mm256_movemask_epi8(
                  _mm256_packs_epi16(_mm256_packs_epi32(above(0), above(1)),
                                     _mm256_packs_epi32(above(2), above(3))))));

            dst[rank] = moves[i];
        }
    }

    void write_sorted(ExtMove* dst, int count) {
        assert(count <= MAX_ELEMENTS);

        const __m256i padding = _mm256_set1_epi32(-SCORE_LIMIT);
        const auto    pad     = [&](int i) {
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(moves + i), padding);
        };

        pad(count);
        pad(count + 4);

        if (count <= 8)
            write_ranked<1>(dst, count);
        else if (count <= 16)
            write_ranked<2>(dst, count);
        else
        {
            for (int i = count + 8; i < MAX_ELEMENTS; i += 4)
                pad(i);
            write_ranked<4>(dst, count);
        }
    }
};

// The same scan, four moves at a time, over the sorter above.
//
// ExtMove is eight bytes with `value` in the upper half, so a 256-bit load holds
// four of them with the values in the ODD 32-bit lanes; 0xAA drops the halves
// carrying the Move itself, and a set bit 2i+1 names move i of the block. The
// compare is `limit > value` inverted rather than `value >= limit - 1`, because
// the inversion folds into the mask with andn and the decrement would not be
// free of an edge case at INT_MIN.
//
// The walk is the AVX-512 form's: it stores to q and reads index k, and k <= q
// always, so no value ahead of the walk moves.
void sort_quiets(ExtMove* begin, ExtMove* end, int limit) {

    QuietSorter   sorter;
    int           count = 0;
    ExtMove*      p     = end;  // where the scan stops if the sorter never fills
    const __m256i lim   = _mm256_set1_epi32(limit);

    // Returns true when the sorter filled, leaving p at the move that did not fit.
    auto consume = [&](ExtMove* block, u32 hits) {
        while (hits)
        {
            ExtMove* q = block + (int(lsb(hits)) >> 1);

            assert(q->value > -QuietSorter::SCORE_LIMIT && q->value < QuietSorter::SCORE_LIMIT);

            if (count == QuietSorter::MAX_ELEMENTS)  // sorter full
            {
                p = q;
                return true;
            }

            sorter.moves[count] = *q;
            *q                  = begin[count++];
            hits &= hits - 1;
        }
        return false;
    };

    ExtMove* block = begin;
    for (; end - block >= 4; block += 4)
    {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(block));
        const u32     lt =
          u32(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(lim, v))));

        if (consume(block, ~lt & 0xAAu))
            goto tail;
    }

    // Fewer than four moves are left; test them one at a time
    for (; block < end; ++block)
        if (block->value >= limit && consume(block, 0b10))
            break;

tail:
    sorter.write_sorted(begin, count);

    // Use scalar implementation for any remaining elements
    for (ExtMove* sortedEnd = begin + count; p < end; ++p)
        if (p->value >= limit)
        {
            ExtMove tmp = *p, *q;
            *p          = *sortedEnd;
            for (q = sortedEnd++; q != begin && *(q - 1) < tmp; --q)
                *q = *(q - 1);
            *q = tmp;
        }
}
#else
// Without a vector unit there is no scan to replace.
inline void sort_quiets(ExtMove* begin, ExtMove* end, int limit) {
    partial_insertion_sort(begin, end, limit);
}
#endif

}  // namespace


// Constructors of the MovePicker class. As arguments, we pass information
// to decide which class of moves to emit, to help sorting the (presumably)
// good moves first, and how important move ordering is at the current node.

// MovePicker constructor for the main search and for the quiescence search
MovePicker::MovePicker(const Position&              p,
                       Move                         ttm,
                       Depth                        d,
                       const ButterflyHistory*      mh,
                       const LowPlyHistory*         lph,
                       const CapturePieceToHistory* cph,
                       const PieceToHistory**       ch,
                       const SharedHistories*       sh,
                       int                          pl) :
    pos(p),
    mainHistory(mh),
    lowPlyHistory(lph),
    captureHistory(cph),
    continuationHistory(ch),
    sharedHistory(sh),
    ttMove(ttm),
    depth(d),
    ply(pl) {

    if (pos.checkers())
        stage = EVASION_TT + !(ttm && pos.legal(ttm));

    else
        stage = (depth > 0 ? MAIN_TT : QSEARCH_TT) + !(ttm && pos.legal(ttm));
}

// MovePicker constructor for ProbCut: we generate captures with Static Exchange
// Evaluation (SEE) greater than or equal to the given threshold.
MovePicker::MovePicker(const Position& p, Move ttm, int th, const CapturePieceToHistory* cph) :
    pos(p),
    captureHistory(cph),
    ttMove(ttm),
    threshold(th) {
    assert(!pos.checkers());

    stage = PROBCUT_TT + !(ttm && pos.capture_stage(ttm) && pos.legal(ttm));
}

// Below avx512icl the generator writes its moves straight into this picker's own
// ExtMove slots, so `Copy` is false and the scorer finds each move already in
// the slot it is about to fill in: a Move is the first two bytes of an ExtMove
// and the only thing the destination type changes is the stride the generator's
// write cursor advances by, which is an immediate on an add it already pays. At
// avx512icl splat_moves() stores 32 moves as adjacent 16-bit lanes and an
// eight-byte stride would want a masked permute per eight of them, so that tier
// keeps the packed MoveList and `Copy` is true.
#if defined(USE_AVX512ICL)
    #define SF_GENERATE_INTO_SLOTS 0
#else
    #define SF_GENERATE_INTO_SLOTS 1
#endif

// Assigns a numerical value to each move in a list, used for sorting.
// Captures are ordered by Most Valuable Victim (MVV), preferring captures
// with a good history. Quiet moves are ordered using the history tables.
template<GenType Type, bool Copy>
ExtMove* MovePicker::score([[maybe_unused]] const Move* const src, const isize n) {

    static_assert(Type == CAPTURES || Type == QUIETS || Type == EVASIONS, "Wrong type");

    const Color us = pos.side_to_move();

    [[maybe_unused]] Bitboard threatByLesser[KING + 1];
    [[maybe_unused]] Bitboard checkSquare[KING + 1];
    [[maybe_unused]] int      lesserWeight[PIECE_TYPE_NB];

    if constexpr (Type == QUIETS)
    {
        threatByLesser[PAWN]   = 0;
        threatByLesser[KNIGHT] = threatByLesser[BISHOP] = pos.threats_by(PAWN);
        threatByLesser[ROOK] =
          pos.threats_by(KNIGHT) | pos.threats_by(BISHOP) | threatByLesser[KNIGHT];
        threatByLesser[QUEEN] = pos.threats_by(ROOK) | threatByLesser[ROOK];
        threatByLesser[KING]  = 0;

        // Copied beside threatByLesser so the per-move read is one instruction.
        // pos.check_squares(pt) is st->checkSquares[pt], and `st` is one more
        // loop-invariant pointer than the loop has registers for -- it comes
        // back off the stack once a move and the plane load hangs off it, two
        // instructions where a local array indexed off rsp is one. clang copies
        // the eight bitboards as two 256-bit moves, so the whole hoist is four
        // instructions per generated quiet list against one saved per move in
        // it.
        for (int pt = PAWN; pt <= KING; ++pt)
            checkSquare[pt] = pos.check_squares(PieceType(pt));

        std::memcpy(lesserWeight, ScaledPieceValue<20>.data(), sizeof(lesserWeight));
    }

    [[maybe_unused]] const Bitboard threats =
      Type == CAPTURES && n != 0 ? pos.threats_by(ALL_PIECES) : 0;

    // The tables the arms below read are at the same ADDRESS for every move in
    // the list, and pos.see_ge() below is a call the compiler cannot see
    // through. That call is what stops those addresses being hoisted: after it
    // gcc re-reads `this->continuationHistory` once per plane -- five times a
    // move -- and re-derives the pawn bank's row from pos.pawn_key(). Both are
    // invariant by construction, since a position does not change while its own
    // move list is scored. Only the addresses are named here; every counter is
    // still loaded per move.
    //
    // Each plane is named by its FIRST ELEMENT rather than the plane, because
    // the six are all read at the same [pc][to] and clang lowers `(*t)[pc][to]`
    // as `t + pc * 128` and then an index of `to * 2`: one add per plane that
    // the addressing mode could have carried for free. A flat element index
    // named once leaves `base + hi * 2`, and the add goes away six times a move.
    //
    // MultiArray is a std::array of std::array of a two-byte entry with nothing
    // between them, so [pc][to] is element pc * SQUARE_NB + to of one run --
    // which is the same layout MultiArray::fill() writes through. The
    // static_asserts below are what hold that; a padded entry breaks the build
    // rather than the ordering.
    using ContEntry = std::remove_pointer_t<decltype(continuationHistory[0]->data()->data())>;
    using PawnEntry =
      std::remove_pointer_t<decltype(sharedHistory->pawn_entry(pos).data()->data())>;
    static_assert(sizeof(PieceToHistory) == PIECE_NB * SQUARE_NB * sizeof(ContEntry));
    static_assert(sizeof(PawnHistoryEntry) == PIECE_NB * SQUARE_NB * sizeof(PawnEntry));

    // The main history's ROW, for the same reason and by the same rule: `us`
    // does not change across a move list, so the colour belongs in the address
    // and not in the loop. Left as [us][raw] gcc reloads `this->mainHistory`
    // once a move, adds the move to it, and then adds a separately spilled
    // `us << 17` -- four instructions where a row named once leaves
    // `row + raw * 2`, which the addressing mode carries.
    using MainEntry = std::remove_pointer_t<decltype((*mainHistory)[WHITE].data())>;
    static_assert(sizeof((*mainHistory)[WHITE]) == UINT_16_HISTORY_SIZE * sizeof(MainEntry));

    const auto* mainHist = Type != CAPTURES ? (*mainHistory)[us].data() : nullptr;
    const auto* pawnHist =
      Type == QUIETS ? sharedHistory->pawn_entry(pos).data()->data() : nullptr;
    const auto* ch0 = Type != CAPTURES ? continuationHistory[0]->data()->data() : nullptr;
    const auto* ch1 = Type == QUIETS ? continuationHistory[1]->data()->data() : nullptr;
    const auto* ch2 = Type == QUIETS ? continuationHistory[2]->data()->data() : nullptr;
    const auto* ch3 = Type == QUIETS ? continuationHistory[3]->data()->data() : nullptr;
    const auto* ch5 = Type == QUIETS ? continuationHistory[5]->data()->data() : nullptr;
    const auto* lph =
      Type == QUIETS && ply < LOW_PLY_HISTORY_SIZE ? &(*lowPlyHistory)[ply] : nullptr;
#if defined(__GNUC__) && !defined(__clang__)
    if constexpr (Type == QUIETS)
        asm("" : "+r"(mainHist));
#endif

    // Walked by INDEX rather than by two pointers. A range-for over the source
    // and a `*it++` on the destination give the loop three induction variables
    // that the end test then has to reconstruct a pointer from; one count that
    // both sides address off leaves the trip count in a register and the exit
    // test a compare against it, and it is also what tells the caller where the
    // list ended without a second variable tracking that.
    ExtMove* const it = cur;

    // clang vectorises the capture arm at AVX-512 and pays a masked
    // `vpgatherdd` for PieceValue[piece_on(to)]. A gather is 16 scattered
    // loads issued as one instruction, and the loop it replaces is a handful
    // of moves; guarded because gcc warns on an unknown pragma under -Werror.
#if defined(__clang__)
    #pragma clang loop vectorize(disable)
#endif
    for (isize i = 0; i < n; ++i)
    {
        ExtMove& m = it[i];
        if constexpr (Copy)
            m = src[i];

        const Square    from          = m.from_sq();
        const Square    to            = m.to_sq();
        const Piece     pc            = pos.moved_piece(m);
        const PieceType pt            = type_of(pc);
        const Piece     capturedPiece = pos.piece_on(to);

        if constexpr (Type == CAPTURES)
            m.value =
              capture_entry(*captureHistory, pos, m, threats) + ScaledPieceValue<7>[capturedPiece];

        else if constexpr (Type == QUIETS)
        {
            // histories -- summed in a local and stored once. m.value is a
            // location the see_ge() call below can reach, so every `+=` on it
            // is a load, an add and a store rather than an accumulator. The
            // low-ply term is not in this sum: it is the second pass after the
            // loop, and the comment there says why.
            const int hi = int(pc) * SQUARE_NB + int(to);

            int value = 2 * mainHist[m.raw()];
            value += 2 * pawnHist[hi];
            value += ch0[hi];
            value += ch1[hi];
            value += ch2[hi];
            value += ch3[hi];
            value += ch5[hi];

            // bonus for checks. A statement rather than a multiply by the
            // predicate: the short circuit is already a branch, and the product
            // makes its not-taken arm materialise a zero and add it. Counted at
            // this line by a bench instrumented to increment on each side, the
            // arm the test skips is 96.9% of scored quiets at depth 8, 97.1% at
            // 11, 95.9% at 12 and 96.0% at 13, so the two instructions would be
            // paid on all but a few in a hundred. see_ge() itself is reached
            // 243,288 times over 5,954,783 quiets at depth 12 and returns true
            // on 120,381 of those, so the bonus lands on 2.0% of the list.
            if ((checkSquare[pt] >> to & 1) && pos.see_ge(m, -75))
                value += 16384;

            // penalty for moving to a square threatened by a lesser piece
            // or bonus for escaping an attack by a lesser piece.
            //
            // Both halves are the same bit test on the same bitboard, but
            // `b & square_bb(s)` gives clang a VALUE to test where a shift gives
            // it a bit position: from `bool(threat & to)` it builds 1 << to and
            // tests it, four instructions, where the `from` half it had already
            // lowered to a `bt`. Written as shifts it emits `bt` for both and
            // the difference falls out of the carry.
            const Bitboard threat = threatByLesser[pt];
            const int      delta  = int(threat >> from & 1) - int(threat >> to & 1);
            m.value               = value + lesserWeight[pt] * delta;
        }

        else  // Type == EVASIONS
        {
            if (pos.capture_stage(m))
                m.value = PieceValue[capturedPiece] + (1 << 28);
            else
                m.value = mainHist[m.raw()] + ch0[int(pc) * SQUARE_NB + int(to)];
        }
    }

    // The low-ply term is a second pass over the same list, and the reason is
    // the loop above rather than this one: `ply` is invariant across the list,
    // and the see_ge() call makes that loop re-read it per move for the divisor
    // and re-test the row. Here there is no call, so the divisor is derived
    // once, and every move that is not at a low ply pays no test at all.
    if constexpr (Type == QUIETS)
    {
        if (lph)
        {
            const int divisor = 1 + ply;

            for (isize i = 0; i < n; ++i)
                it[i].value += 8 * (*lph)[it[i].raw()] / divisor;
        }
    }

    return it + n;
}

// Generate the list this stage wants at `cur`, and score it there.
//
// The two arms differ only in where the generator writes. Below avx512icl it
// writes the ExtMove slots the scorer is about to fill, so there is no second
// buffer in the frame and no move to copy; at avx512icl the packed splat needs
// a Move list, and MoveList<> supplies one that is then copied in.
//
// Forced inline because naming the arms is not meant to move them. Left to the
// inliner gcc keeps all three out of line at avx512icl -- 8,110 bytes taken out
// of the generate_stage() that had held them, and a call added to every
// generating stage on the one tier this commit is otherwise inert on.
template<GenType Type, SliderCacheMode CM>
sf_always_inline ExtMove* MovePicker::gen_and_score() {

#if SF_GENERATE_INTO_SLOTS
    ExtMove* last;

    if constexpr (CM == NoSliderCache)
        last = generate<Type>(pos, cur);
    else
        last = generate_cached<Type, CM>(pos, cur, sliderCache);

    return score<Type, false>(nullptr, last - cur);
#else
    if constexpr (CM == FillSliderCache)
    {
        MoveList<Type> ml(pos, sliderCache, FillSliders{});
        return score<Type, true>(ml.begin(), isize(ml.size()));
    }
    else if constexpr (CM == UseSliderCache)
    {
        MoveList<Type> ml(pos, sliderCache, UseSliders{});
        return score<Type, true>(ml.begin(), isize(ml.size()));
    }
    else
    {
        MoveList<Type> ml(pos);
        return score<Type, true>(ml.begin(), isize(ml.size()));
    }
#endif
}

// Returns the next move satisfying a predicate function.
// This never returns the TT move, as it was emitted before.
template<typename Pred>
Move MovePicker::select(Pred filter) {

    // Rolled, deliberately. This walk RETURNS on the first move that passes,
    // and so does every caller's: the trip count is a handful, not a list. But
    // `cur < endCur` is a counted exit, so -funroll-loops -- which src/Makefile
    // passes at -O3 and under PGO alike -- has a trip count to compute, and gcc
    // spends it on an eight-way unroll behind a remainder prologue and a linear
    // chain of six compares. That dispatch is about thirteen instructions
    // before the first move is even looked at.
#if defined(__GNUC__) && !defined(__clang__)
    #pragma GCC unroll 1
#endif
    for (; cur < endCur; ++cur)
        if (*cur != ttMove && filter())
            return *cur++;

    return Move::none();
}

// The stages that have no list to walk yet: the TT move, the three that
// generate and score one, and the two that filter a list through see_ge().
//
// It is out of line and never inlined because of what it costs its caller to
// hold. A MoveList<> is 512 bytes of stack and the generating arms need six
// callee-saved registers between them, so a single function pays a 680-byte
// frame and a six-push prologue on EVERY next_move() call -- and 56.7% of them
// only ever walk a list. A warm 60-ply game at depth 20 spends 22.6 Ir a node
// entering that frame and 26.7 leaving it, over 3.20 calls, which is 6% of the
// whole of next_move() and buys nothing on the calls that do not generate.
SF_NOINLINE Move MovePicker::generate_stage() {

top:
    switch (stage)
    {

    case MAIN_TT :
    case EVASION_TT :
    case QSEARCH_TT :
    case PROBCUT_TT :
        ++stage;
        return ttMove;

    case CAPTURE_INIT :
#if SF_QCAPTURE_FILLS_SLIDERS
    case PROBCUT_INIT :
    case QCAPTURE_INIT :
#endif
    {
        cur = endBadCaptures = moves;
        endCur = gen_and_score<CAPTURES, FillSliderCache>();

        sort_all(cur, endCur);
        ++stage;
        goto top;
    }

#if !SF_QCAPTURE_FILLS_SLIDERS
    case PROBCUT_INIT :
    case QCAPTURE_INIT : {
        cur = endBadCaptures = moves;
        endCur = gen_and_score<CAPTURES, NoSliderCache>();

        sort_all(cur, endCur);
        ++stage;
        goto top;
    }
#endif

    case GOOD_CAPTURE :
        if (Move move = select([&]() {
                if (pos.see_ge(*cur, -cur->value / 18))
                    return true;
                *endBadCaptures++ = *cur;
                return false;
            }))
            return move;

        ++stage;
        [[fallthrough]];

    case QUIET_INIT :
        if (!skipQuiets)
        {
            // The sliders this list needs were computed by the capture list
            // above: CAPTURE_INIT always runs before QUIET_INIT in one picker,
            // and the position a do_move/undo_move pair leaves behind is the
            // one the capture list saw.
            badQuiets = cur;
            endCur = endGenerated = gen_and_score<QUIETS, UseSliderCache>();

            sort_quiets(cur, endCur, -quietSortScale * depth);
        }

        ++stage;
        return walk_lists();

    case EVASION_INIT : {
        cur    = moves;
        endCur = endGenerated = gen_and_score<EVASIONS, NoSliderCache>();

        sort_all(cur, endCur);
        ++stage;
        [[fallthrough]];
    }

    case EVASION :
    case QCAPTURE :
        return select([]() { return true; });

    case PROBCUT :
        return select([&]() { return pos.see_ge(*cur, threshold); });
    }

    assert(false);
    return Move::none();  // Silence warning
}

// The three stages that only walk a list, chained by fallthrough exactly as
// they were when they were cases of the switch above. Reached by a range test
// rather than through the jump table, so more than half of the dispatches are a
// direct branch and the table keeps the rest.
//
// Naming them AHEAD of the switch while they were still cases of it did
// nothing: clang folds a test whose target is a case label back into the table,
// and the emitted dispatch was byte-identical. They have to leave the switch
// for the test to survive -- and leaving the FUNCTION is what drops the frame.
Move MovePicker::walk_lists() {

    if (stage == GOOD_QUIET)
        goto good_quiet;
    if (stage == BAD_CAPTURE)
        goto bad_capture;
    goto bad_quiet;

good_quiet:
        // A good quiet is one scoring above goodQuietThreshold, and select()
        // walks to the END of the list looking for the next one. It cannot find
        // one past the FIRST move that scores at or below the threshold: ahead
        // of that move lies the rest of the sorted prefix, which descends, and
        // then the unsorted tail, every member of which scores below the sort's
        // own limit. That is only an argument when the limit is at or below the
        // threshold -- -3560 * depth reaches -14000 at depth 4 -- so the walk
        // stops early there and runs to the end below it, where a tail move can
        // still outscore the threshold. Two thirds of the iterations this stage
        // spends at depth 20 are past that first failing move: 1.70 of 2.54 per
        // node, nearly all of them in the 7.7% of visits that exhaust the list.
        if (!skipQuiets)
        {
            if (depth >= goodQuietDepth)
            {
                // Rolled for the reason select() is; see there.
#if defined(__GNUC__) && !defined(__clang__)
    #pragma GCC unroll 1
#endif
                for (; cur < endCur; ++cur)
                {
                    if (cur->value <= goodQuietThreshold)
                        break;
                    if (*cur != ttMove)
                        return *cur++;
                }

                // Every quiet behind this point is a bad one, and none before it
                badQuiets = cur;
            }
            else if (select([&]() { return cur->value > goodQuietThreshold; }))
                return *(cur - 1);
        }

        // Prepare the pointers to loop over the bad captures
        cur    = moves;
        endCur = endBadCaptures;

        ++stage;

bad_capture:
        if (select([]() { return true; }))
            return *(cur - 1);

        // Prepare the pointers to loop over quiets again -- ONLY if any were
        // generated. endGenerated gets its value in QUIET_INIT, and QUIET_INIT
        // is skipped whenever quiets are, so this copied a value no search had
        // written; it was saved from being read by BAD_QUIET returning first.
        // Guarding the copy costs one predictable branch per node here, where
        // initialising endGenerated in CAPTURE_INIT would cost a store at every
        // node instead. skipQuiets is monotone -- skip_quiet_moves() only ever
        // sets it -- so a caller cannot un-skip between the two stages and find
        // the pointers unset.
        if (!skipQuiets)
        {
            cur    = badQuiets;
            endCur = endGenerated;
        }

        ++stage;

bad_quiet:
        if (!skipQuiets)
            return select([&]() { return cur->value <= goodQuietThreshold; });

        return Move::none();
}

// This is the most important method of the MovePicker class. We emit one
// new legal move on every call until there are no more moves left,
// picking the move with the highest score from a list of generated moves.
//
// Essentially every indirect mispredict the engine pays is the jump table in
// generate_stage(). A callgrind --branch-sim profile at avx2, marginal depth 12
// to 16, puts whole-engine indirect mispredicts at 1.41 per node and attributes
// 1.409 of them there, over about 8.8 entries at a simulated 47.9% rate. Over a
// warm 60-ply game at depth 20 the dispatch runs 3.20 times per node, and 56.7%
// of those ask for one of the three consecutive stages that do nothing but walk
// a list: GOOD_QUIET 22.5%, BAD_CAPTURE 6.5%, BAD_QUIET 27.7%.
Move MovePicker::next_move() {

    if (unsigned(stage - GOOD_QUIET) <= unsigned(BAD_QUIET - GOOD_QUIET))
        return walk_lists();

    return generate_stage();
}

void MovePicker::skip_quiet_moves() { skipQuiets = true; }

}  // namespace Stockfish
