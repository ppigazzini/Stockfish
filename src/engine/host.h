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

#ifndef HOST_H_INCLUDED
#define HOST_H_INCLUDED

#include "output_sink.h"
#include "tb_source.h"
#include "worker_set.h"

namespace Stockfish {

// The seams a search reads, in one object, so a search is handed the set it was
// built against instead of reaching process globals for it.
//
// THREE, NOT EVERY SEAM. The arena, the parallel-for, the clock and the fatal seam
// are read through their own accessors, by code with no Host in hand: an allocation,
// a table clear, a clock reading, an abort. A field for one of them here would be a
// copy nobody reads, and the next reader would believe it.
//
// A SNAPSHOT, NOT THE STORAGE. Each seam keeps its own registration where it is, and
// this copies it. Collecting the registrations INTO one object is the obvious shape
// and the wrong one:
//
//   * it moves the default sets across translation units, and each one is
//     constant-initialised on purpose -- parallel.cpp says why, and the failure
//     is a static initialiser in another TU reading a zeroed struct and calling
//     through a null pointer;
//   * it merges the per-seam contracts into one file, which then has to include
//     every seam's dependencies;
//   * and tests/textequal.sh cannot judge it. The statics carry the same demangled
//     name, `Stockfish::(anonymous namespace)::current`, and the gate normalises a
//     rip-relative operand to its target's NAME, so it reports IDENTICAL whether
//     the merge went right or wrong.
//
// WHAT IT BUYS. A search keeps the seams that were registered when it was built, so
// a later registration does not reach into it. It does NOT make the registrations
// per-engine: they are process-wide, and the shell refuses a second live Engine.
//
// TAKE IT AFTER REGISTERING AND BEFORE SEARCHING. A snapshot taken too early
// holds defaults the host meant to replace, and nothing says so -- the search
// runs and reports no workers, which is a working engine giving a different
// answer.
struct Host {
    OutputSink           output;
    WorkerSet            workers;
    Tablebases::TbSource tb;
};

// Read the three as they are registered right now. With nothing registered this
// returns the defaults, because that is what each accessor returns.
Host current_host();

}  // namespace Stockfish

#endif  // #ifndef HOST_H_INCLUDED
