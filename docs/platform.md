# The platform layer

`src/platform/memory.h`, `src/platform/memory.cpp`, `src/platform/numa.h`,
`src/platform/numa.cpp`, `src/platform/numa_shared.h`, `src/platform/shm.h`,
`src/platform/shm_unix.h`, `src/platform/thread_native.h`, `src/universal/`.

Everything the engine needs from the operating system: aligned and large-page allocation, CPU
topology and thread binding, cross-process shared memory, native threads with a chosen stack
size, and runtime ISA dispatch.

Why a `Search::Worker` takes a `HistoryBankIndex` rather than a topology handle, and what the
search sees of any of it, is [multithreading.md](multithreading.md)'s.

Audience: anyone porting to a new OS, or changing threading, allocation or the build's
dispatch.

## Where to look

| question | file | symbol |
|---|---|---|
| how the engine asks for memory | `src/engine/arena.h` | `Arena`, `arena_alloc`, `arena_free` |
| what fills that in for a hosted engine | `src/shell/engine.cpp` | `Engine::ArenaInstallerTag` |
| what actually calls the OS | `src/platform/memory.cpp` | `aligned_large_pages_alloc_with_hint` |
| which CPUs are on which node | `src/platform/numa.cpp` | `NumaConfig::from_system` |
| whether to bind at all, and where | `src/platform/numa.cpp` | `suggests_binding_threads`, `distribute_threads_among_numa_nodes` |
| one copy per node | `src/platform/numa.h` | `NumaReplicated`, `LazyNumaReplicated` |
| one copy per machine | `src/platform/numa_shared.h`, `src/platform/shm.h` | `LazyNumaReplicatedSystemWide`, `SystemWideSharedConstant` |
| the POSIX segment, the socket, the temp root | `src/platform/shm_unix.h` | `UniqueFd`, `InitLock`, `TempRoot` |
| a thread with a stack the search fits in | `src/platform/thread_native.h` | `NativeThread` |
| which ISA tier this CPU runs | `src/universal/entry_x86.cpp` | `dispatch` |

It is the largest per-platform surface in the tree and the one `bench` exercises least: a
single-threaded run on one node allocates, reads the topology, spawns one search thread and, on
Linux, creates the network's shared-memory segment with no peer to serve, and it binds no thread,
replicates across no node and attaches to no other process's segment. `numa.h` alone is
the largest header in `src/`, and `shm.h` plus `shm_unix.h` come to more again:

```sh
wc -l $(git ls-files 'src/platform/*.h' 'src/platform/*.cpp') | sort -n
```

## `memory.cpp` -- allocation

Three things the engine needs that `new` does not give:

| function | what it guarantees |
|---|---|
| `std_aligned_alloc` / `std_aligned_free` | alignment the NNUE vector kernels require |
| `aligned_large_pages_alloc` | the same, backed by huge pages where the OS offers them |
| `aligned_large_pages_alloc_with_hint(size, hugePageHint)` | the caller says whether huge pages are worth requesting |

`HugePageSize` in `memory.h` is `usize(1) << 30` -- one gigabyte -- and it is the platform's
own copy of a number the engine also needs. `TranspositionTable::resize` passes the hint only
when the table is at least eight huge pages per NUMA node, so a small table does not reserve
gigabyte pages it cannot fill and cause memory oversubscription. **It reads the size from
`arena().hugePageBytes`, not from here**: the page size is a fact about the machine and belongs
to the seam, while how many pages per node are worth asking for is a property of the table and
stays in `tt.cpp`.

```sh
grep -n 'hugePageHint' src/engine/tt.cpp
```

**The engine does not call these.** It allocates through `src/engine/arena.h`, whose `Arena`
struct carries three function pointers and one number:

| member | filled by a host with | when nothing is registered |
|---|---|---|
| `alloc` | `aligned_large_pages_alloc` | plain aligned allocation |
| `alloc_hinted` | `aligned_large_pages_alloc_with_hint` | the same, hint ignored |
| `free` | `aligned_large_pages_free` | the matching plain free |
| `hugePageBytes` | `HugePageSize` | `DefaultHugePageBytes`, the same value |

`hugePageBytes` has a **default member initialiser** because every registration site uses
braced aggregate initialisation, so a host that forgets the field would otherwise register
zero -- and zero is not a small huge page, it is a comparison that is true for every size, so
the hint would be set on every allocation and the run would still produce a number. `set_arena`
asserts the field non-zero, which refuses a zero in a debug build and in no other.

Every allocation goes through the free functions `arena_alloc`, `arena_alloc_hinted` and
`arena_free`, never through `arena()` directly, because those three maintain
`arena_live_blocks()` -- the count `set_arena` checks before it swaps an allocator out. That
counter is updated only under `!NDEBUG`, so **the shipped build has nothing watching the one
failure on this seam that reports nothing at all**: a block taken from one allocator and
released by another is heap corruption with no diagnostic.

A host owes 4096-byte alignment from `alloc` and `alloc_hinted`. Nothing checks it:
`ASSERT_ALIGNED` is compiled out under `NDEBUG`, and an under-aligned block faults later inside
the NNUE's aligned vector loads with nothing pointing back at the registration.

Unregistered, the arena falls back to plain aligned allocation, which is why
`tests/enginelink.sh` can link and run the engine with no platform object at all.

The installer is the **first member declared** in `Engine`, and that position is the whole
guarantee: it runs before the transposition table or any history bank exists.
`ThreadPool threads` is declared **last** for the mirror of the same reason -- reverse
declaration order destroys the workers before the members they hold references into. Both ends
live in `src/shell/engine.h`, not in the constructor's initialiser list, which decides nothing
here.

```sh
grep -n 'arenaInstaller\|ThreadPool threads' src/shell/engine.h
```

Large pages need privilege on Windows (`OpenProcessToken`, `LookupPrivilegeValueA`, resolved
as function pointers) and `MADV_HUGEPAGE` on Linux. `has_large_pages()` answers whether they are
available -- on Windows by trying one 2 MB allocation, on Linux by whether `MADV_HUGEPAGE` was
defined at compile time, which says nothing about whether the kernel grants one. The engine runs
either way.

`memory_deleter` and `memory_allocator` are the templates that pair a custom allocator with a
`unique_ptr`, so an aligned block is freed by the function that allocated it. They live in
`src/engine/arena.h`, not here, because they are pure pointer arithmetic with no OS in them;
`memory.h` builds `LargePagePtr` and `AlignedPtr` from them, and `arena.h` builds `ArenaPtr`.
**Crossing the two is heap corruption with no diagnostic** -- `ArenaPtr` releases through
`arena_free`, `LargePagePtr` bakes `aligned_large_pages_free` into every instantiation -- which
is why the pairing is in the type rather than in a convention.

## `numa.h`, `numa.cpp` -- topology, binding and replication

The split between header and unit is by **who instantiates what**, not by how hot the code is.
`NumaConfig`'s whole construction path is in the `.cpp`: both constructors,
`add_cpu_to_node`, `add_cpu_range_to_node`, `remove_empty_numa_nodes`, and the two member
templates that walk sysfs and the L3 topology. The rule that lets a member template move is
worth stating exactly, because the obvious reading of "template-bound" gets it wrong:

> A template must be visible where it is **instantiated**, not everywhere its class is named.

`from_system_numa` and `try_get_l3_aware_config` are instantiated at exactly one place --
`NumaConfig::from_system`, in `numa.cpp` -- so they compile in the unit they moved into and the
compiler sees the same code in the same place.

What genuinely cannot follow is instantiated by consumers: `execute_on_numa_node`, which
`thread.cpp` calls with two different callables, and the class templates `NumaReplicated<T>` and
`LazyNumaReplicated<T>`. Nothing in `src/` or `tests/` instantiates either of those two, so no
build compiles their member bodies. The one-line accessors stay too, for the ordinary reason -- a
call is worse than an inline body for `num_cpus()`.

**The namespace-scope affinity read must be one copy per program, and the keyword that decides
that is the one it is missing:**

```
inline const auto STARTUP_PROCESSOR_AFFINITY = get_process_affinity();
```

`static` at namespace scope is internal linkage and it wins over `inline`, so writing
`inline static const` here gives every translation unit that sees the header its own copy and
its own dynamic initialiser. Each of those runs `get_process_affinity()`, which `CPU_ALLOC`s a
mask for `MaxNumCpus = 1024 * 64` processors, calls `sched_getaffinity`, and loops
`CPU_ISSET_S` over all of them -- at process startup, before anything the engine does. An
`inline` const variable does not get internal linkage from its constness, so without the
`static` there is one copy and one initialiser. The symbol is a single weak `W` rather than a
local `b` in every object that included the header:

```sh
cd src && for o in *.o; do nm -C "$o" 2>/dev/null | grep -q get_process_affinity && echo "$o"; done
./tests/perfbudget.sh --comp gcc <base> <head>   # read the startup column, not the search one
```

### Discovering the topology

`NumaConfig::from_system(policy, respectProcessAffinity)` builds the map of which CPUs belong
to which node; `respectProcessAffinity` defaults to true. The policy is a
`std::variant<SystemNumaPolicy, L3DomainsPolicy, BundledL3Policy>`:

| policy | grouping |
|---|---|
| `SystemNumaPolicy` | the nodes the OS reports |
| `L3DomainsPolicy` | one domain per L3 cache |
| `BundledL3Policy` | L3 domains bundled until each reaches `bundleSize` |

L3 grouping exists because the OS's idea of a node is not always the boundary that matters:
on a CPU where several L3 domains sit inside one reported node, treating each L3 as a domain
places threads closer to the memory they touch.

`respectProcessAffinity` makes the config honour an affinity mask set before the engine
started, so a harness pinning the process to a subset is not overridden. The startup mask is
captured once, at namespace scope, before anything can change it.

Windows needs two `readCacheMembers` overloads, chosen by whether the SDK's cache-info struct
has a `Cache.GroupCount` field. The `HasGroupCount` SFINAE trait is what picks, rather than a
version macro, so one source tree builds against either SDK -- and the older layout is still
handled at runtime, because Windows 10 reports a `GroupCount` of zero and the newer overload
clamps it to one.

**`add_cpu_to_node` and `add_cpu_range_to_node` are `[[nodiscard]]`.** They return false when
the CPU is already present and leave the structure unmodified. `NumaConfig::from_string` reads the
answer and refuses a policy string naming a CPU twice, as it refuses one naming a CPU the
`SystemNumaPolicy` topology does not have; every other caller discards it, each for a
different reason: a system enumeration that cannot repeat an index, a merge over disjoint domains,
an empty config nothing can collide with. `[[nodiscard]]` is what forces each site to write
`(void)` and say which reason applies, so a new caller cannot inherit the silence.

```sh
grep -n '(void) .*add_cpu' src/platform/numa.cpp
```

### Binding threads

`suggests_binding_threads(numThreads)` decides *whether* to bind at all and
`distribute_threads_among_numa_nodes(numThreads)` then decides *which* node each thread gets.
Two answers are fixed rather than derived: a user-set affinity that disagrees with the OS
always binds (`customAffinity`), and **a single thread never does** -- there is nothing to
distribute. The cost of not binding is stated in the same function: unbound threads can only
use the replica on the first node, so the engine takes the hit whenever the OS schedules
elsewhere.

`NumaReplicatedAccessToken` is what a **`Thread`** holds to read the copy of a replicated
object belonging to its own node. The `Search::Worker` it drives does not hold one and never
sees the type: `thread.cpp` reduces the token to a `HistoryBankIndex` at construction --
explicitly, since the scoped enum admits no other way -- and `Thread::numa_access_token()` is
what reads it back for `ensure_network_replicated`. The engine indexes its history map; the
host owns the topology.

### Replication

Three shapes, differing in when the copy is made:

| class | copies |
|---|---|
| `NumaReplicated<T>` | one copy per node, eagerly |
| `LazyNumaReplicated<T>` | one copy per node, on first access from that node |
| `LazyNumaReplicatedSystemWide<T>` | the same, in shared memory so other processes attach instead of copying |

The subject is the NNUE network, and only the third shape holds it: `Engine::network` is a
`LazyNumaReplicatedSystemWide<Network>`, and the first two have no instantiation in the tree. A
thread evaluating against a network resident on another socket pays cross-node latency on every
leaf, which is most of what the engine does. Lazy replication means a single-socket machine pays
for one copy.

`NumaReplicationContext` owns the `NumaConfig` and the set of replicated objects, and calls each
one's `on_numa_config_changed` when the config is replaced; `NumaReplicatedBase` is the
non-template base it tracks them through. `NumaReplicated` and `LazyNumaReplicated` both take that
context by `explicit` constructor: a handle is not a thing that should silently become an owner.

## `shm.h`, `shm_unix.h` -- cross-process sharing

`LazyNumaReplicatedSystemWide` is backed by `SystemWideSharedConstant<T>`, which is where
`shm.h` enters. Several engine processes on one machine -- which is what a test harness
runs -- would otherwise each load their own copy of the network.

`SharedMemoryBackend<T>` is defined three times over, one per `#if` arm: Windows, POSIX under
`USE_UNIX_SHM`, and a dummy whose `is_valid()` is always false, so a platform with no shared
memory compiles and simply does not share. `SharedMemoryBackendFallback<T>` is a fourth type
and a different thing -- it allocates a local large-page copy, and it is what
`SystemWideSharedConstant<T>` falls back to when the real backend reports invalid.

```sh
grep -n 'class SharedMemoryBackend\|^#if\|^#elif\|^#else' src/platform/shm.h
```

`SystemWideSharedConstant<T>` static-asserts `T` trivially destructible and trivially
copy/move-constructible: the object lives in a segment another process may outlive, so nobody
can run its destructor and it must contain no pointer into the process that wrote it.

The segment is named from a content identifier, a NUMA discriminator and `getExecutablePathHash()`:
two different builds must not attach to each other's segment, and the executable's path is what
distinguishes them. The identifier depends on where the net came from:

- **The embedded net** is identified by its file name, `engine_version_info()` and `ARCH`, known
  before anything is loaded, so a second process attaches without reading the net at all.
- **A net from a file** is identified by a hash of its content, taken after it is loaded.

The first form trusts the version string to change when the stored layout does. Rebuild at the same
path with a different layout and the same version string -- two uncommitted edits on one commit --
while an engine of the previous build still runs, and the new one attaches to the old bytes. Stop the
old engine first.

`shm_unix.h` carries the POSIX implementation:

- `UniqueFd` is a move-only file-descriptor owner. Every `open` in this file goes through it,
  because a leaked descriptor in a process that spawns threads is not recoverable.
- `InitLock` serialises creation with a lock file, so two processes starting simultaneously do
  not both create the segment.
- One process acts as **server** and holds the segment; others attach as clients. The server
  runs a thread to serve them, which is why `SIGPIPE` has to be handled: a client disappearing
  mid-write would otherwise kill the server process.
- `memfd_create` is used where the headers define `MFD_CLOEXEC`, decided at compile time; elsewhere
  a `mkstemp` file in the per-user root, unlinked at once, stands in. Either failing at run time
  makes `open` return false, and the constant falls back to a local copy.
- On Linux the creator collapses the mapping into huge pages with `MADV_COLLAPSE` **before** it
  writes the network, touching one byte per 2 MiB first because an empty range cannot be collapsed.
  Collapsing afterwards faults in every small page and then copies it.

**Where the per-user root lives is an environment question, not a constant.** `TempRoot`
proposes `<base>/stockfish-<uid>` at mode 0700 and reads the base from `XDG_RUNTIME_DIR`, then
`TMPDIR`, then `/tmp`. The first is per-user, 0700 and tmpfs by construction, which is what this
wants; the second is what a container or a hardened host sets when `/tmp` is not writable, or is
mounted per-user so that two engines see different directories under one name. Absolute paths
only, and whichever base wins the directory is still `lstat`'d for owner and mode -- an
attacker-controlled `TMPDIR` is a directory like any other, and a root that fails the check is
refused rather than used.

**Peers that disagree about the environment do not meet**, and that is the intended behaviour:
they land in different roots, find no peer, and each map their own copy, which is the no-sharing
path the code already takes when it is first to start. Picking a root one process can reach and
another cannot write would be the fault.

**The `.sock` litter is self-limiting.** `cleanup_at_exit` runs on a normal exit only -- taking
its mutex in a signal handler is not async-signal-safe -- so a Ctrl-C leaves the socket behind.
The next process reaps it: `try_receive_memfd` unlinks any socket whose `connect` returns
`ECONNREFUSED` or `ENOENT`. A connect to a socket with no listener is refused immediately, so
reaping on the next start costs nothing measurable even against thousands of stale sockets --
the one-second timeouts on that path are `SO_SNDTIMEO` and `SO_RCVTIMEO`, which apply to send
and recv, not to connect.

## `thread_native.h` -- threads with a chosen stack

`NativeThread` is `std::thread` **only under `_MSC_VER`**, and a `pthread_t` wrapper
everywhere else -- Linux, macOS and every other non-MSVC target take the wrapper:

```cpp
class NativeThread {
    pthread_t thread;
    bool      running_ = false;

    static constexpr usize TH_STACK_SIZE = 8 * 1024 * 1024;
```

macOS is the platform that forces it: threads other than the main thread are created there with
a 512 KB stack, and a deep search needs more than 1 MB. `TH_STACK_SIZE` is the Linux default
rather than the minimum that works. `std::thread` gives no way to ask for it, which is the
entire reason this file exists. MSVC-compatible toolchains do not ship pthreads, which is why
that one arm is different rather than that one arm being the general case.

**The large stack is asked for, not given.** `create_native_thread` takes a
`NativeThreadOptions`, and only `setLargeStack(true)` reaches
`pthread_attr_setstacksize`. One caller asks -- `Thread`, whose thread runs the search. The
NUMA probe, `execute_on_numa_node` and the shared-memory server thread take the platform
default, which on macOS is the 512 KB the paragraph above calls too small for a search; none of
them searches.

**A failed spawn returns a thread that is not joinable.** `create_native_thread` cannot report
any other way: it is called from `noexcept` frames in a tree built `-fno-exceptions`, so a
throw is `std::terminate`. `pthread_create` failing deletes the heap callable, leaves
`running_` false, and returns; `join()` on such an object does nothing. **The check is the
caller's**, and each answers differently because the right answer differs:

| caller | what a failed spawn does |
|---|---|
| `Thread::Thread` | ends through `engine_abort` with `Failed to create search thread` -- nothing else can clear the caller's `searching` flag, so its own `wait_for_search_finished()` would block forever, silently, on the thread that would have read the `quit` |
| `NumaConfig::execute_on_numa_node` | says so and ends, for the same reason: the work the thread was to do is the caller's next statement |
| `SharedMemory::open` | returns false, which is what `SharedMemoryBackendFallback` exists for -- a host that will not hand out a thread degrades to local allocation rather than ending the process |
| `get_process_affinity`, `_WIN64` only | does not check, and reads whatever the empty affinity set produces |

**The MSVC arm is not fallible at all.** Its `create_native_thread` forwards to `std::thread`
and carries a `TODO`; that constructor throws `std::system_error`, and under `-fno-exceptions`
that is `std::terminate`. The two checks above are dead code there.

## `universal/` -- runtime ISA dispatch

A universal binary contains the engine compiled several times, once per instruction-set tier,
and picks at startup. `entry_x86.cpp`, `entry_arm64.cpp` and `entry_riscv64.cpp` are the
per-architecture entry points that do the picking -- `__builtin_cpu_supports` and
`__builtin_cpu_is` on x86, where macOS also needs `sysctlbyname` to wake AVX-512 first;
`getauxval` hwcaps on Linux arm64 and riscv64, and `IsProcessorFeaturePresent` on Windows arm64.

`dispatch` in `entry_x86.cpp` is an ordered ladder from `x86-64` up to `x86-64-avx512icl`, and
two rungs are decided by something other than a feature bit: `has_slow_bmi2()` sends a CPU with
microcoded `pext` back to the avx2 tier, and an AVX512 machine without the full Icelake-client
suite stops at `vnni512`. Read the ladder rather than the feature list:

```sh
awk '/^static int dispatch/,/^}/' src/universal/entry_x86.cpp
```

Each tier's objects are compiled into a distinct namespace, so several copies of the whole
engine coexist in one image. `Makefile`'s `arch-namespace` and `arch-mac-section` functions
generate the names. On Mach-O each tier's initializers move to a `__DATA` section of their own,
and `src/universal/retype_init_section.sh` retypes it from `S_MOD_INIT_FUNC_POINTERS` to plain
data, so dyld leaves it for `entry_x86.cpp` to find with `getsectiondata()` and call only for the
selected tier. A linker that collects initializers by section type, as Xcode 26's does, otherwise
folds every tier's into the one list dyld runs at load, and the AVX-512 tiers' kill the slice
with SIGILL before `main` on any CPU without AVX-512.
`src/universal/rewrite_asm_sections.awk` does the same job for clang on Windows, and
`src/universal/patch_x86_slice.sh` rewrites `gUniversalNNUEOffset` and `gUniversalNNUESize` in
the x86 slice so they address the embedded net inside the full executable rather than inside
the slice.

`universal/nnue_embed.cpp` holds the embedded network for these builds; see
[engine-eval.md](engine-eval.md) for the three embedding mechanisms and why this
translation unit compiles at a different standard from the rest of the engine.

## What the gates reach

`bench` is single-threaded, runs on one node and sets no `SyzygyPath`. It allocates, discovers
the topology, spawns its one search thread with the large stack, and on Linux creates the
network's shared-memory segment with no peer to serve -- the
`info string Network replica 1: Shared memory.` line in its output names the path it took. It
binds no thread, replicates across no node and attaches to no peer.

The binding and the replication across nodes run only where the config holds more than one node,
so what covers them is the compile matrix -- which proves they build on every target -- and
whatever a developer runs by hand on such a host. The shared-memory server facing a peer that dies
is the nightly `fuzz.py --harness shm` row below. Multi-threaded searches run under the sanitizer
lanes through `tests/instrumented.py`, and with four threads in `tests/liveness.sh`.

A change here is therefore a change whose correctness the gates largely do not establish.

## The gates

| gate | what it proves here | owned by |
|---|---|---|
| `scripts/check_universal.sh` | the x86-64 runtime-dispatch binary selects the right architecture at run time, not merely that it built | this page |
| `scripts/check_universal_arm.sh` | the same for aarch64 | this page |
| `scripts/check_universal_macos.sh` | the same for the macOS universal binary | this page |
| `scripts/check_universal_riscv.sh` | the same for riscv64 | this page |
| `scripts/get_native_properties.sh` | the host ISA is detected and named as an enumerated `ARCH` | this page |
| `scripts/net.sh` | the network the build expects is downloaded and verified | this page |
| `tests/fuzz.py --harness shm` | a process that dies because a *peer* died is the defect; one killed on purpose is the stimulus | [tooling-ci.md](tooling-ci.md) |

`universal_compilation.yml` is the only lane that compiles `src/universal/` and the only one
running `scripts/check_universal.sh`, so dropping it would leave the dispatch layer with no
coverage of either kind.
