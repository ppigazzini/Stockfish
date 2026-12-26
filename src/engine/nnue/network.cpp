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

#include "network.h"

#include "../fatal.h"

#include "../output_sink.h"

#include <cassert>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>
#include <filesystem>

#define INCBIN_SILENCE_BITCODE_WARNING
// Kept: stringify() is a macro from engine/compiler.h, used below under
// DEFAULT_NNUE_DIRECTORY -- a packager knob no CI lane defines. IWYU cannot see
// a macro use, and no gate compiles that branch, so nothing would catch the
// removal until a distro build broke.
#include "../compiler.h"  // IWYU pragma: keep
#include "../../incbin/incbin.h"

#include "../bitboard.h"
#include "../evaluate.h"
#include "../position.h"
#include "../types.h"
#include "nnue_accumulator.h"
#include "nnue_architecture.h"
#include "nnue_common.h"
#include "nnue_misc.h"
#include "nnz_helper.h"
#include "../hashing.h"
#include "../basetypes.h"

// Macro to embed the default efficiently updatable neural network (NNUE) file
// data in the engine binary (using incbin.h, by Dale Weiler).
// This macro invocation will declare the following three variables
//     const unsigned char        gEmbeddedNNUEData[];  // a pointer to the embedded data
//     const unsigned char *const gEmbeddedNNUEEnd;     // a marker to the end
//     const unsigned int         gEmbeddedNNUESize;    // the size of the embedded file
// Note that this does not work in Microsoft Visual Studio.
#if !defined(UNIVERSAL_BINARY) && !defined(_MSC_VER) && !defined(NNUE_EMBEDDING_OFF)
INCBIN(EmbeddedNNUE, EvalFileDefaultName);
#elif defined(UNIVERSAL_BINARY_MACOS_X86_SLICE)
// Determined at runtime, see universal/nnue_embed.cpp
extern const unsigned char* const gEmbeddedNNUEData;
extern const unsigned int         gEmbeddedNNUESize;
#elif defined(UNIVERSAL_BINARY)
extern const unsigned char gEmbeddedNNUEData[];
extern const unsigned int  gEmbeddedNNUESize;
#else
const unsigned char gEmbeddedNNUEData[1] = {0x0};
const unsigned int  gEmbeddedNNUESize    = 1;
#endif


namespace Stockfish::Eval::NNUE {

namespace fs = std::filesystem;

namespace Detail {

// Read evaluation function parameters
template<typename T>
bool read_parameters(std::istream& stream, T& reference) {

    u32 header;
    header = read_little_endian<u32>(stream);
    if (!stream || header != T::get_hash_value())
        return false;
    return reference.read_parameters(stream);
}

}  // namespace Detail

void Network::export_embedded(const std::optional<fs::path>& filename) {
    if (has_embedded() && gEmbeddedNNUESize)
    {
        const auto    actualFilename = filename.value_or(EvalFile::defaultName);
        std::ofstream stream(actualFilename, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(gEmbeddedNNUEData),
                     std::streamsize(gEmbeddedNNUESize));
        stream.close();

        emit_line(stream ? "Network saved successfully to " + actualFilename.string()
                         : std::string("Failed to export a net"));
        return;
    }

    emit_line("No embedded network to export");
}

void Network::load(const fs::path& rootDirectory, fs::path evalfilePath, EvalFile& evalFile) {
#if defined(DEFAULT_NNUE_DIRECTORY)
    std::vector<fs::path> dirs = {fs::path{}, rootDirectory,
                                  fs::path(stringify(DEFAULT_NNUE_DIRECTORY))};
#else
    std::vector<fs::path> dirs = {fs::path{}, rootDirectory};
#endif

    if (evalfilePath.empty())
        evalfilePath = evalFile.defaultName;

    if (evalFile.current != evalfilePath && evalfilePath == evalFile.defaultName)
        load_internal(evalFile);

    for (const auto& directory : dirs)
        if (evalFile.current != evalfilePath)
            load_external(directory, evalfilePath, evalFile);
}

int Network::layer_stack(const Position& pos) const {
    // A legal position holds both kings, so the piece count is never below two and the
    // numerator never goes negative. Signed division has to prove that at runtime: it
    // materialises the numerator twice, biases one copy by three, tests the sign and
    // conditionally moves, all to round toward zero on a value that cannot be negative.
    // The band is (count - 1) / 4 scaled by four, which on a value that cannot be
    // negative is the low two bits masked off, and the queen bits fill them.
    assert(pos.count<ALL_PIECES>() >= 1);
    const Color stm        = pos.side_to_move();
    const int   queens     = 2 * bool(pos.pieces(stm, QUEEN)) + bool(pos.pieces(~stm, QUEEN));
    const int   bandQueens = ((pos.count<ALL_PIECES>() - 1) & ~3) | queens;

    // Pawn layout: 0 if pawns stand on both board halves, 1 if on one half only, 2 if there are no pawns
    constexpr Bitboard QueenSide = FileABB | FileBBB | FileCBB | FileDBB;
    const Bitboard     pawns     = pos.pieces(PAWN);
    const int          layout    = !(pawns & QueenSide) + !(pawns & ~QueenSide);

    // Drop one officer per side. Any remaining bit means that side has at least two.
    const auto extraOfficers = [&](Color c) {
        const Bitboard officers = pos.pieces(c) & ~pos.pieces(PAWN, KING);
        return officers & (officers - 1);
    };
    const bool many = extraOfficers(WHITE) | extraOfficers(BLACK);

    return layerStackIndex[(bandQueens * 3 + layout) * 2 + many];
}

Value Network::evaluate(const Position&    pos,
                        AccumulatorStack&  accumulatorStack,
                        AccumulatorCaches& cache) const {

    constexpr u64 alignment = CacheLineSize;

    alignas(alignment) TransformedFeatureType transformedFeatures[FeatureTransformer::BufferSize];

    ASSERT_ALIGNED(transformedFeatures, alignment);

    NNZInfo<L1> nnzInfo;

    const int bucket = layer_stack(pos);

    accumulatorStack.evaluate(pos, featureTransformer, cache);
    const auto& accumulation = accumulatorStack.latest().accumulation;
    featureTransformer.transform(accumulation, pos.side_to_move(), transformedFeatures, nnzInfo);
    const auto positional = network[bucket].propagate(transformedFeatures, nnzInfo);
    return static_cast<Value>(positional);
}


void Network::verify(const std::function<void(std::string_view)>& f,
                     const EvalFile&                              evalFile,
                     fs::path                                     evalfilePath) const {
    if (evalfilePath.empty())
        evalfilePath = evalFile.defaultName;

    if (evalFile.current != evalfilePath)
    {
        if (f)
        {
            std::string msg1 =
              "Network evaluation parameters compatible with the engine must be available.";
            std::string msg2 =
              "The network file " + evalfilePath.string() + " was not loaded successfully.";
            std::string msg3 = "The UCI option EvalFile might need to specify the full path, "
                               "including the directory name, to the network file.";
            std::string msg4 = "The default net can be downloaded from: "
                               "https://tests.stockfishchess.org/api/nn/"
                             + std::string(evalFile.defaultName);
            std::string msg5 = "The engine will be terminated now.";

            std::string msg = "ERROR: " + msg1 + '\n' + "ERROR: " + msg2 + '\n' + "ERROR: " + msg3
                            + '\n' + "ERROR: " + msg4 + '\n' + "ERROR: " + msg5 + '\n';

            f(msg);
        }

        // NOTHING LEFT TO SAY, so nothing is passed. The five-line diagnostic
        // has already gone out through the callback this function was handed,
        // which is the host's own channel; a reason here would print it a
        // second time on a different stream. This site is the termination
        // defect alone, which is what makes it the one that shows saying and
        // terminating are separable seams.
        engine_abort({});
    }

    if (f)
    {
        usize size = sizeof(featureTransformer) + sizeof(NetworkArchitecture) * storedLayerStacks;
        f("NNUE evaluation using " + evalfilePath.string() + " ("
          + std::to_string(size / (1024 * 1024)) + "MiB, ("
          + std::to_string(featureTransformer.InputDimensions) + ", "
          + std::to_string(network[0].TransformedFeatureDimensions) + ", "
          + std::to_string(network[0].FC_0_OUTPUTS) + ", " + std::to_string(network[0].FC_1_OUTPUTS)
          + ", 1))");
    }
}


NnueEvalTrace Network::trace_evaluate(const Position&    pos,
                                      AccumulatorStack&  accumulatorStack,
                                      AccumulatorCaches& cache) const {

    constexpr u64 alignment = CacheLineSize;

    alignas(alignment) TransformedFeatureType transformedFeatures[FeatureTransformer::BufferSize];

    ASSERT_ALIGNED(transformedFeatures, alignment);

    const int bucket = layer_stack(pos);

    NnueEvalTrace t{};
    t.correctBucket = bucket;
    t.layerStacks   = storedLayerStacks;

    NNZInfo<L1> nnzInfo;
    accumulatorStack.evaluate(pos, featureTransformer, cache);
    const auto& accumulation = accumulatorStack.latest().accumulation;
    featureTransformer.transform(accumulation, pos.side_to_move(), transformedFeatures, nnzInfo);

    for (IndexType b = 0; b < storedLayerStacks; ++b)
    {
        const auto positional = network[b].propagate(transformedFeatures, nnzInfo);
        t.positional[b]       = static_cast<Value>(positional);
    }

    return t;
}


// A failed read has already overwritten the network it was read into.
// read_parameters loads each section straight into the live object and checks
// that section's hash afterwards, so a file with a well-formed FeatureTransformer
// and a wrong later section leaves the live net half this file and half the last
// one. evalFile.current was left naming the net that used to be there, and that
// is the record everything downstream trusts: verify() compares it against the
// option and passes, and load() skips a path equal to it -- so re-selecting the
// net the engine says it has was a silent no-op and the engine went on
// evaluating with the wreck. Clearing it makes the record true. The engine then
// either reloads on the next selection or refuses to search, which are the two
// states this seam already knows how to be in.
void Network::load_external(const fs::path& dir, const fs::path& evalfilePath, EvalFile& evalFile) {
    std::ifstream stream(dir / evalfilePath, std::ios::binary);
    if (!stream)
        return;  // nothing was opened, so nothing was overwritten

    if (load(stream))
        evalFile.current = evalfilePath;
    else
        evalFile.current = std::nullopt;
}


void Network::load_internal(EvalFile& evalFile) {
    // C++ way to prepare a buffer for a memory stream
    class MemoryBuffer: public std::basic_streambuf<char> {
       public:
        MemoryBuffer(char* p, usize n) {
            setg(p, p, p + n);
            setp(p, p + n);
        }
    };

#ifdef UNIVERSAL_BINARY_MACOS_X86_SLICE
    if (gEmbeddedNNUEData == nullptr)  // failed embedded load
        return;
#endif

    MemoryBuffer buffer(const_cast<char*>(reinterpret_cast<const char*>(gEmbeddedNNUEData)),
                        usize(gEmbeddedNNUESize));

    std::istream stream(&buffer);

    // Same reason as load_external: the embedded net is read into the live
    // object too, and a build that embedded a bad one must not report it as
    // loaded.
    if (load(stream))
        evalFile.current = evalFile.defaultName;
    else
        evalFile.current = std::nullopt;
}


void Network::initialize() { initialized = true; }


bool Network::load(std::istream& stream) {
    initialize();

    return read_parameters(stream);
}


usize Network::get_content_hash() const {
    if (!initialized)
        return 0;

    usize h = 0;
    hash_combine(h, featureTransformer);
    for (const u16 f : layerStackFallback)
        hash_combine(h, f);
    for (usize i = 0; i < storedLayerStacks; ++i)
        hash_combine(h, network[i]);
    return h;
}

// Read network header. It also holds a text description of the net, which the
// engine does not use, so the description is skipped.
bool Network::read_header(std::istream& stream, u32* hashValue) const {
    u32 version, size;

    version    = read_little_endian<u32>(stream);
    *hashValue = read_little_endian<u32>(stream);
    size       = read_little_endian<u32>(stream);
    if (!stream || version != Version)
        return false;

    // `size` is a u32 read straight out of the file, so it is spent on the stream
    // and never on an allocation: ignore() stops where the bytes do, and a header
    // that promises more than the file holds leaves eofbit set. It also works on
    // the embedded net, whose MemoryBuffer implements no seeking.
    stream.ignore(size);
    return stream.good();
}


bool Network::read_parameters(std::istream& stream) {
    u32 hashValue;
    if (!read_header(stream, &hashValue))
        return false;
    if (hashValue != Network::hash)
        return false;
    if (read_little_endian<u32>(stream) != LayerStackTableHash
        || read_little_endian<u32>(stream) != RawLayerStacks)
        return false;
    storedLayerStacks = read_little_endian<u32>(stream);
    if (storedLayerStacks == 0 || storedLayerStacks > LayerStacks)
        return false;
    for (u16& f : layerStackFallback)
        if ((f = read_little_endian<u16>(stream)) >= RawLayerStacks)
            return false;
    IndexType stored = 0;
    for (IndexType s = 0; s < RawLayerStacks; ++s)
        if (layerStackFallback[s] == s)
            layerStackIndex[s] = u16(stored++);
    if (stored != storedLayerStacks)
        return false;
    for (IndexType s = 0; s < RawLayerStacks; ++s)
    {
        const u16 f = layerStackFallback[s];
        if (layerStackFallback[f] != f)
            return false;
        layerStackIndex[s] = layerStackIndex[f];
    }
    if (!Detail::read_parameters(stream, featureTransformer))
        return false;
    for (usize i = 0; i < storedLayerStacks; ++i)
        if (!Detail::read_parameters(stream, network[i]))
            return false;
    return stream && stream.peek() == std::ios::traits_type::eof();
}

}  // namespace Stockfish::Eval::NNUE
