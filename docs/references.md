# References

Background for the rest of the set. Owns no source.

Links only. Anything a reader could learn from one of these does not belong in the rest of
this set -- see [writing.md](writing.md).

Audience: all developers.

## This project

- [Stockfish][stockfish] -- the repository.
  - [Wiki][sf-wiki] -- building, usage, UCI commands, terminology, for users.
  - [Regression tests][sf-regression] -- what a `Bench:` line means and how it is produced.
  - [Releases][sf-releases] -- the tagged commits and their bench numbers.
    [Stockfish 19][sf-19] is where the pawn-pair features arrived and the secondary net went. The
    network has changed since; [engine-eval.md](engine-eval.md) describes the one in the tree.
  - [Fishtest][fishtest] -- the distributed testing framework. A functional change lands
    with an SPRT result from here.
  - [Discord][sf-discord] | [Discussions][sf-discussions]

## Chess programming

- [Chess Programming Wiki][cpw] -- the domain reference.
  - [Bitboards][cpw-bb] | [Magic bitboards][cpw-magic] | [Hyperbola quintessence][cpw-hq] --
    the background for the slider paths [engine-board.md](engine-board.md) selects between,
    every one of them hyperbola quintessence inside `DualMagic`; the tree has no magic-bitboard
    and no PEXT path, whatever the struct is called.
  - [Perft results][cpw-perft] -- the counts `tests/perft.sh` asserts.
  - [Alpha-beta][cpw-ab] | [Quiescence search][cpw-qs] | [Iterative deepening][cpw-id]
  - [Late move reductions][cpw-lmr] | [Null-move pruning][cpw-null] |
    [Futility pruning][cpw-fut] | [Razoring][cpw-razor] | [ProbCut][cpw-probcut] |
    [Singular extensions][cpw-singular]
  - [Transposition table][cpw-tt] | [Zobrist hashing][cpw-zobrist] |
    [Static exchange evaluation][cpw-see]
  - [Lazy SMP][cpw-lazysmp] -- the threading model, [multithreading.md](multithreading.md).
  - [Chess960][cpw-960] -- the castling encoding `Move` carries.
- [UCI protocol specification][uci] -- the wire protocol `src/shell/uci.cpp` implements.
- [Cuckoo hashing for repetition detection][cuckoo] -- van Kervinck's algorithm, which
  `Position::upcoming_repetition` runs over a compile-time Robin Hood table in place of the
  paper's cuckoo table.

### NNUE

- [NNUE architecture and training][nnue-doc] -- the canonical description of the feature
  sets, the quantisation and the accumulator.
- [nnue-pytorch][nnue-pytorch] -- the trainer the networks come from.
- [Leela Chess Zero training data][lc0-data] -- what the networks are trained on, under the
  [ODbL][odbl].
- [NNUE, Chess Programming Wiki][cpw-nnue] -- the accumulator, the incremental update and the
  refresh cache the `AccumulatorCaches` comment calls Finny tables.

### Syzygy tablebases

- [Syzygy tablebases][syzygy] -- the format and the probing rules.
- [syzygy1/tb][syzygy-gen] -- Ronald de Man's generator, the reference implementation of the
  format `src/platform/syzygy/tbprobe.cpp` reads. Its `README.md` is where the block, pairs
  and DTZ-map layouts are described by their author.
- [Tablebase generation and the fifty-move rule][cpw-fifty] -- why cursed wins and blessed
  losses exist.
- [`madvise(2)`][madvise] -- `MADV_RANDOM`, which `TBFile::map` sets so a table is paged in
  on demand rather than read through. The same page covers the `MADV_HUGEPAGE` below.

## C++

The engine compiles at `-std=c++17`. The universal binary's own objects do not: the sources
under `src/universal/` are built at `-std=c++20`, and the embed object adds
`-Wno-c++26-extensions` because `#embed` is a C++26 feature used as an extension. Read the
standard that matches the translation unit.

- [cppreference][cppref] -- the day-to-day lookup, with per-revision notes.
- [C++ working draft, HTML][cxx-draft] -- a clause by its stable name, `[basic.life]`. It is the
  NEXT standard's text, ahead of both documents below, so conformance is read from those.
- [C++17 working draft, N4659][n4659] -- the standard the engine compiles at.
- [C++20 working draft, N4861][n4861] -- what the universal binary's objects compile at.
- [P1967, `#embed`][p1967] -- the proposal, adopted for C++26 and accepted by both compilers
  as an extension today. `__has_embed` is what `nnue_embed.cpp` tests before using it.
- [WG14 N3017, `#embed` in C23][n3017] -- where the directive was standardised first, which
  is why the compilers had it before C++ adopted it.
- [C++ Core Guidelines][core-guidelines] -- the reference for the conventions this codebase
  mostly follows. No gate checks them, so a deviation is known to be deliberate only where a
  page says so; the single-argument constructors [type-design.md](type-design.md) lists
  without `explicit` are one that is not.
- [GCC C++ status][gcc-cxx] | [Clang C++ status][clang-cxx] -- which features each compiler
  in the matrix actually implements.
- [GCC releases][gcc-releases] | [LLVM releases][llvm-releases] -- each release's changes, to
  read before a workflow's compiler moves. One is live here: from GCC 16 a `g++` given no `-std`
  compiles gnu++20, so a probe that omits the flag is not testing the engine's dialect.
- [Compiler Explorer][godbolt] -- for checking what a change compiles to before measuring it.

### Build, Makefile and toolchain

Background for the build described in [tooling-ci.md](tooling-ci.md) and for any change
to `src/Makefile`.

- [GNU Make manual][gnu-make] -- the reference. `src/Makefile` uses conditional assignment,
  target-specific variables, a recursive sub-make for the universal binary, and
  `$(shell ...)` for the build stamp; all four are in here.
- [Makefile conventions][gnu-conventions] -- the GNU standard for target names and variable
  usage that `install`, `clean` and `strip` follow.
- [GCC optimize options][gcc-optimize] | [Clang command-line reference][clang-cli] -- what
  each flag in `CXXFLAGS` does.
- [GCC instrumentation options][gcc-instrument] -- `-fprofile-generate` and
  `-fprofile-use`, which `profile-build` drives.
- [Clang profile-guided optimization][clang-pgo] -- the same for the clang lane, including
  `llvm-profdata merge`.
- [Reproducible builds][repro-builds] -- why a build stamp makes two builds of one commit
  differ, which `tests/textequal.sh` has to neutralise.

## Architecture

Background for [architecture.md](architecture.md).

- [Parnas, "On the Criteria To Be Used in Decomposing Systems into Modules"][parnas] -- a
  module is a decision hidden from the rest, not a step of the program. Each seam hides one:
  which host the engine runs in.
- Lakos, *Large-Scale C++ Software Design* (1996) and *Large-Scale C++ Volume I* (2019) --
  physical design: a dependency is what the include graph and the linker see, whatever the
  classes say. `tests/depcheck.sh` reads the first and `tests/linkcheck.sh` the second.
- [Seemann, "Composition Root"][comp-root] -- one place that may name every implementation and
  that nothing names, which is `src/shell/engine.cpp`.
- [Kladov, "ARCHITECTURE.md"][arch-md] -- a map answering where a thing lives, holding only what
  seldom changes.

## Type design

Background for [type-design.md](type-design.md).

- [Harper, *Practical Foundations for Programming Languages*][pfpl] -- a type is a set of
  values and membership is construction, which is the frame that page assumes.
- [Harper, "Boolean Blindness"][boolblind] -- *"There is no information carried by a Boolean
  beyond its value, and that's the rub."* The post attributes the consequence to Conor
  McBride: to make use of a Boolean you have to know its provenance so that you can know what
  it means. The argument for `NodeType` being an enum rather than two flags, and against the
  `cutNode` parameter beside it.
- [Kennedy, "Types for Units-of-Measure"][kennedy] -- unit polymorphism: a function generic
  in the unit it returns. That is the property a `Depth` type would need, and cannot have in
  C++, which is why `using Depth = int` is correct here.
- [Stroustrup, "Foundations of C++"][zero-overhead] -- the zero-overhead principle, carried
  as the claim that the measured cost rule qualifies rather than as one this codebase relies
  on.
- [Parent, "Better Code: Runtime Polymorphism"][parent] -- on inheritance versus value
  semantics, background for `SearchManager` in `src/engine/search.h` being one concrete class
  rather than a hierarchy.

## Codegen, LTO and measurement

Background for [tooling-ci.md](tooling-ci.md) and for any change measured with the
perf gates.

- [LLVM link-time optimization][llvm-lto] | [ThinLTO][thinlto] -- what LTO does across a
  translation-unit boundary and under what budget, which is why `tests/textequal.sh` must
  disable it to compare per-symbol.
- [LLVM auto-vectorization][llvm-vec] -- the loop and SLP vectorizers and the `-Rpass`
  remarks that report them.
- [GCC common function attributes][gcc-attr] | [Clang attribute reference][clang-attr] --
  what `always_inline`, `noinline` and `aligned` are and are not a request for.
- [Intel intrinsics guide][intel-intrinsics] -- the lookup for the per-ISA kernels in
  `src/engine/nnue/simd.h`.
- [Agner Fog's optimisation manuals][agner] -- five manuals, and which one answers a question
  matters. *The microarchitecture of Intel, AMD and VIA CPUs* has the **store forwarding**,
  **branch prediction** and **cache geometry** sections per generation, which is what prices a
  write-then-read pair or a removed branch; *Instruction tables* gives µop count, latency and
  reciprocal throughput for one instruction on one named part; *Optimizing software in C++*
  carries the source-level rules. *Calling conventions* gives the register each argument
  travels in -- six integer registers on x86-64 Linux, so a seventh argument costs a stack
  slot -- and its table 6 says which objects travel in registers at all: one with a
  non-trivial copy constructor or destructor goes as a pointer to a temporary copy, so a
  wrapper is free to pass, as [type-design.md](type-design.md) assumes, only while both
  stay trivial. *Optimizing subroutines in assembly language* tunes hand-written kernels; every
  `asm` statement in this tree is one instruction or an empty optimisation barrier, apart from
  the directives `src/incbin/incbin.h` embeds the net with. The general results this tree uses
  are in [performance.md](performance.md); the per-generation tables are not copied
  anywhere, because they change every generation.
- [uops.info][uops] -- measured latency, throughput and port use, searched by instruction: the
  second source to read before arguing from one row of Agner's tables.
- [llvm-mca][llvm-mca] -- port pressure and throughput of one block, computed. It models no
  cache hierarchy, no front end and no branch prediction, so it cannot price a table or a branch.
- [Bakhvalov, *Performance Analysis and Tuning on Modern CPUs*][perf-book] -- the top-down
  method, for turning the counters `tests/perfcounters.sh` prints into a named bottleneck.
- [Mytkowicz et al., "Producing Wrong Data Without Doing Anything Obviously Wrong!"][wrong-data]
  -- link order and the size of the environment can each move a timing by more than the change under
  test. The case for a grid of compilers and build modes over one cell of it.
- [Lemire, "Same instructions, different speed: code placement"][placement] -- that effect
  isolated: three instructions, twice the time when the loop crosses a page. `textequal.sh` can be
  green and a clock still move.
- [Lemire, "The x86-64 levels do not match the hardware"][x86-levels] -- the psABI levels leave
  out instructions every part at that level has. An `ARCH` here names a feature set, not a level.
- [What every programmer should know about memory][drepper] -- cache lines and data layout,
  the background for the 32-byte transposition cluster.
- [Callgrind manual][callgrind] -- the instrument `tests/perfbudget.sh`,
  `tests/fingerprint.sh` and `tests/perfdecomp.sh` drive, including what it simulates and what
  it does not. The **cache and branch simulators** and the **output-file format** are the two
  sections `perfdecomp.sh` depends on: name-compression ids are defined on first appearance,
  and the cost line after `calls=` is the callee's inclusive cost.
- [`perf_event_open(2)`][perfevent] -- the interface `tests/perf_counters.cpp` uses instead of
  the `perf` CLI. `read_format`, `PERF_FORMAT_TOTAL_TIME_ENABLED/RUNNING` and
  `perf_event_paranoid` are the three parts that decide whether a reading is trustworthy.
- [Linux perf wiki][perfwiki] -- what each `PERF_COUNT_HW_*` event actually counts on which
  microarchitecture, and why a cache-miss counter is not portable between them.
- [Valgrind manual][valgrind] | [Memcheck][memcheck] | [Helgrind][helgrind] -- the
  sanitizer workflow's valgrind shards run Memcheck, the `valgrind-thread` ones with
  `--fair-sched=try` (`tests/testing.py`); no lane runs Helgrind.
- [ThreadSanitizer][tsan] | [UndefinedBehaviorSanitizer][ubsan] -- what the TSan and UBSan
  lanes of `sanitizers.yml` actually detect. `tests/fuzzsearch.sh` and `tests/malformed.sh`
  also run the engine under UBSan; `fuzzsearch.sh` is the only one that reaches it with no
  host registered.
- [Transparent hugepages][thp] -- what `MADV_HUGEPAGE` requires, used by the transposition
  table allocation.

## Gates, lanes and testing

Background for the gates in [tooling-ci.md](tooling-ci.md).

- [libFuzzer][libfuzzer] -- the in-process, coverage-guided engine behind
  `tests/fuzzsearch.sh`. The flag reference is where `-print_funcs`, `-max_total_time` and the
  corpus arguments are defined. It is maintained for bug fixes only and takes no new features.
- [Kladov, "Finding Bugs"][finding-bugs] -- a bug the fuzzer missed is a defect in the fuzzer,
  and a generated input is worth what its oracle is worth.
- [How SQLite Is Tested][sqlite-testing] -- malformed files, failed allocations and I/O errors
  each driven by a harness of its own, the shape of `tests/malformed.sh`.
- [OSS-Fuzz / CIFuzz][cifuzz] -- the reference model for fuzzing in CI: minutes per change,
  hours on a schedule, and a corpus carried between runs.
- [AddressSanitizer][asan] -- compiled into `tests/fuzzsearch.sh`'s harness and into
  `tests/malformed.sh`'s engine, which are the two places the engine runs under it.
  `sanitizers.yml` runs no ASan lane, so neither is reached by the sanitizer workflow.
- [GitHub Actions workflow syntax][gha-syntax] -- triggers, `workflow_call`, and job
  dependencies. A workflow that declares only `workflow_call` and that nothing calls cannot
  run, which is what `tests/lanecheck.sh` checks.
- [GitHub Actions: reusing workflows][gha-reuse] -- the `uses:` mechanism the umbrella
  workflow invokes each lane through.
- [GitHub Actions: workflow dependency lockfiles][gha-lock] -- what `actions.lock` records and
  what the runner refuses. It pins actions, transitive ones included, and no reusable workflow;
  [locking a workflow's dependencies][gha-lock-howto] is the procedure.
- [GitHub Actions: secure use][gha-secure] -- token permissions, untrusted input and third-party
  actions. [zizmor's audits][zizmor] are the same rules as `docs.yml` checks them, one page per
  finding, to read before `.github/zizmor.yml` gains an exception.
- [fastchess][fastchess] -- the match runner `games.yml` and `tests/match.sh` both drive, at
  the same pinned revision. Its output is where the Elo and the error bar beside it come from.
- [Sequential probability ratio test][sprt] -- the statistical test fishtest runs. An SPRT
  result is what a functional change ships with.
- [Mutation testing][mutation-testing] -- the discipline `tests/negative_control.sh`
  implements: a gate is credited only when a deliberate defect makes it fail.
  [Petrović et al., "Practical Mutation Testing at Scale"][mutation-scale] is the case for
  planting few mutants, chosen and only in changed code, over mutating a whole tree.
- [Metamorphic testing][metamorphic] -- the frame for the differential gates, which compare
  two builds rather than asserting an expected value.
- [Bash pitfalls][bash-pitfalls] -- the reference for the shell traps the gates hit:
  `set -o pipefail` interacting with `grep -q`, and `$?` after a pipeline reporting the last
  command's status.
- [ShellCheck][shellcheck] -- for anything added under `tests/`.

## Licensing

- [GNU GPL v3][gpl3] -- see [`../Copying.txt`](../Copying.txt) and
  [`../AUTHORS`](../AUTHORS).
- [ODbL][odbl] -- the licence on the network training data.

[agner]:            https://www.agner.org/optimize/
[arch-md]:          https://matklad.github.io/2021/02/06/ARCHITECTURE.md.html
[asan]:             https://clang.llvm.org/docs/AddressSanitizer.html
[bash-pitfalls]:    https://mywiki.wooledge.org/BashPitfalls
[callgrind]:        https://valgrind.org/docs/manual/cl-manual.html
[cifuzz]:           https://google.github.io/oss-fuzz/getting-started/continuous-integration/
[perfevent]: https://man7.org/linux/man-pages/man2/perf_event_open.2.html
[perfwiki]: https://perfwiki.github.io/main/
[clang-attr]:       https://clang.llvm.org/docs/AttributeReference.html
[clang-cli]:        https://clang.llvm.org/docs/ClangCommandLineReference.html
[clang-cxx]:        https://clang.llvm.org/cxx_status.html
[clang-pgo]:        https://clang.llvm.org/docs/UsersManual.html#profile-guided-optimization
[comp-root]:        https://blog.ploeh.dk/2011/07/28/CompositionRoot/
[core-guidelines]:  https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines
[cppref]:           https://en.cppreference.com/cpp
[cpw]:              https://www.chessprogramming.org/Main_Page
[cpw-960]:          https://www.chessprogramming.org/Chess960
[cpw-ab]:           https://www.chessprogramming.org/Alpha-Beta
[cpw-bb]:           https://www.chessprogramming.org/Bitboards
[cpw-fifty]:        https://www.chessprogramming.org/Fifty-move_Rule
[cpw-fut]:          https://www.chessprogramming.org/Futility_Pruning
[cpw-hq]:           https://www.chessprogramming.org/Hyperbola_Quintessence
[cpw-id]:           https://www.chessprogramming.org/Iterative_Deepening
[cpw-lazysmp]:      https://www.chessprogramming.org/Lazy_SMP
[cpw-lmr]:          https://www.chessprogramming.org/Late_Move_Reductions
[cpw-magic]:        https://www.chessprogramming.org/Magic_Bitboards
[cpw-nnue]:         https://www.chessprogramming.org/NNUE
[cpw-null]:         https://www.chessprogramming.org/Null_Move_Pruning
[cpw-perft]:        https://www.chessprogramming.org/Perft_Results
[cpw-probcut]:      https://www.chessprogramming.org/ProbCut
[cpw-qs]:           https://www.chessprogramming.org/Quiescence_Search
[cpw-razor]:        https://www.chessprogramming.org/Razoring
[cpw-see]:          https://www.chessprogramming.org/Static_Exchange_Evaluation
[cpw-singular]:     https://www.chessprogramming.org/Singular_Extensions
[cpw-tt]:           https://www.chessprogramming.org/Transposition_Table
[cpw-zobrist]:      https://www.chessprogramming.org/Zobrist_Hashing
[cuckoo]:           https://web.archive.org/web/20201107002606/https://marcelk.net/2013-04-06/paper/upcoming-rep-v2.pdf
[cxx-draft]:        https://eel.is/c++draft/
[drepper]:          https://www.akkadia.org/drepper/cpumemory.pdf
[fastchess]:        https://github.com/Disservin/fastchess
[finding-bugs]:     https://matklad.github.io/2026/09/19/finding-bugs.html
[fishtest]:         https://tests.stockfishchess.org/tests
[gcc-attr]:         https://gcc.gnu.org/onlinedocs/gcc/Common-Function-Attributes.html
[gcc-cxx]:          https://gcc.gnu.org/projects/cxx-status.html
[gcc-instrument]:   https://gcc.gnu.org/onlinedocs/gcc/Instrumentation-Options.html
[gcc-optimize]:     https://gcc.gnu.org/onlinedocs/gcc/Optimize-Options.html
[gcc-releases]:     https://gcc.gnu.org/releases.html
[gha-lock]:         https://docs.github.com/en/actions/concepts/security/workflow-dependency-lockfiles
[gha-lock-howto]:   https://docs.github.com/en/actions/how-tos/secure-your-work/lock-workflow-dependencies
[gha-reuse]:        https://docs.github.com/en/actions/how-tos/reuse-automations/reuse-workflows
[gha-secure]:       https://docs.github.com/en/actions/reference/security/secure-use
[gha-syntax]:       https://docs.github.com/en/actions/reference/workflows-and-actions/workflow-syntax
[gnu-conventions]:  https://www.gnu.org/prep/standards/html_node/Makefile-Conventions.html
[gnu-make]:         https://www.gnu.org/software/make/manual/make.html
[godbolt]:          https://godbolt.org/
[gpl3]:             https://www.gnu.org/licenses/gpl-3.0.html
[helgrind]:         https://valgrind.org/docs/manual/hg-manual.html
[intel-intrinsics]: https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html
[kennedy]:          https://doi.org/10.1007/978-3-642-17685-2_8
[lc0-data]:         https://storage.lczero.org/files/training_data
[libfuzzer]:        https://llvm.org/docs/LibFuzzer.html
[llvm-lto]:         https://llvm.org/docs/LinkTimeOptimization.html
[llvm-mca]:         https://llvm.org/docs/CommandGuide/llvm-mca.html
[llvm-releases]:    https://releases.llvm.org/
[llvm-vec]:         https://llvm.org/docs/Vectorizers.html
[madvise]:          https://man7.org/linux/man-pages/man2/madvise.2.html
[memcheck]:         https://valgrind.org/docs/manual/mc-manual.html
[metamorphic]:      https://en.wikipedia.org/wiki/Metamorphic_testing
[mutation-scale]:   https://arxiv.org/abs/2102.11378
[mutation-testing]: https://en.wikipedia.org/wiki/Mutation_testing
[n4659]:            https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2017/n4659.pdf
[n4861]:            https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2020/n4861.pdf
[p1967]:            https://wg21.link/p1967
[n3017]:            https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3017.htm
[nnue-doc]:         https://github.com/official-stockfish/nnue-pytorch/blob/master/docs/nnue.md
[nnue-pytorch]:     https://github.com/official-stockfish/nnue-pytorch
[odbl]:             https://opendatacommons.org/licenses/odbl/odbl-10.txt
[parent]:           https://sean-parent.stlab.cc/papers-and-presentations/
[parnas]:           https://doi.org/10.1145/361598.361623
[perf-book]:        https://github.com/dendibakh/perf-book
[pfpl]:             https://www.cs.cmu.edu/~rwh/pfpl.html
[boolblind]:        https://existentialtype.wordpress.com/2011/03/15/boolean-blindness/
[placement]:        https://lemire.me/blog/2026/12/08/same-instructions-different-speed-code-placement/
[repro-builds]:     https://reproducible-builds.org/docs/
[sf-19]:            https://stockfishchess.org/blog/2026/stockfish-19/
[sf-discord]:       https://discord.gg/GWDRS3kU6R
[sf-discussions]:   https://github.com/official-stockfish/Stockfish/discussions
[sf-regression]:    https://github.com/official-stockfish/Stockfish/wiki/Regression-Tests
[sf-releases]:      https://github.com/official-stockfish/Stockfish/releases
[sf-wiki]:          https://github.com/official-stockfish/Stockfish/wiki
[shellcheck]:       https://www.shellcheck.net/
[sprt]:             https://en.wikipedia.org/wiki/Sequential_probability_ratio_test
[sqlite-testing]:   https://www.sqlite.org/testing.html
[stockfish]:        https://github.com/official-stockfish/Stockfish
[syzygy]:           https://www.chessprogramming.org/Syzygy_Bases
[syzygy-gen]:       https://github.com/syzygy1/tb
[thinlto]:          https://clang.llvm.org/docs/ThinLTO.html
[thp]:              https://docs.kernel.org/admin-guide/mm/transhuge.html
[tsan]:             https://clang.llvm.org/docs/ThreadSanitizer.html
[ubsan]:            https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html
[uci]:              https://backscattering.de/chess/uci/
[uops]:             https://uops.info/
[valgrind]:         https://valgrind.org/docs/manual/manual.html
[wrong-data]:       https://doi.org/10.1145/1508244.1508275
[x86-levels]:       https://lemire.me/blog/2026/12/09/the-x86-64-levels-do-not-match-the-hardware/
[zero-overhead]:    https://www.stroustrup.com/ETAPS-corrected-draft.pdf
[zizmor]:           https://docs.zizmor.sh/audits/
