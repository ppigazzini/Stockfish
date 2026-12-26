# Architecture

What is in `src/`, how one search flows through it, and what depends on what. For the gates
see [tooling-ci.md](tooling-ci.md); for building and usage see the
[wiki](https://github.com/official-stockfish/Stockfish/wiki).

Audience: anyone changing more than one file.

## Where a thing lives

| question | file | symbol |
|---|---|---|
| where the process starts | `src/shell/main.cpp` | `main` |
| where a UCI command is dispatched | `src/shell/uci.cpp` | `UCIEngine::loop` |
| where `go` becomes a budget | `src/shell/uci.cpp` | `UCIEngine::parse_limits` |
| where an option is declared and defaulted | `src/shell/engine.cpp` | the `options.add` calls in `Engine::Engine` |
| where the host registers itself | `src/shell/engine.cpp` | `Engine::ArenaInstallerTag`, `Engine::resize_threads` |
| where a search is launched | `src/platform/thread.cpp` | `ThreadPool::start_thinking` |
| where the root loop is | `src/engine/search.cpp` | `Search::Worker::iterative_deepening` |
| where alpha-beta is | `src/engine/search.cpp` | `Search::Worker::search` |
| where quiescence is | `src/engine/search.cpp` | `Search::Worker::qsearch` |
| where time runs out | `src/engine/search.cpp` | `SearchManager::check_time` |
| where the answer is chosen across workers | `src/engine/search.cpp` | `Search::best_worker` |
| where the next move comes from | `src/engine/movepick.cpp` | `MovePicker::next_move` |
| where moves are generated | `src/engine/movegen.cpp` | `generate<GenType>` |
| where the board is mutated | `src/engine/position.cpp` | `Position::do_move`, `Position::undo_move` |
| where the table is read and written | `src/engine/tt.cpp` | `TranspositionTable::probe`, `TTWriter::write` |
| where a position is evaluated | `src/engine/evaluate.cpp` | `Eval::evaluate` |
| where the accumulator is updated | `src/engine/nnue/nnue_accumulator.cpp` | `AccumulatorStack::evaluate` |
| where the tablebases are probed | `src/engine/search.cpp` | `host.tb.probe_wdl`, in Step 7 |
| where memory comes from | `src/engine/arena.h` | `arena_alloc`, `arena_alloc_hinted` |
| where the process is ended on a fatal error | `src/engine/fatal.cpp` | `engine_abort` |

Every row is a `grep -n '<symbol>' <file>` away, and that is the check when one goes stale:
a row whose symbol the file no longer carries is a rename this table missed.

## The layout

**No translation unit sits at the top of `src/`.** Every source is in a zone directory, and
that placement is what assigns it a zone -- see [what depends on what](#what-depends-on-what).

```sh
ls src/engine src/engine/nnue src/engine/nnue/features src/engine/nnue/layers
ls src/platform src/platform/syzygy
ls src/shell
ls src/universal                        # runtime ISA dispatch entry points
ls src/incbin                           # vendored, not ours
```

The **Page** column is the routing: `here` means no zone page owns the file, so this page is
where it is described.

| File | Owns | Page |
|---|---|---|
| `engine/types.h` | the value domain: `Color`, `Square`, `Piece`, `Move`, `Value`, `Key`, `Bitboard`, `Depth` | [01](engine-board.md), [09](type-design.md) |
| `engine/basetypes.h` | the type vocabulary: the integer aliases, `ValueList`, `MultiArray`, `TypedKey<KeySpace>`, `RelaxedAtomic`, `mul_hi64` | [09](type-design.md) |
| `engine/prng.h` | `PRNG`: the xorshift `Skill::pick_best` draws from, seeded from the clock. The Zobrist keys use a `constexpr` copy of the same generator in `zobrist.h` | here |
| `engine/zobrist.h` | the `constexpr` Zobrist keys -- `Zobrist::psq`, `enpassant`, `castling` and `material` -- read by `position.cpp` and by the tablebase prober's hash-table fit check | here |
| `engine/bitboard.h/.cpp`, `engine/attacks.h/.cpp` | square sets and the slider/leaper attack tables | [01](engine-board.md) |
| `engine/geometry.h` | the board as rays from one square, for the AVX-512ICL threat updates | [01](engine-board.md) |
| `engine/position.h/.cpp` | the board, `StateInfo`, `do_move`/`undo_move`, Zobrist keys, `see_ge` | [01](engine-board.md) |
| `engine/movegen.h/.cpp`, `engine/movepick.h/.cpp` | move generation and the staged picker | [01](engine-board.md), [02](engine-search.md) |
| `engine/search.h/.cpp` | `Search::Worker`, iterative deepening, alpha-beta, quiescence | [02](engine-search.md) |
| `engine/search_go.h/.cpp` | a depth-limited search from a FEN with no host registered, on one worker or on several | [02](engine-search.md) |
| `engine/searchoptions.h` | the option snapshot a worker is built from | [07](shell.md) |
| `engine/history.h` | the history tables and their update rule | [02](engine-search.md) |
| `engine/tt.h/.cpp` | the transposition table | [02](engine-search.md) |
| `engine/tune.h` | the `TUNE` macros. The options they create are registered in `shell/tune_options.cpp` | [07](shell.md) |
| `engine/timeman.h/.cpp` | the time budget | [02](engine-search.md) |
| `engine/search_limits.h` | `LimitsType`: what one `go` asks for. Below `search.h` and `timeman.cpp`, which both read it | [02](engine-search.md) |
| `engine/evaluate.h/.cpp` | the evaluation entry point and its trace | [03](engine-eval.md) |
| `engine/nnue/` | the network: feature transformer, accumulator, layers, feature sets | [03](engine-eval.md) |
| `engine/score.h/.cpp` | the reported score, and the win-rate model (`win_rate_model`, `to_cp`) it is built from | [02](engine-search.md) |
| `engine/hashing.h` | `hash_bytes`, arithmetic over bytes with no OS in it, so both zones can call it: the net's content hash from `engine/`, the shared-memory segment name from `platform/` | here |
| `engine/arena.h`, `output_sink.h`, `tb_source.h`, `clock.h`, `parallel.h`, `worker_set.h`, `fatal.h` | the seams, catalogued below | here; [04](multithreading.md) for `parallel.h` and `worker_set.h`, [05](tablebases.md) for `tb_source.h`, [06](platform.md) for `arena.h` |
| `engine/host.h`, `host.cpp` | `Host`, a snapshot of all seven registrations, and `current_host()` which takes one | here |
| `engine/compiler.h` | what the COMPILER provides, not what the machine hosts: `RESTRICT`, `prefetch`, `IsLittleEndian`, `sf_always_inline`, `stringify`. In `engine/` for the same reason as `hashing.h` -- every zone spells the compiler, only the host spells the OS | here |
| `platform/memory.h/.cpp` | aligned and large-page allocation | [06](platform.md) |
| `platform/numa.h/.cpp`, `numa_shared.h`, `shm.h`, `shm_unix.h` | NUMA topology, replication, cross-process sharing | [06](platform.md) |
| `platform/thread.h/.cpp`, `platform/thread_native.h` | the worker pool and the native thread with a chosen stack | [04](multithreading.md), [06](platform.md) |
| `platform/syzygy/` | the tablebase prober | [05](tablebases.md) |
| `platform/text.h/.cpp` | turning the host's text into values: `split`, `is_whitespace`, `remove_whitespace`, `str_to_size_t`, `read_file_to_string` | here |
| `platform/misc.h/.cpp` | what only the shell asks for: the version strings, the logger, `CommandLine`, the utf-8 path conversions, the console | here |
| `shell/main.cpp`, `shell/uci.h/.cpp`, `shell/ucioption.h/.cpp`, `shell/engine.h/.cpp` | the UCI transport, the option table, the session | [07](shell.md) |
| `shell/notation.h/.cpp` | text to move: `to_move`, `StartFEN`. Below the session and the UCI loop, so a program can hold an `Engine` without the loop | [07](shell.md) |
| `shell/benchmark.h/.cpp`, `shell/perft.h`, `shell/tune_options.cpp` | bench positions, perft, the UCI options a tuning run adds | [07](shell.md) |
| `shell/console.h/.cpp` | `sync_cout`, `sync_endl` and the `dbg_*` counters -- the shell's own terminal | [07](shell.md) |
| `universal/` | per-ISA entry points for the runtime-dispatch binary | [06](platform.md) |

**`src/Makefile` is the authority on what is compiled.** `SRCS` is an explicit list, not a
wildcard, so a file added to a zone directory and not to `SRCS` is in the tree and not in the
binary -- and it rots silently against the files that do move, which is the worst version of
the problem because it still looks maintained. `./tests/buildcoverage.sh` is that check, and it
is a merge gate rather than something to re-derive by hand.

## Startup

`main` (`src/shell/main.cpp`) starts the engine in an order that is load-bearing:

```cpp
auto cli = CommandLine(argc, argv);
auto uci = std::make_unique<UCIEngine>(std::move(cli));

Tune::init(uci->engine_options());
uci->loop();
```

No table is built here. The leaper, slider and line tables, the Zobrist keys and the repetition
table are all `constexpr` and exist before `main`, so the first `Position` cannot be set ahead of
the tables its `set_extra_bitboards` reads.

**The network is loaded inside the `make_unique<UCIEngine>` line**, and no call in the block
says so. `Engine`'s member initialiser list runs `load_default_network()`, which has
`load_internal` read the EMBEDDED net out of `gEmbeddedNNUEData` straight into the shared segment,
or attaches to the segment another process already filled and reads nothing. A build that embeds no
net, or whose embedded net does not load, falls through to `get_default_network()`: `Network::load`
with an empty path, which becomes `EvalFile::defaultName`. The directory loop there is guarded on
`evalFile.current != evalfilePath`, so a successful embedded load opens no file at all.

The filesystem is reached only when `EvalFile` names something other than the default, or when
the embedded load failed. `Network::load` then tries, in order, the working directory, the
binary's own directory (`CommandLine::get_binary_directory`), and `DEFAULT_NNUE_DIRECTORY` if
the build defined one -- so where the binary is run from decides which file a non-default
`EvalFile` resolves to.

`OptionsMap::add` does not fire an option's on-change callback, so declaring `EvalFile` at
startup loads nothing. `setoption name EvalFile` is what reaches `Engine::load_network`, and
that path re-hands the replicas before clearing the pool, because `modify_and_replicate`
destroys every replica each worker still points into.

## How a search flows

```mermaid
flowchart TD
    U["uci.cpp -- UCIEngine::loop"]
    E["engine.cpp -- the session: position, options, net"]
    T["thread.cpp -- ThreadPool, one Worker per thread"]
    ID["search.cpp -- Worker::iterative_deepening"]
    AB["search.cpp -- Worker::search (alpha-beta)"]
    QS["search.cpp -- Worker::qsearch"]
    MP["movepick.cpp -- MovePicker::next_move"]
    MG["movegen.cpp -- generate"]
    PO["position.cpp -- do_move / undo_move"]
    TT["tt.cpp -- probe / write"]
    EV["evaluate.cpp -> nnue/"]
    TB["syzygy/tbprobe.cpp"]

    U --> E --> T
    T -->|per worker| ID --> AB
    AB -->|depth <= 0| QS
    AB -->|recurse| AB
    AB --> MP --> MG
    AB --> PO
    AB --> TT
    AB --> EV
    AB -.->|SyzygyPath set| TB
    QS --> EV
    QS --> MP
```

`UCIEngine::parse_limits` (`src/shell/uci.cpp`) turns `go` into a `LimitsType`; `Engine::go`
resolves `searchmoves` and assigns the option snapshot; `ThreadPool::start_thinking` hands both
to every `Worker`; each runs `iterative_deepening`, which recurses through `search` and drops
into `qsearch` at depth zero. Move ordering comes from `MovePicker`, leaf scores from the NNUE.

The search allocates nothing per node: move lists are automatics, and the transposition
table, the accumulator stack and the refresh cache are allocated once outside any search.

## What depends on what

`src/` splits by responsibility, one directory each, and the stack is
`shell -> platform -> engine` with the engine at the bottom:

| Zone | Owns | May include |
| --- | --- | --- |
| **engine** | the chess library: types, bitboards, position, movegen, search, per-worker state, the TT, evaluation | nothing outside the engine |
| **platform** | the OS runtime: memory, threads, NUMA, shared memory, the tablebase files | engine |
| **shell** | the process: `main`, the UCI loop, the option table, bench, tuning | engine, platform |
| **vendor** | `incbin/`, the vendored include-binary header, and `universal/`, the fat-binary entry shims | outside the dependency rules |

`platform` is not a layer *beneath* the engine: it is the runtime that hosts the engine, so it
may depend on engine types and not the other way round.

### What makes something a host service

The rule the tree actually follows is narrower than "touches the outside world", and it is worth
stating because the obvious reading gets a real case wrong:

> **A thing belongs to `platform` when it NAMES THE OPERATING SYSTEM.** Reaching the outside
> world through the language runtime does not move a file out of `engine/`.

```sh
grep -rnE '#include <(sys/|fcntl|unistd|windows|pthread|sched|dlfcn|signal)' src/engine/
```

returns nothing, and that is the rule holding rather than a coincidence.

**The worked example is the pair that looks inconsistent.** Both the network and the tablebases
are third-party files the engine reads, and only one of them is behind a seam:

| reader | how it reads | zone |
|---|---|---|
| `Network::load` | `std::ifstream` (`engine/nnue/network.cpp`) | **engine**, no seam |
| the tablebase prober | `::open`, `mmap`, `sys/mman.h` (`platform/syzygy/tbprobe.cpp`) | **platform**, behind `tb_source.h` |

`tb_source.h` says *"probing is disk I/O -- a platform service"*, which read on its own would put
the net loader in `platform` too. The distinction that decides it is not the disk, it is `mmap`:
one reader asks the OS to map a file, the other asks the standard library for a stream.
`enginelink.sh` draws the same line when it lets libstdc++, libc and pthread resolve while
refusing everything else.

**What that costs, stated rather than defended.** A host cannot substitute where the net comes
from. One holding it in memory -- a GUI, a sandbox with no filesystem, a harness wanting a
deliberately malformed net -- has to write a file for the engine to open, which is why
`tests/enginelink_main.cpp` and `tests/seams_main.cpp` both take a *directory* rather than bytes.
If a second reader ever wants that, the answer is a seam for the net's BYTES and not a move of
`network.cpp`.

A file's zone is **its directory**, so a new file joins a zone by where it is put, and one in
a directory the mapping does not name resolves to `unassigned`, and `depcheck.sh` fails on it
rather than leaving it silently exempt. `linkcheck.sh` reads the same mapping and skips an object
in no zone, so its green over such a file rests on `depcheck.sh` having refused it.
`tests/zones.sh` holds the mapping and both checks read it.

**Both edges out of the engine are checked at the include and again at the symbol**, each check
with baselines of its own. `./tests/depcheck.sh` reads `#include` lines and asks one question per
row -- `grep -nE '^check_(rule|edges) ' tests/depcheck.sh` is the list:

| edge | baseline | holds |
|---|---|---|
| engine -> shell | `tests/depcheck.baseline` | empty |
| engine -> platform | `tests/depcheck-platform.baseline` | empty |
| platform -> shell | `tests/depcheck-platform-shell.baseline` | empty |
| a cycle inside a zone | `tests/depcheck-cycles.baseline` | the edges of each cycle the tree still has, with what it would take to cut them |

`./tests/linkcheck.sh` asks the first two of those questions of symbols instead, against
`tests/linkcheck.baseline` and `tests/linkcheck-platform.baseline`, both empty. A baseline
expires in both directions -- an entry describing an edge that no longer happens fails too, so a
fixed edge cannot quietly stay listed as debt.

**The include check is not a weaker restatement of the link check.** `linkcheck` reasons about
symbols an object leaves undefined, and a dependency a header carries leaves none: an inline
function, a class used only as a member, a `constexpr` that folds. `depcheck`'s platform rule is
what reports that class.

**Both symbol baselines are empty**, so no engine object references a shell-defined or a
platform-defined symbol. That is a weaker statement than it sounds: `linkcheck.sh` intersects
symbol sets, so it cannot see a reference to a symbol nothing in the tree defines, and it
cannot see an inlined platform call at all -- an inlined function leaves no symbol reference,
and both baselines read empty while the engine calls it. `./tests/enginelink.sh` is the form
that admits no argument: it links `engine/` alone, against a stub `main` and nothing else, and
every symbol resolves or the link names what is missing.

Where the engine gets each of those services instead:

- **The UCI frontend.** The `info` line needs a win-rate reading and a formatted score. Neither
  is protocol: the win-rate model (`win_rate_model`, `to_cp`) is evaluation-domain knowledge
  fitted to fishtest statistics and lives in `score.h/.cpp`, and coordinate notation is
  `square_name` in `position.h/.cpp`. The renderers sit beside them.
- **The option model.** `Search::Worker` takes a `const SearchOptions&`, a snapshot of the
  option values the engine reads (`src/engine/searchoptions.h`), filled by the composition root
  before each search. Every field defaults to a working value, so the search can be driven
  without a UCI layer having said anything. `Engine::go` waits for the previous search to
  finish *before* assigning the snapshot, and that wait is not the one
  `ThreadPool::start_thinking` already does: the assignment happens first, and every live
  worker is reading the object it overwrites.
- **The platform.** Injection seams, catalogued below. In each the engine declares a hook, the
  readers in the zone go through it, and the host registers before the first search. One
  reader deliberately does not -- see the clock below.

**What is proven.** The engine links alone AND searches alone. `./tests/enginelink.sh` links the
engine objects with a host that registers nothing, then runs it: three depth-limited searches
through `Search::go` (`src/engine/search_go.h`), then the position after 1. e4, then the first
again, because the context is process-static and a worker that carried its root across the call
answers the repeat with a move that is not legal there. Every seam default is therefore
exercised rather than merely reachable -- the arena allocates, the parallel-for clears the
transposition table inline, time management reads the clock, the tablebase source answers "none
loaded". Only its last check registers anything: a parallel-for on real threads, for a
two-worker search the inline default cannot run.

## What this branch is measured against

[`tests/UPSTREAM_BASE`](../tests/UPSTREAM_BASE) names the newest upstream commit this tree
carries, and that commit is the pin:

```sh
git log -1 --format='%h %ad %s' --date=short "$(cat tests/UPSTREAM_BASE)"
git log --oneline "$(cat tests/UPSTREAM_BASE)..upstream/master"      # what is not carried yet
```

**`git merge-base HEAD master` is the fork point, not the pin.** Upstream's commits land here one
at a time as commits of this branch ([tooling-ci.md](tooling-ci.md)), so the merge-base stays where
the branch began while the tree moves on, and a measurement against it compares two different
searches. `tests/perfcounters.sh`, `tests/perfdecomp.sh`, `tests/match.sh` and
`tests/upstream_oracle.sh` all default to the pin.

Two things follow, and both are checkable rather than asserted:

- **The bench signature must agree.** This branch is refactoring work, so `bench` at the pin
  and `bench` here print the same node total. When they stop agreeing, either a functional
  change landed here or the pin names a commit the tree does not carry -- and every performance
  comparison between the two is VOID until it is resolved, which is what
  `tests/perfcounters.sh` and `tests/perfbudget.sh` both refuse on.
- **`master` moving changes nothing here.** The pin moves only in the commit that carries the
  upstream change, and a figure against upstream names the pin it was taken at: at a new one the
  number is re-taken, not adjusted.

## The seams

Each is a struct of function pointers the engine owns, a getter, and a setter the host calls
once. `src/shell/engine.cpp` is the composition root.

| Seam | Hands over | Default, unregistered | Registered by |
|---|---|---|---|
| `engine/arena.h` | `alloc`, `alloc_hinted`, `free`, and `hugePageBytes` as a value | plain aligned allocation, `DefaultHugePageBytes` | `Engine::ArenaInstallerTag`, whose position is the guarantee |
| `engine/output_sink.h` | `line`, `debug_dump` | `line` prints to stdout unsynchronised; `debug_dump` does nothing | `Engine::ArenaInstallerTag` |
| `engine/tb_source.h` | `ctx`, `max_cardinality`, `probe_wdl`, `rank_root_moves` | no tablebases loaded | `Engine::ArenaInstallerTag` |
| `engine/clock.h` | `now_us` | reads `std::chrono::steady_clock` in microseconds | nothing in `src/`; the default is the clock |
| `engine/parallel.h` | `num_threads`, `numa_nodes`, `thread_numa_map`, `run_on`, `wait_on` | runs the work inline | `Engine::resize_threads` |
| `engine/worker_set.h` | `ctx`, `start_searching`, `wait_for_search_finished`, `nodes_searched`, `tb_hits`, `count`, `at` | reports no workers | `Engine::resize_threads` |
| `engine/fatal.h` | `abort_now` | prints `reason` to `stderr` and exits, and prints nothing for an empty one | nothing in `src/`; `tests/seams_main.cpp` registers a recording handler to prove the routing |

**One seam member is a value rather than a function pointer.** `Arena::hugePageBytes` carries a
default member initialiser because every registration site fills an `Arena` by braced aggregate
initialisation, so a field a host forgets would be zero -- and zero is not a small huge page, it
is a comparison `ttBytes >= numa_nodes() * hugePageBytes * 8` that is true for every size. The
hint would then be set on every allocation and the run would still produce a number. `set_arena`
asserts the field non-zero, so a debug build refuses a zero at registration and the build that
ships takes it. Never register a zero.

`ctx` on `TbSource` and `WorkerSet` is the host's own object, passed back to every call in the
struct: these two seams have state behind them, the other five do not.

**The fatal seam routes a POLICY, not a service.** The other six hand over something the host
does better; this one hands back a decision the engine was making on the host's behalf -- ending
the process. A host embedding the engine cannot survive a failed `Hash` resize while the engine
calls `exit()` itself, and its own error handling never runs.

Two properties of it that the compiler cannot carry:

- **`Fatal::abort_now` is not `[[noreturn]]` and cannot be.** The attribute appertains to a
  function declaration, and a member of function-pointer type is a variable declaration; clang
  refuses it outright and gcc accepts it silently, so spelling it there builds under one compiler
  and not the other. The guarantee lives on `engine_abort`, which terminates **after** calling out
  rather than trusting a handler to. Every caller is on a path that assumed it would not return,
  and several are themselves `[[noreturn]]`.
- **`reason` is what the engine still has to say.** A site that already emitted its diagnostic
  through a callback it was handed passes nothing and the default prints nothing.
  `Network::verify` is that site, and it is the one that shows saying and terminating are separable
  -- it says the right thing through the right channel and still takes the process down.

The callers reporting a failed or refused allocation format their message with `snprintf` into a
stack buffer rather than a `std::string`: with `-fno-exceptions` a string that cannot get its
buffer aborts, and the report the operator needs is lost to a second failure inside the first.
List them, and read which ones take a `buf`:

```sh
git grep -n 'engine_abort(' -- src | grep -v 'engine/fatal'
```

The affinity reads in `numa.h` run during static initialisation, before a host can register a handler,
so there the default always answers: it prints the reason and exits.

A default must fail in one of three ways, and which one is a property of the service:

- **Same answer, slower.** The parallel-for runs the work inline; the clock still tells the
  time. Correct unregistered, not degraded.
- **Different answer, so refuse.** Fewer workers is not a slower search, it is another one. A
  worker set that silently searched with one thread when asked for eight would still produce a
  number, and the number would look fine.
- **Safe unregistered.** "No tablebases loaded" is exactly true of an engine with none.

**The seam hands over microseconds, and the resolution is load-bearing.** `syzygy_extend_pv`
(`src/engine/search.cpp`) budgets itself against `Move Overhead` over twice the PV count, and
`Move Overhead` is a whole number of milliseconds. From its smallest working value upwards that
budget is a fraction of a millisecond, and every PV past the first divides it again -- so a
`TimePoint` seam could only abort at zero elapsed or a whole millisecond later, and nowhere in
between. The sub-millisecond reading is what makes the comparison mean anything at the bottom of
the option's range. `TimePoint now()` truncates `now_us()`, so time management keeps the type it
is written in.

Microseconds and not nanoseconds because an `i64` of nanoseconds from a steady clock's epoch
runs out after 292 years and an `i64` of microseconds after 292,000. Nothing in the engine
resolves below a microsecond.

**Read a clock outside this seam and no gate will tell you.** A host clock is reached through
an inline function and leaves no undefined symbol, so `enginelink.sh` cannot see it and a
substituted clock gives a deterministic search with one wall-clock component in it. The
property is held by reading `grep -n 'chrono' src/engine/*.cpp`, which should name `clock.cpp`
and nothing else.

Two things are handed over without a seam struct, because both are read per node and an
indirect call there would cost more than the boundary is worth:

- **The stop and increase-depth flags** reach `Search::Worker` as `std::atomic<bool>&` through
  `SharedState`. A reference member's binding is fixed at construction; a pointer member is not,
  so any call that might alias the worker forces a reload.
- **The NUMA network replica** reaches the worker as `const Eval::NNUE::Network*`, resolved by
  `ThreadPool::ensure_network_replicated` and handed in, so the engine never learns the network
  is replicated.

### Declaration order is a correctness requirement, at both ends

`Engine`'s member list is load-bearing in both directions, because initialisation follows
declaration order and destruction follows it in reverse. The initialiser list decides neither
-- naming a member first there while declaring it lower down compiles, warns only under
`-Wreorder`, and runs it in declaration order anyway.

- **`Engine::ArenaInstallerTag` is declared first**, so its constructor runs before every
  member below it can allocate. A block taken from the engine's fallback allocator and released
  by the host's is heap corruption with no diagnostic.
- **`ThreadPool threads` is declared last**, so the workers it owns are destroyed before
  anything they hold references into. A `Search::Worker` binds `searchOptions` and `tt` by
  reference, one `SharedHistories` out of `sharedHists` by reference, the `Host` snapshot by
  reference, a pointer into a replica owned by `network`, and -- on the main thread -- a
  `SearchManager` holding `updateContext` by reference. Declare the pool higher up and those
  referents die while the workers still exist, and nothing diagnoses it.

- **`Host host` is declared between them and assigned in `Engine::resize_threads`**, not in the
  constructor. `current_host()` copies whatever is registered when it runs, so the assignment
  sits after `set_parallel_for` and `set_worker_set` and before `threads.set` builds the first
  `Worker`. Snapshot earlier and every worker reads the inline parallel-for and the refusing
  worker set for the life of the pool -- a search that runs, reports no workers and returns a
  plausible number, with nothing to diagnose it.

Neither end is expressible in the initialiser list, which is why `src/shell/engine.h` is where
the order is fixed and `src/shell/engine.cpp` says so rather than restating it.

`Engine::resize_threads` installs the parallel-for **before** `set_tt_size`, because the table
clears itself through it. Installing after clears a resized table single-threaded on the first
call and multi-threaded on every later one -- correct either way, and a performance cliff on
exactly the path that allocates gigabytes.

### What the seams cost

Nothing the gates can measure, and the reason is cadence. Re-establish it rather than trust it:

```sh
cd src && grep -cE 'worker_set\(\)|output_sink\(\)|arena\(\)|parallel_for\(\)|tb_source\(\)' \
  engine/movepick.cpp engine/evaluate.cpp engine/history.h
```

The hottest files reach no seam at all. Of the rest:

- `tt.cpp` touches `arena()` and `parallel_for()` only in `resize` and `clear` -- allocation and
  the parallel wipe, never the probe path.
- In `search.cpp` the only seam on the per-node path is the tablebase probe, spelled
  `host.tb.probe_wdl(host.tb.ctx, pos, &err)` and appearing once, and `tbConfig.cardinality`
  short-circuits before it, so an engine with no tablebases never reaches the call.
- The worker set is reached per node only through `SearchManager::check_time`, which decrements
  `callsCnt` and returns on every call but one in at most 512. Every other read is the root, the
  pool handoff or the info line -- `grep -n 'host\.workers' src/engine/search.cpp` lists them
  all, and only the two lines inside `check_time` are on a per-node path.

**The command above and the spellings differ, and both are current.** The getters it greps for
survive in the seam definition units and in the composition root that takes the snapshot, which
is what makes it a live check rather than one that reports a number by matching nothing; a
`Worker` reaches the same seams through its unpacked `const Host&`, which is why the file names
above spell them `host.<seam>`.

**The limit.** With `SyzygyPath` set, `probe_wdl` is a live indirect call where upstream made a
direct one, and **`bench` cannot see it** -- the bench list never probes, so a measurement there
measures the guard rather than the call. Every performance gate in
[tooling-ci.md](tooling-ci.md) drives `bench` by default, so none of them sets a
`SyzygyPath` and none of them costs this seam. `--syzygy DIR` is the answer, and
`grep -ln -e '--syzygy' tests/*.sh` names every gate that takes it: `perfbudget.sh` for
instructions, `perfdecomp.sh` and `perfcounters.sh` for the two axes that see a miss or a
mispredict, `fingerprint.sh` for the per-function call counts, and `match.sh` for games. Each
swaps the bench list for a probing workload. A change to this seam or to the reader behind it
quotes those cells, because every gate run without the option is blind to it.

### The include graph

`src/` is one flat link step, so a header reaches every translation unit that includes anything
including it. Four edges decide most of that closure:

- **`numa.cpp` carries the cold half of `NumaConfig`** -- topology discovery, the string forms,
  thread binding, all of it running before the first search. What stays in `numa.h` is
  template-bound and cannot move. **`search.h` names no NUMA type**, so the NUMA subsystem
  reaches the pool and the composition root and stops there:

  ```sh
  grep -nE 'NumaIndex|NumaReplicat|NumaConfig|numa\.h' src/engine/search.h   # nothing
  ```

  A `Search::Worker` takes a `HistoryBankIndex` -- a scoped enum over `usize`, an index into the
  engine's own map -- rather than a topology handle. It does hold `numaThreadIdx` and
  `numaTotal`, but those are plain `usize`: a position within a bank and the bank's size, used to
  cut the shared tables into slices one worker each clears. They travel to `shared_slice` as one
  `WorkerShare`, because two adjacent counts transposed keep the arithmetic working and hand
  every worker a different slice. They carry the host's grouping as two numbers, and nothing on
  the search path can ask what the grouping meant.
- **Shared memory does not ride along with it.** `LazyNumaReplicatedSystemWide` is the only user
  of `shm.h` in this family, and it lives in `numa_shared.h`, which includes both `numa.h` and
  `shm.h`. `shell/engine.h` owns one by value and includes `numa_shared.h`; `platform/thread.h`
  forward-declares it and only takes one by reference; `search.h` names neither the holder nor
  `numa.h`. So the shared-memory headers reach the files that own or pass one rather than every
  consumer of `search.h` -- re-establish it rather than trust it:

  ```sh
  grep -rl 'shm\.h' --include=*.h --include=*.cpp src
  ```

  What that prints is the DIRECT includers -- `platform/numa_shared.h`, where the one holder is
  declared, and `src/shell/engine.cpp`. `shell/engine.h` reaches `shm.h` transitively through
  `numa_shared.h` and does not appear, so a third name in that output is the signal, not a
  third name in an include line.

  `numa.h` includes `<variant>` directly, for the policy variant, so this edge cannot silently
  become the path a standard header arrives by.
- **`types.h` includes `tune.h` after its own `#endif`**, deliberately outside the include
  guard and commented "Global visibility to tuning setup". Anything that touches `types.h` or
  the tunable constants has to account for it. This one is **kept on purpose**: no committed
  file uses `TUNE(...)`, because the injection exists so that a developer tuning a parameter
  can drop a `TUNE(...)` line beside a constant without adding an include and remove it before
  the change lands. Removing the edge would tax every future SPSA run to buy a tidier include
  graph, so it stays, documented rather than silently odd.
- **`types.h` includes `basetypes.h`, not `misc.h`.** The type vocabulary it needs -- the
  integer aliases and `ValueList` -- lives in `basetypes.h`, so the fundamental type header
  does not pull the logger or `CommandLine` into every translation unit that touches a
  `Square`. `misc.h` holds no `usize` at all and does not include `basetypes.h`; the drawer's
  last one is in `misc.cpp`, inside `path_from_utf8`'s `_WIN32` branch, which is why that
  include carries an `IWYU pragma: keep` -- a Linux analyze lane never reaches the use and reads
  the include as unused. So a file that wants the type vocabulary names `basetypes.h` and gets
  nothing else.

- **`engine/` includes `platform/misc.h` nowhere, and the transitive half is the half that
  rots.** The things an engine file wants that have no OS in them are elsewhere by design:
  `RelaxedAtomic` and `mul_hi64` in `engine/basetypes.h`, `PRNG` in `engine/prng.h`,
  `sf_always_inline` and `stringify` in `engine/compiler.h`, which is the compiler header.
  The string helpers the NUMA code needs are `platform/text.h`, and **no header includes it** --
  `grep -rl 'text\.h' --include=*.h src` prints nothing. `numa.cpp` is the
  platform consumer, and the placement is the point: `numa.h` is a header the pool and the
  composition root include, so pointing *it* at the drawer would hand `CommandLine` and the
  logger to every file that reaches `numa.h` transitively, which no grep for a direct include
  reveals.

  Both directions are cheap to check, and the second needs `-H` rather than grep:

  ```sh
  grep -rl '"misc.h"\|/misc.h"' --include=*.cpp --include=*.h src/engine     # expect nothing
  cd src && echo '#include "engine/search.h"' > /tmp/t.cpp \
    && g++ -std=c++17 -I. -H -fsyntax-only /tmp/t.cpp 2>&1 | grep misc.h      # expect nothing
  ```

Measure the closure rather than trusting a number here:

```sh
cd src && g++ -std=c++17 -E -I. engine/search.cpp | grep -c ''          # total lines
cd src && g++ -std=c++17 -E -I. -H engine/search.cpp 2>&1 >/dev/null \
  | grep -c '\./\(engine\|platform\|shell\)'                           # project headers only
```

**The first figure is dominated by the standard library**, not by this tree, so it is a poor
proxy for build time and a poor way to score an include change. The second is the one an
include change moves: it counts what a change forces to be re-checked. Score an include change
on that, not on how many lines the preprocessor emits.

## Concurrency

Lazy SMP: every `Worker` searches the same tree independently and they share the
transposition table, the history tables and a stop flag. The sharing is **deliberately racy**
and the races are typed rather than left undefined -- see `RelaxedAtomic` in
`src/engine/basetypes.h`, and `git grep -ln RelaxedAtomic -- src` for every file that holds one.
`src/platform/thread.h` is not among them: the flags the pool shares with every worker are plain
`std::atomic<bool>`, handed over by reference through `SharedState`.

`bench` is single-threaded, so every value gate in [tooling-ci.md](tooling-ci.md) stays
green while a data race is present. The sanitizer lanes are what cover it.

## The gates

The zone boundary is checked, not described. Each of the four asks the same question of a
different artifact, and each is blind where the next one sees.

| gate | what it proves here | owned by |
|---|---|---|
| `tests/depcheck.sh` | no engine file includes a shell or platform header, no platform file includes a shell header, and no include closes a new cycle between components | this page |
| `tests/buildcoverage.sh` | every tracked source is named by the build, which is what makes the two symbol checks mean anything | this page |
| `tests/linkcheck.sh` | no object built from an engine file references a symbol only a shell or platform object defines | this page |
| `tests/enginelink.sh` | `engine/` links alone against a stub `main`, and every seam default actually runs | this page |
| `tests/iwyu.sh` | the include set of each file is minimal, at three tiers | this page |
| `tests/fuzzsearch.sh` | the search runs with no host registered at all | [engine-search.md](engine-search.md) |

An include check misses a template edge, a symbol check misses an inline header body, and the
link misses what nothing calls. Run all four.

### `tests/iwyu.sh`

The include lane, and the only supported way to run it.

```sh
./tests/iwyu.sh                  # is the tree clean?
./tests/iwyu.sh HEAD~1           # what did this commit add?
./tests/iwyu.sh --arch x86-64-avx2 HEAD~1
```

**Three tiers by default**, because the include set of a file holding `#if` is a property of
the tier and not of the file. `k32h3.cpp` needs `bitboard.h` in the AVX-512 build and not in the
other two; a lane running one tier would have missed it, and a lane running `ARCH=native`
would give a different answer on every runner.

**It reports which of two modes produced its answer, and they do not prove the same thing.**

| mode | when | verdict |
|---|---|---|
| `native` | clang finds libc++ on its own search path, as in the lane's `iwyu-17` container | absolute: a finding is a finding |
| `shim` | no libc++ package; the pinned copy under `resources/iwyu/llvm` is reached with `-nostdinc++ -isystem` | differential only |

Shim mode exists because the reconstruction does not reproduce the lane. IWYU needs
`-resource-dir` or clang rejects libc++'s own headers with *reference to unresolved using
declaration*, and once `-nostdinc++` is in play `-stdlib=libc++` is an unused argument, so IWYU
stops detecting libc++ and its default `libcxx.imp` has to be passed by hand. The rig then
reports findings the lane does not. It reports the *same* ones at every revision, so comparing
two revisions through one rig still answers "did this change add anything" -- and that is all
shim mode will answer. **Asked for an absolute verdict it skips**, because a green that means
nothing is worse than no run.

Quote the mode with the result. A report that does not say which mode produced it is not a
report.

**What neither mode can see is a use behind another host's `#ifdef`.** Three includes on this
tree are needed only under `_WIN32` or under a packager knob, and all three read as unused
here: `stringify` in `network.cpp` under `DEFAULT_NNUE_DIRECTORY`, `<vector>` for
`CommandLine`'s Windows `argv_storage`, and the last `usize` in `misc.cpp` inside
`path_from_utf8`'s `_WIN32` branch. Each carries a `// IWYU pragma: keep` and the reason.
Deciding a finding is one of these is done by reading, not by deleting what the tool named.

Dispatched by `iwyu.yml`, whose `iwyu-17` container puts it in `native` mode; a local run
without a `libc++` package is `shim` mode and answers a narrower question.

The analysis runs in a copy of the tree, never in `src/`. `make analyze` depends on `objclean`,
so running it where you build destroys the objects you had and leaves no binary for
`signature.sh`.

### `tests/depcheck.sh`

Enforces the dependency direction `## What depends on what` declares.

```sh
./tests/depcheck.sh
```

A zone is a **directory** under `src/` (`tests/zones.sh`), so a file joins one by where it is
put. That is why the gate also reports **files in no zone**: a file added outside all three
matches no rule, and without that check it would be silently exempt rather than caught.

Three edges between zones are checked, because each is a defect rather than a choice. Two out of the
engine: an engine file that includes a shell header, and one that includes a platform header.
One out of the platform: a platform file that includes a shell header, which is the direction
nothing looked at for longest. Platform depending on engine is the intended direction, and
shell depending on both is what a process does, so neither of those is asked about.

The platform rule exists because `linkcheck.sh` cannot see that class. It reasons about symbols
an object leaves undefined, and a dependency a header carries leaves none -- an inline function,
a class used only as a member, a `constexpr` that folds.

The include target is resolved by **basename**, through `zone_of`, and not by matching the
include path: `zone_of` asks git which zone directory holds that stem, so it is indifferent to
how many `../` the include carries. Files under `engine/nnue/features/` reach the same headers
through `../../../`, and a rule anchored on `../platform/` would report two thirds of the edges
and read as an answer.

**A stem naming two zones is refused, not resolved.** `zone_of` returns `ambiguous`, and every
caller compares against a zone name -- so an ambiguous stem matches none of them and would be
silently exempt. That is a property of the tree rather than of one lookup, so the gate asserts it
once for every tracked source and header, and the other three callers can then never meet one on
a green tree.

`tests/buildcoverage.sh` asserts the other half, and the two are separate because they fail
differently. Two same-named **sources** also break the build: `OBJS = $(notdir $(SRCS:.cpp=.o))`
flattens every object into one name space and `source_file` builds each `.o` from the first
source of that stem across `SOURCE_DIRS`, so the pair competes for one `.o` and one of them is
never compiled -- while the covered-by-the-build loop finds both named by `SRCS` and reports
clean. Two same-named **headers** break classification and not the build.
`negative_control.sh zone-ambiguous` plants a header pair and asserts `depcheck` red with
`buildcoverage` green, which is what makes them two checks rather than one restated.

One baseline per edge -- `tests/depcheck.baseline`, `tests/depcheck-platform.baseline` and
`tests/depcheck-platform-shell.baseline` -- carrying the edges that exist, one per line, with
the reason each is there. All three **expire in both directions**: an edge missing from its
baseline fails as new, and an entry that no longer happens fails as stale. A baseline that only
grows is not a debt register, it is a permanent excuse, and the second direction is what keeps
it from becoming one. All three ship empty and are meant to stay that way, which is also what lets
`engine/` compile from a copy that holds nothing but itself and `incbin/`:

```sh
grep -cvE '^[[:space:]]*(#|$)' tests/depcheck.baseline \
    tests/depcheck-platform.baseline tests/depcheck-platform-shell.baseline
```

**Inside the zones it refuses a new cycle.** Two components that include each other cannot be
tested, or read, one below the other. A component is a `.h` with its `.cpp`, because that is where
the cycles are: no two headers here include each other, directly or through others. The baseline
holds every edge of a cycle rather than the cycle, so an edge added inside a known one fails too:

```sh
grep -vE '^(#|$)' tests/depcheck-cycles.baseline
```

**To cut a cycle, move the type or the code both sides need below them.** A forward declaration in
place of the include turns the gate green and leaves the dependency where it was, at the link.

**It reads includes, not the link.** A file that names no shell header but takes a shell type
through a template parameter, or reaches one transitively through a platform header, passes.
`linkcheck.sh` asks the same question of the symbol table and `enginelink.sh` asks it of the
linker; run all three, because each is blind where the next one sees.

### `tests/buildcoverage.sh`

Every tracked source is named by the build.

```sh
./tests/buildcoverage.sh
```

`SRCS` is an explicit list rather than a wildcard, and that is worth protecting: a wildcard
absorbs whatever is in the directory. The cost of the explicit list is the failure this gate
exists for -- **a file in the tree and in no build list is not compiled, not linked, and covered
by no gate, while still looking maintained.** It then rots against the files that do move, and
the first symptom is a compile error months later in a file nobody was editing.

**It is the prerequisite for the two zone checks.** `linkcheck.sh` reasons about *objects*: a
source the build names nowhere produces none, so it could call straight into the shell with the
zone check green. `depcheck.sh` reads the file and stays green too, because it reasons about
files rather than builds -- `tests/negative_control.sh buildcoverage` asserts exactly that
split.

Comments are stripped before matching, so a filename mentioned only in a comment does not count
as a build rule.

**Two limits, both in what "named" means.** It reads `src/**/*.cpp` only, so a header that no
translation unit includes is invisible to it. And it asks whether the bare filename appears
anywhere in the comment-stripped `src/Makefile`, not whether the object reaches the binary at a
given `ARCH` -- a source named only by a rule that never fires still counts as covered.

### `tests/linkcheck.sh`

The same rule as `depcheck.sh`, asked of the linker instead of the preprocessor.

```sh
./tests/linkcheck.sh
```

`depcheck.sh` reads `#include` lines, so it sees only edges an include spells. This one compiles
the tree with LTO off, then asks whether any object built from an engine file references a
symbol that only a shell object defines. An edge reached through a template parameter, or
through a forward declaration with no include at all, is invisible to the first check and
plain to this one -- `tests/negative_control.sh linkcheck` injects exactly that case and
asserts **both** halves: `depcheck` stays green, and `linkcheck` goes red.

The zone table lives in `tests/zones.sh`, and every check that needs it sources that file
rather than restating it -- `grep -l zones.sh tests/*.sh` is the current set. Two checks that
disagreed about which file is engine would be worse than either alone.

It asks **two** questions, with a baseline each, and **both are empty**.
`tests/linkcheck.baseline` is the engine-to-shell edge and
`tests/linkcheck-platform.baseline` is the engine-to-platform edge; every host service the
engine needs -- the arena, the output sink, the parallel-for, the worker set and NUMA topology,
the tablebase prober, the NUMA network replica, the clock -- arrives through an injection seam
instead. Both expire in both directions like the other baselines, and both are meant to stay
empty: the next host dependency added to `engine/` fails the gate rather than joining a list.

The two are reported separately because they fail for different reasons: a shell edge is
protocol leaking into the chess library, a platform edge is a host service the engine reached
for directly. The symbol-level record is finer-grained than the include baseline on purpose --
a file that already includes a header has nothing new to announce when it adds a *call*, so
only symbols make that visible.

**It describes the non-LTO build**, and turning LTO off is not what it looks like. Under `-flto`
an object holds IR and its symbol table is not the one the real link resolves.

**`EXTRACXXFLAGS=-fno-lto` cannot turn it off.** `src/Makefile` interpolates `EXTRACXXFLAGS`
into `CXXFLAGS` and appends `-flto` *after* it, so the Makefile's flag is last and wins. Both
zone checks build through `COMPCXX` instead, a wrapper that drops every `-flto` argument and
passes the rest through untouched.

The two checks fail differently on LTO objects, which is worth knowing before trusting either.
`nm` reads the plugin-readable symbol table GCC writes into an LTO object, so `linkcheck.sh`
still answers correctly -- for the wrong reason. `ld` without the plugin cannot resolve those
objects at all: it warns and **exits 0**, so `enginelink.sh` would report a clean standalone
engine over a link that resolved nothing. That limit is the same one `textequal.sh` carries.

### `tests/enginelink.sh`

The strong form of the same rule: **link `engine/` alone.**

```sh
./tests/enginelink.sh
```

It compiles the tree with LTO off, takes only the engine objects, and links them with a stub
`main` and nothing else. Either every symbol resolves from another engine object or from the
language runtime, or the link fails and names what is missing. It links clean, and it names
the object count it linked in its own output.

**It is stronger than `linkcheck.sh`, which is why both exist rather than one.** The symbol-set
check intersects definitions, so it sees an edge only when some platform or shell object
*defines* the symbol; a reference to a symbol nothing in the tree defines is invisible to it
and is an outright link failure here.

**Its own limit is the inline call.** A host function defined entirely in a header is compiled
into the engine object, so it leaves nothing undefined and no link can fail on it. That edge is
`depcheck.sh`'s to catch, at the `#include` -- which is why the include check is not redundant
with the two symbol checks stacked on top of it.

`libstdc++`, libc and pthread are the language runtime, not host services, so they are allowed
to resolve. Everything else must come from `engine/` or from a seam's **default** -- and that is
what this gate is really for. A default is a claim until something links without the host that
would override it.

**It also runs.** A link resolves a symbol without ever calling it, so the link half says every
default is *reachable* and nothing about whether it works. `tests/enginelink_main.cpp` is the
host: it links against `engine/` only, registers **nothing**, and drives three depth-limited
searches through `Search::go` (`src/engine/search_go.h`), then the position after 1. e4, then
the first again, because the context is process-static and a worker that works only once leaks
state between searches.
So the arena's fallback actually allocates, the parallel-for actually clears the transposition
table inline, the clock is actually read, and the tablebase source actually answers "none
loaded".

It asserts properties rather than a node count -- a result exists, the best move is not none,
nodes are non-zero, the root is scored, and the repeat answers with a move legal in the start
position. No black move after 1. e4 is legal there, so a worker that carried its root across the
call fails it. The repeat's move is not compared with the first search's: the context keeps the
transposition table and the histories warm across calls, so the repeat searches a different
tree and may pick another move. An exact count would be a second bench signature to maintain,
and this gate is about whether the defaults run, not about what they compute.

**Then it asks for two workers, which is the one thing a default cannot fake.** Every other
default answers the same question more slowly; the worker set cannot, because fewer workers is
a different answer. The order is the point:

1. With nothing registered, `Search::go(..., 2)` must come back **empty**. The built-in
   parallel-for runs the job inline and an inline helper never returns, so attempting it would
   hang this gate rather than fail it -- and a hang is not a report.
2. Then the host registers a parallel-for backed by real threads -- a thread per dispatch, not
   a pool; the engine ships the pool and this is not it -- and asks again.

Three counters decide it, and the one that matters is that the helper **finished**. A helper
that never returns is this gate's failure mode and would show as a hang; recording that
`start_searching` returned is the only way it leaves evidence either way. The dispatch counter
is what stops a search that quietly ran one worker from satisfying every assertion about the
result -- one worker searches the position perfectly well.

Run it under ThreadSanitizer by pointing `CXX` at a wrapper that adds `-fsanitize=thread`,
which instruments the engine objects, the host and the link:

```sh
printf '#!/bin/bash\nexec g++ -fsanitize=thread "$@"\n' > /tmp/tsan-g++ && chmod +x /tmp/tsan-g++
CXX=/tmp/tsan-g++ ./tests/enginelink.sh
```

This is the only place in the tree where the concurrent search runs under a sanitizer with no
host pool: `sanitizers.yml` covers the shipped engine, where the pool is the host's.

Two constraints on the host, both of which fail quietly if broken. It is compiled from a
`tests/` directory beside `src/`, because it includes `../src/engine/...` exactly as it does in
the repo -- compiled from anywhere else those relative includes resolve somewhere else. And it
is given the net's **directory**, not a path to a net: `src/` is gitignored and accumulates nets
from older builds, so naming one from outside picks a net that will not parse against the
feature set the objects were compiled for. The engine knows its own default name.

#### Then it runs a second host, with a seam substituted

Everything above establishes that a default is reachable and works. It cannot establish that the
engine **consults the seam at all** -- a getter nothing calls would pass every check above,
because the default would simply never be reached and no assertion would notice.

`tests/seams_main.cpp` is the second host. It links against the same objects, registers a
*recognisable* implementation, and asserts the engine used it: a clock returning a scripted
reading, and an arena that tags every block it hands out.

The clock assertion is the sharp one, because `clock.h`'s claim -- *a host substitutes one
function and both views move together* -- has never had a second implementation to test it
against; `set_clock_source` has a declaration, a definition and no caller anywhere else in the
tree. The registered clock returns `1999999`, deliberately not a multiple of 1000, and the host
asserts `now_us()` is that reading **and** `now()` is `1999`. A seam where `now()` kept reading a
real clock while `now_us()` was substituted would pass every assertion about `now_us()` alone,
and would hand a replay harness a deterministic search with one wall-clock component in it. No
other gate can see it: an inline `std::chrono` call leaves no undefined symbol for `linkcheck.sh`
or the link half here, and `depcheck.sh` reads includes, which `clock.cpp` legitimately has.
`tests/negative_control.sh enginelink-seam` is that property going red -- it makes `now()` read
the steady clock directly and asserts the gate notices.

The arena is a second process rather than more cases in the first host, and the ordering
invariant is why: `arena.h` requires registration before the first allocation and forbids a swap
while a block from the previous arena is live, so asserting it means owning `main` from its first
line. A tagging arena is the only proposed check for that invariant and it works in **one
direction only** -- it catches a block that did not come from it arriving at its `free`, which is
the cross-allocator release the header warns about. The reverse, a block from it freed by
somebody else, is invisible from inside an allocator and stays invisible.

**Six of the seven seams are asserted here**, and two of them only became reachable because of
what the other four made possible. The seventh, the parallel-for, is registered by the worker-set
row to run two workers and asserted by the first host's dispatch counter above:

| seam | how it is reached |
|---|---|
| clock | the quotient assertion above, plus a counting clock across a search |
| tablebase source | `Search::go` takes a `Tablebases::Config`. A non-zero cardinality is the only way anything in-process clears Step 7's guard -- there is no root ranking on the headless path to set one -- so a depth-10 search on a three-man endgame reaches the registered prober |
| output sink | **owning the clock is what makes this deterministic.** `debug_dump` fires from `check_time` on `tick - lastInfoTime >= 1000`, a wall-clock branch, so on a real clock a short run reaches it by luck. A substituted clock stepping a second per reading reaches it every time |
| worker set | not observable during the search -- `Search::go` registers its own set for a multi-worker call -- so what is asserted is the **restore**: the host's `ctx` is back afterwards |
| arena | the tagging allocator |
| fatal | the `--abort` probe |

`OutputSink::line` is not asserted. The search reaches it only from `syzygy_extend_pv` on the
`time_abort` path, which needs a real corpus and a budget small enough to miss; the engine's
other caller is `Network::export_embedded`, through `emit_line`, which no harness here calls.

**A substituted arena must match the alignment the default guarantees**, which is 4096. Nothing
checks it -- `ASSERT_ALIGNED` is compiled out under `NDEBUG` -- so an under-aligned block is handed
to placement new and the fault arrives later inside the NNUE's aligned vector loads, with nothing
pointing back at the registration. A plain `malloc` behind a 64-byte header is the case: glibc
returns large requests page-aligned, so every single-worker search passes, and the two-worker
rebuild takes a size that comes back 16-aligned and segfaults in
`update_accumulator_refresh_cache`. `arena.h` states the contract.

`tests/negative_control.sh enginelink` plants an engine object calling a platform symbol through
a forward declaration and asserts the gate goes red. **The failure that row guards against is a
green run over a link that resolved nothing**: `ld` handed an LTO object without the plugin
prints `plugin needed to handle lto object` and still exits 0. `enginelink.sh` refuses outright
on that warning, in its build log and again in its link log, rather than reading the exit code.
