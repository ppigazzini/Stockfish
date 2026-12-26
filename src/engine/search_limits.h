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

#ifndef SEARCH_LIMITS_H_INCLUDED
#define SEARCH_LIMITS_H_INCLUDED

#include <vector>

#include "basetypes.h"
#include "clock.h"
#include "types.h"

namespace Stockfish::Search {

// LimitsType struct stores information sent by the caller about the analysis required.
// It is a header of its own so that timeman.cpp reads it without search.h, which
// holds a TimeManagement.
struct LimitsType {

    // Init explicitly due to broken value-initialization of non POD in MSVC
    LimitsType() {
        time[WHITE] = time[BLACK] = inc[WHITE] = inc[BLACK] = npmsec = movetime = startTime =
          TimePoint(0);
        movestogo = depth = mate = perft = infinite = 0;
        nodes                                       = 0;
        ponderMode                                  = false;
    }

    bool use_time_management() const { return time[WHITE] || time[BLACK]; }

    // Resolved MOVES, not UCI tokens. Only the shell can turn a token into a
    // move, so tokens here would make platform/thread.cpp include a shell header
    // to run a search. An unparseable token is dropped where it is parsed, and an
    // empty list means "search every legal move".
    std::vector<Move> searchmoves;
    TimePoint         time[COLOR_NB], inc[COLOR_NB], npmsec, movetime, startTime;
    int               movestogo, depth, mate, perft, infinite;
    u64               nodes;
    bool              ponderMode;
};

}  // namespace Stockfish::Search

#endif  // #ifndef SEARCH_LIMITS_H_INCLUDED
