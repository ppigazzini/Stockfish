# Tooling and CI

`tests/`, `scripts/`, `.github/workflows/`.

Every gate in the tree, what it proves, and -- the half that matters more -- what it cannot
see. For the source layout see [architecture.md](architecture.md).

Audience: anyone adding or running a gate.

## Check the exit code, never a piped fragment

```sh
./tests/perfbudget.sh HEAD~1 | tail -1     # WRONG -- reads 0 from tail while the gate is red
./tests/perfbudget.sh HEAD~1; echo $?      # right
```

A gate that SKIPPED for a missing tool has proven **nothing** and must never be reported as a
pass. Both perf gates and the documentation lint distinguish the three outcomes by exit code:
0 clean, 1 findings, 2 could not run.

## The gates

Pick by what the change CLAIMS, not by what is cheap to run. Every row's third column is the
reason the row above it is not a substitute: a gate quoted without its blind spot is a gate
being over-trusted. The last column is where the gate is described, which is the page whose
subject it holds.

| the claim | the gate | what it cannot see | described in |
|---|---|---|---|
| "it searches the same tree" | `tests/signature.sh` | cost; and anything off the bench position list | this page |
| "move generation is right" | `tests/perft.sh` | a key that desyncs and resyncs -- perft counts leaves | [engine-board.md](engine-board.md) |
| "`ucinewgame` resets what a search reads" | `tests/reprosearch.sh` | whether those node counts are the right ones; a second thread | [engine-search.md](engine-search.md) |
| "it still SAYS the same thing" | `tests/golden.sh` | a command no `.uci` case sends; every field the filter drops | [shell.md](shell.md) |
| "the CLI still works" | `tests/instrumented.py` | the full text of a session -- it asserts substrings | [shell.md](shell.md) |
| "it still answers mid-search" | `tests/liveness.sh` | the move, the score, the node count. It is blind to everything a hang is not | [shell.md](shell.md) |
| "the unhosted search runs on the same parameters" | `tests/optiondefaults.sh` | an option the engine has no field for | [shell.md](shell.md) |
| "the call graph is unchanged" | `tests/fingerprint.sh` | a callee inlined INTO its caller; and any code the workload never reaches | [performance.md](performance.md) |
| "no host dependency leaked into `engine/`" | `tests/depcheck.sh`, then `tests/linkcheck.sh`, then `tests/enginelink.sh` | each is blind where the next sees: includes miss a template edge, symbols miss an inline header body, the link misses what nothing calls | [boundary-gates.md](boundary-gates.md) |
| "every source is built" | `tests/buildcoverage.sh` | a header no unit includes; whether the object reaches the binary at a given `ARCH` | [boundary-gates.md](boundary-gates.md) |
| "the include set is minimal" | `tests/iwyu.sh` | a use behind another host's `#ifdef`; and in shim mode, any absolute verdict | [boundary-gates.md](boundary-gates.md) |
| "a known-bad table still stops the engine" | `tests/malformed.sh` | a field nobody has broken yet | [tablebases.md](tablebases.md) |
| "a won tablebase line is printed whole" | `tests/tbpv.py` | anything but the one seeded sequence over the one corpus | [tablebases.md](tablebases.md) |
| "nothing NEW breaks it, at the stdin surface" | `tests/fuzz.py` | a correctly-read corrupt table; and the run's own budget bounds the claim | this page |
| "nothing NEW breaks it, in the node body" | `tests/fuzzsearch.sh` | the same, and it registers no seam, so nothing a host would have supplied | [engine-search.md](engine-search.md) |
| "the engine plays" | `tests/match.sh` | strength; and any defect both binaries share | this page |
| "it costs the same" / "it is faster" / "it scales" / "it pays at a long clock" | the seven axes in [performance.md](performance.md) | each other -- see that page's selector | [performance.md](performance.md) |
| "this gate can still fail" | `tests/negative_control.sh` | a gate with no row, which is simply absent from it | this page |
| "every gate runs somewhere" | `tests/lanecheck.sh` | whether the gate asserts anything once it runs | this page |
| "the docs are not rotten" | `tests/docslint.sh` | whether a sentence is false | [writing.md](writing.md) |
| "the site's manifest is the docs'" | `tests/site.py` | whether a page's line says anything true -- it holds the manifest to the index table, not to the page | [writing.md](writing.md) |
| "the citations resolve" | `tests/devcite.sh` | whether the SHA names the commit the sentence means | [writing.md](writing.md) |
| "the actions are pinned" | `tests/actionpins.sh`, `gh actions-lock --verify` | whether a pin is the latest release -- Dependabot proposes it, never gated | this page |
| "the commit record is readable by a lane" | `tests/anchor.sh` | bodies a shallow clone did not fetch | [writing.md](writing.md) |
| "the commit messages keep the form" | `tests/commitlint.py` | whether the evidence in one is true, or enough | [writing.md](writing.md) |
| "every upstream commit up to the pin is here" | `tests/syncstatus.sh` | whether one was carried well, or its refusal is right | this page |
| "the gate scripts are sound shell" | `tests/shellcheck.sh` | whether a gate checks the thing it claims to | this page |

Most of these can SKIP -- for a missing tool, a missing corpus, a missing PMU -- and a skip
answers nothing. Read the exit code, and for `negative_control.sh` read the skipped count
besides, because a skipped row leaves its status at 0.

## `tests/signature.sh`

The anchor. `bench` must reproduce a reference node count.

```sh
cd src && ../tests/signature.sh <reference>
```

**Read the reference from the commit record, never from memory or from a page here** -- it
moves with every functional commit, which is why `docslint` refuses a page that quotes it.

`tests.yml`, `avx2_compilers.yml`, `arm_compilation.yml`, `wasm_compilation.yml`,
`universal_compilation.yml` and `platformbattery.yml` each invoke it after every architecture or
compiler they build, and `msvc.yml` after the one of its two a runner can execute:

```sh
grep -c signature.sh .github/workflows/*.yml
```

That is the tree's ISA-divergence coverage, and it is what catches a change that behaves
differently at one vector width.

**It says nothing about cost.** A change can shed no nodes and run measurably slower.

## `tests/match.sh`

Play this branch against upstream and report whether the engine **played**.

```sh
./tests/match.sh                       # the upstream pin, against HEAD
./tests/match.sh --games 200 --tc 10+0.1
./tests/match.sh --syzygy tests/syzygy-34man   # both engines probe
```

**`--syzygy` is the only way the tablebase reader is exercised under a clock.** The bench list
opens no table, so every other gate reaches that code either not at all or under callgrind, where
nothing has a deadline. Both engines get the same `SyzygyPath`, because a match that gave one side
tables would measure the tables. The path is made **absolute** before it is passed: fastchess runs
the engines from its own working directory, so a relative one resolves to nothing there and the
match reads as clean while probing no table. A missing directory and a directory with no `.rtbw`
both **skip**.

It builds both revisions with `profile-build`, fetches and builds fastchess at the revision
`games.yml` already pins, and plays a match at a fixed time control. Every other gate here
compares the engine against a recorded answer; this one is the only thing in the tree that puts
it in front of an opponent.

**It does not measure strength, and it is not a substitute for fishtest.** At the sizes it
runs, the error bar fastchess prints beside the Elo is wider than any refactor could move --
read the two together or quote neither. What it does establish is liveness: no crash, no
disconnect, no illegal move, no forfeit on time.

**It judges no move.** A game that completes is a pass however badly it was played, and a
defect both binaries share is invisible to it exactly as it is to every other differential
gate here.

**A timeout is a rig fault, not a result.** A forfeit on time is a game the loser did not play,
and on a busy box both sides forfeit at random, so a non-zero timeout count is reported apart
from the score rather than folded into it. A background build invalidates a match exactly as it
invalidates `npsab.sh`.

**No workflow runs it**, and `tests/lanecheck.sh` carries the excuse for that: a hosted runner
is not idle, so a match run there forfeits on time and scores the box rather than the engine.
It runs when someone remembers it.

## `tests/actionpins.sh`

Holds every third-party GitHub Action to a full release, and to one release across the tree.

```sh
./tests/actionpins.sh        # the gated properties, offline
gh actions-lock --verify     # the commit each release runs, against GitHub
gh actions-lock              # after a change to a `uses:`: write its lock entry
```

**The commit an action runs is the lockfile's.** Every `uses:` names a release tag, and
[`.github/workflows/actions.lock`](../.github/workflows/actions.lock), which `gh actions-lock`
writes, names the commit each tag resolved to when it was locked and the repository behind it,
an action another action calls included. The runner runs that commit and refuses one only a
fork carries. `docs.yml` runs `gh actions-lock --verify` beside this gate, so a `uses:` with no
entry, or a tag moved off its commit, fails there. Nobody edits the file by hand. That check is
the network half of the question, asked by GitHub's own checker, so this gate makes no API call
and has no rate limit to mistake for a verdict.

What the gate keeps needs no network:

- **a full release named**, `vN.N` or `vN.N.N`. A bare SHA is unreadable, so nobody can see a
  pin has gone stale. A major tag like `@v7`, or a branch, moves with the action's next
  release, so the commit locked for it falls off it and the lock check reddens on someone
  else's schedule;
- **one action, one version** across the tree. Without it two releases of one action sit in two
  workflows and nothing in the tree says so until a runner deprecates the older one's runtime --
  a message from GitHub about their schedule rather than a check of ours;
- **a deadline on every job** that can carry one, and **a permission floor on every workflow**.

**Being the latest release is deliberately not gated.** It is true until the action's next
release and false afterwards through no change here, so gating it reddens the lane on someone
else's schedule. [`.github/dependabot.yml`](../.github/dependabot.yml) proposes the bump and
writes the lock entry in the same pull request: weekly, grouped into one pull request so every
use of an action moves together and "one action, one version" holds, and seven days after a
release, so a version pulled or compromised in its first week never reaches one.

## `tests/negative_control.sh`

Breaks the engine on purpose and requires each gate to notice.

```sh
./tests/negative_control.sh            # every row
./tests/negative_control.sh docslint   # one row
./tests/negative_control.sh static     # the rows that need no build
./tests/negative_control.sh built 2/8  # the second of eight shares of the rows that do
```

**The `static` group is what a per-push lane can afford**, and `refish.yml`'s `NegativeControl`
job runs it. A static row reads the tree or compiles a syntax-only probe. The rows that build the
engine rebuild it once or twice each, so `controls.yml` runs them weekly, a share to a runner.
Membership is a tag on the row's own declaration -- `row docslint static` -- and a row without the
tag is in the built group, so a new row is in one lane or the other and no list has to be kept. A
selector or a share that names no row refuses, the same as a rotted anchor.

```sh
grep -c '^row ' tests/negative_control.sh          # every row
grep -c '^row .* static' tests/negative_control.sh # the group each push runs
```

A gate's power to detect a defect is an assumption until something breaks the code and the
gate is watched going red. A gate that has quietly stopped being able to fail is invisible,
because it reports success.

Every mutation perturbs a **value** rather than removing a bound: a mutant that hands the
search an evaluation with no ceiling produces an experiment that never terminates, and a
timeout is a rig fault rather than a detection.

**A detection is exit 1 and nothing else.** A gate that skipped, or could not build the mutant,
exits 2: it never looked at the defect, so the row scores as not detected.

Three ways the rig itself can be wrong, and all three refuse rather than return a verdict: an
anchor string that has rotted (the tree is never mutated, the gate greens, and that reads as
a gate failing to detect), a mutation that does not compile, and a selector naming no row.
The tree is restored from a trap, and the run ends by executing a gate green rather than by
asserting the sources were put back.

Rows that cannot run report SKIPPED and are counted separately. **A skipped row proves nothing,
and it leaves the script's exit status at 0** -- so a lane that reads only the status reports a
pass for a run that checked nothing. The `Refish` workflow reads the skipped count as well as
the status, and treats a count it cannot parse as a failure rather than as zero.

**It reports its own coverage, script by script**, because the failure this script exists to
prevent applies to itself: a gate with no row is simply absent from it, and absence is quiet.
`lanecheck.sh` asks whether a gate is dispatched and `docslint.sh` asks whether it is
documented; **neither asks whether it can fail**, so a merge gate can be fully wired, fully
described and inert, and nothing in the tree says so.

Every script in `tests/` needs a row or an excuse -- a `NO ROW` line fails the run -- and the
excuse list expires in both directions as `lanecheck.sh`'s does: an excused script that has a
row is a stale excuse, and an excuse naming a script the tree no longer carries fails too. A
row counts for its script when the row name is the stem or begins with it, so `depcheck-stale`
covers `depcheck.sh`; that is how one script takes several rows without several excuses.

What is excused, each with the reason it cannot fail on its own: a report that
exits 0 for any ratio (`npsab.sh`, `npsthreads.sh`, `ltcab.sh`, `perfcounters.sh`,
`perfdecomp.sh`, `oracle_counters.py`), the halves another gate invokes rather than runs, the
upstream oracle's build and profile scripts, which carry their own refusal, the zone table,
`testing.py`, which `instrumented.py`'s row already covers, `match.sh`, whose planted defect
would be scored by the same clock the box perturbs -- and this script, which cannot be its own
negative control.

## `tests/lanecheck.sh`

Every gate must be dispatched by a workflow, or carry an excuse saying what runs it.

A check nobody runs is a claim about the tree rather than a check on it: it never reports, so
it never goes red, so nobody notices it stopped working -- and it still looks like coverage in
a directory listing.

Dispatch is counted from **workflows only**. A gate invoked solely by another local gate is
not dispatched: if that gate runs nowhere the chain bottoms out at nothing and the hole is
laundered into a pass.

The excuse list is the hole, so it expires in its own direction -- an excused script that IS
dispatched is reported as a stale excuse, and an excuse naming a script the tree no longer has
fails too. A script named only in a comment does not count as dispatched, and the name match
requires a separator on both sides -- one before, so `net.sh` cannot be satisfied by
`subnet.sh`, and a non-name character after, so `net.shx` cannot satisfy it either.

Dispatched by `docs.yml`, and by the `lane-coverage` pre-commit hook on any change under
`tests/`, `scripts/` or `.github/workflows/`.

## `tests/shellcheck.sh`

Lints the shell the gates are written in.

```sh
./tests/shellcheck.sh                  # 0 clean, 1 findings, 2 skipped
./tests/shellcheck.sh --severity error # the only option it takes
```

**The tool is PINNED, and the pin is asserted rather than hoped for.** A lint's finding set is
version-dependent -- 0.9.0 reports a trap-invoked cleanup as SC2317 and 0.11.0 reports the same
line as SC2329 -- so a suppression written against one version is not a suppression under the
other. `tests/shellcheck.version` is the single owner of the number; `docs.yml` reads it,
downloads that release into `resources/shellcheck/`, and the gate asserts the version it found
equals it. **A different version is a SKIP, not a verdict**, and so is no shellcheck at all.
`resources/` is searched before `PATH`, because a distro shellcheck is whatever the image
happened to ship.

**Every claim this branch makes is decided by hand-written bash**, and this gate is the only
tool that reads it:

```sh
cat tests/*.sh scripts/*.sh | wc -l
```

The pre-commit config lints, formats and type-checks the Python; this is the same for the
language the gates are actually written in.

**Scope is by authorship, not by directory, and the rule maintains itself.** `tests/` and
`scripts/` hold upstream's scripts as well as this branch's, and fixing a style finding in a
file the branch has never touched buys nothing and costs a conflict at every sync. But
"upstream file" is the wrong line: the branch edits upstream scripts too, `tests/signature.sh`
among them, so the conflict is already being paid there. So a script is in scope
unless it is **byte-identical to upstream's at the pin** -- and a script the pin's tree does not
hold is in scope by definition, because the branch created it. The excuse evaporates the moment the
branch touches the file, nothing is listed by name, and nothing has to be maintained.

Findings in the excused set are **reported and not gated**. A real defect there belongs in the
upstream defect register with a reproducer, not in a style sweep.

**No baseline**, deliberately. Every other debt register here expires in both directions --
`depcheck`'s, `linkcheck`'s, `lanecheck`'s excuses. A shellcheck baseline could not, in the one
place where the findings are cheapest to fix. The in-scope set is held at zero and a suppression
is a comment at the site:

```sh
# shellcheck disable=SC2086
# $objs is an object LIST and must split into separate arguments.
```

The directive takes no trailing text on its own line, and it must sit before the whole command
rather than before a continuation line. Two file-scoped directives exist, both where the
property is genuinely file-wide: every SC2016 in `negative_control.sh` is a mutation anchor
quoted verbatim, and every one in `devcite.sh` is a regex matching literal backticks.

It judges scope against the pin in `tests/UPSTREAM_BASE`, so `docs.yml` fetches upstream's
master first: the fork's own clone need not hold that commit. Without it the gate puts
**every** script in scope, which is the strict direction and says which case it is in. The pre-commit hook maps its exit 2 back to 0 and prints SKIP, so a commit on a box
with no pinned shellcheck passes the hook having linted nothing; `docs.yml` is the lane that
cannot do that, because it installs the pin first.

**What it cannot see**: whether a gate checks the thing it claims to. `negative_control.sh` is
what proves a gate can fail, and a script can be shellcheck-clean and assert nothing.

## Following upstream

This branch takes upstream's commits one at a time, in upstream's order, each as one commit of
its own, and [`tests/UPSTREAM_BASE`](../tests/UPSTREAM_BASE) names the newest one carried. It is
never rebased: a rebase replays every commit of the branch over each upstream change, so one
upstream edit conflicts once per commit that touched its lines, and every commit comes out with a
new SHA and a tree nobody has built.

```sh
git fetch upstream
git log --reverse --oneline "$(cat tests/UPSTREAM_BASE)..upstream/master"   # the worklist
git cherry-pick --no-commit -X find-renames=15% <sha>                       # one of them
git rev-parse <sha> > tests/UPSTREAM_BASE                                   # in the same commit
```

The rename threshold is what carries a change to upstream's flat `search.cpp` into
`src/engine/search.cpp`: at git's default a file this branch split reads as deleted, and upstream's
version comes back beside it at the old path. Read `git status` for a path under `src/` that is in no zone before resolving
anything.

**One upstream commit per commit, checked against upstream's own `Bench:`.** The range gives a
checkpoint wherever upstream declares one, so a wrong resolution is found at the commit that made
it. A sync checked only at its end has one place to be wrong and nothing to bisect.

**An engine change is measured before it lands**, against its parent, on both compilers and in
both build modes ([performance.md](performance.md)):

```sh
for comp in gcc clang; do
  ./tests/perfbudget.sh --comp "$comp" HEAD worktree
  ./tests/perfbudget.sh --comp "$comp" --pgo HEAD worktree
done
```

Where upstream's shape retires more than this branch's, keep this branch's and record both
figures: a refusal without them is derived again at the next sync. A change at the AVX-512 tiers
goes to `perfcounters.sh`, since callgrind runs none of them. A functional commit is VOID on every
cost axis, and what it carries instead is upstream's own test.

**A commit with no counterpart is a result.** It lands as a commit that moves the pin and says why
nothing else moved; a reader who cannot tell "carried" from "did not apply" does the analysis
again.

**Two breaks arrive with no conflict**, because the lines they touch are only this branch's: a
name upstream removed that a `#ifndef NDEBUG` block here reads, and one that a harness under
`tests/` calls. Build both at each commit that removes a declaration:

```sh
make -C src -j build ARCH=x86-64-sse41-popcnt debug=yes optimize=no
for f in enginelink_main seams_main fuzz_search perf_counters; do
  g++ -std=c++17 -fsyntax-only -DUSE_POPCNT -DIS_64BIT -Isrc "tests/$f.cpp"
done
```

After the last one, measure the branch against upstream at the new pin,
`./tests/perfbudget.sh "$(cat tests/UPSTREAM_BASE)" HEAD`, in the same four cells: no per-commit
figure adds up to that one.

**`tests/syncstatus.sh` holds the record**: the ids in the `sync` subjects are upstream's commits from
the fork point to the pin, in upstream's order, each by upstream's author and each moving the pin to
itself, and the anchor is the one at the pin. It prints what upstream has that this branch does not.

## Fuzzing

Every gate above compares the engine against a **known-good answer**. That shape can only find
a defect in behaviour someone already described. The inputs the engine did not produce -- a
command from a GUI, a Syzygy table off a mirror, a network file named by `EvalFile`, a second
engine process on the same machine -- have no known-good answer to compare against, so nothing
above covers them.

```sh
./tests/tbfetch.sh                                  # the tb corpus, once
./tests/fuzz.py --seconds 600 --harness tb          # one harness
./tests/fuzz.py --seed 4242 --harness tb            # reproduce a finding
```

`tests/fuzz.py` runs four harnesses, which fail differently and do not substitute for one
another:

| harness | input | what it reaches |
|---|---|---|
| `uci` | mutated command text | the parser, and essentially never the search behind it -- a mutated line is rejected at the first token |
| `tb` | mutated Syzygy bytes | the decoder, the highest-consequence reader in the tree |
| `net` | a mutated file through `EvalFile` | the loader, whose failure mode is a *replacement* net rather than a missing one |
| `shm` | concurrent engine processes, some killed mid-startup | the cross-process path, whose failures need a second process rather than a mutated byte |

`shm` is the odd one: its input is not a file. `shm_unix.h` hands one process's network to
another over a Unix socket and an mmapped memfd, so its failure modes are two creators racing
and a peer dying mid-transfer. A client disappearing mid-write kills the server with `SIGPIPE`
unless the signal is handled, which is the shape of every failure in this layer. The property
is **survivorship**: a process that dies because a *peer* died is the defect; a process killed
on purpose is the stimulus.

The `tb` harness matters most because its bad outcome is not a crash. An index computed one off
returns a **confident wrong verdict** the search believes, so "did not crash" is not the
property that matters there -- and so the `tb` harness does not stop at liveness.

`tb` and `net` take a **reference from the clean input first**, and check against it:

| harness | the property, beyond surviving |
|---|---|
| `tb` | after a corrupt table has been probed, a probe of a table the mutation did NOT touch must still hit it -- `tbhits` above zero. Zero there is one table's corruption reaching another's parse, or the reader's shared state left wrong. The move is not compared: these positions are decided by the tables, so the choice among equally ranked moves falls to a search that inherits the session's table and histories. |
| `net` | a network whose header is corrupt must be refused -- `ERROR` lines and no evaluation -- and a refused network must not be evaluated from at all. Past the header the weights carry no integrity field, so a decoded corrupt weight is a different network and a different evaluation is the right answer; the claim there is that an engine which accepted the net still produces a `bestmove`. |

**`tb` probes twice per iteration, and only the second probe carries a claim.** A table is
mapped at first probe, so the only way to put the mutated bytes through the parser is to probe
the material that table holds -- and once that has happened, its answer is comparable to
nothing. The Syzygy format has no integrity field, the mutated bytes *are* the compressed
values for that material, and a reader that decodes them perfectly returns a different move
than the clean table did.

That is not a theory: a claim on the first probe's answer goes red about once every twenty
iterations, every one of them a correct read of bytes the harness itself changed. **A property
no implementation can satisfy is not a check, it is a scheduled false alarm.**

So the first probe is the stimulus. It ends in a refusal -- exit 1 and a diagnostic naming the mutated
file, which closes the iteration -- or in a move. The second reads an untouched table and is judged on
whether it still hits it. What that leaves uncovered is worth stating
rather than asserting away: **nothing in this tree can tell a correctly-read corrupt table from
an incorrectly-read one**, and with no checksum in the format nothing can. What a corrupt table
must not do is crash, hang, or contaminate a neighbour, and those three are what is checked.

The reference is what makes these checkable at all: without it there is no way to tell a
good answer from an accepted input that lies, because both leave the engine alive and both
print a number. It also means a harness that cannot obtain its reference stops with a rig
fault rather than reporting the whole run clean.

The `net` header property passes because the loader validates the header: flip a bit in it and
the engine answers `ERROR: Network evaluation parameters compatible with the engine must be
available` and does not load the file. A flipped bit in the description, free text the reader
skips, is accepted with the evaluation unmoved. That is the engine being
correct, not the check being weak, and the check is what tells the two apart.

**The seed prints first, and every finding prints the seed that produced it.** A fuzz run whose
failure cannot be replayed is an anecdote.

## Local hooks

```sh
uv sync && pre-commit install     # once
pre-commit run --all-files        # everything, now
```

`.pre-commit-config.yaml` runs file hygiene, `ruff` (lint and format), `ty`, `make format`, and
four of the static gates above -- `docslint.sh`, `lanecheck.sh`, `shellcheck.sh` and
`depcheck.sh`, each on the file globs its subject lives under. `commitlint.py` is the commit-msg
hook, which a clone that installed the hooks before it was added gets by `pre-commit install`
again. **CI does not run these.** The
workflows stay the authority; this catches the same classes before the commit exists, which is
the only difference that matters when a gate takes seconds.

**Two hooks turn a skip into a pass, and both do it deliberately.** `pre-commit` reads any
non-zero status as a failure, so `shell-lint` maps `shellcheck.sh`'s exit 2 back to 0 and prints
SKIP; a commit on a box with no pinned shellcheck therefore passes a hook that linted nothing.
`docs.yml` is what cannot be fooled that way, because it installs the pin first.

`pyproject.toml` holds the `ruff` and `ty` configuration and declares the `docs` group, whose PyYAML
`tests/site.py` reads; no other gate needs a third-party package. The lint set is curated rather
than `ALL`: these are operator tools, so `print` IS their output and `subprocess` IS their job, and
a rule family the tools violate by design would force `--exit-zero` -- an advisory hook is a
laundered gate.

Two scopes are narrowed on purpose, and both are named rather than left to be discovered.
`ty` skips `tests/instrumented.py` and `tests/testing.py`: its diagnostics there are unannotated
upstream code reached without narrowing, and silencing them means adding asserts to code this
fork does not own. `E501` is ignored in those same two files, where every overlong line is a
single string literal -- a search-output regex, a FEN with its move list, ANSI-coloured
f-strings. Editing a regex to satisfy a line limit is how a gate quietly stops matching.

**The `clang-format` hook runs only if `clang-format-20` is present**, the version the Makefile
pins. A different major reformats the whole tree to its own house style, rewriting files nobody
touched. `make format` refuses outright without the pinned major, so the hook's guard chooses what
happens instead of that refusal: a loud SKIP rather than a failed commit. It weakens nothing: no
CI lane checks the format, and upstream applies the format when merging.

## CI

**Column two names every script under `tests/` that the workflow invokes, and `docslint.sh`
holds it to the YAML.** A row that falls a gate behind reads exactly like one that has not, so
the table is welded rather than proofread. A workflow that runs no gate names none, and that is
the honest entry for every one that builds, publishes or re-runs rather than checks.

| Workflow | Gates |
|---|---|
| `stockfish.yml` | the umbrella: calls the rest, and runs nothing itself |
| `refish.yml` | this branch's umbrella, calling the same reusable lanes but `msvc.yml`; `negative_control.sh` is its alone |
| `tests.yml` | the compile matrix: every platform/compiler configuration in its `config:` list, several architectures each, running `signature.sh`, `perft.sh` and `reprosearch.sh` |
| `sanitizers.yml` | three jobs: `instrumented.py` under TSan, UBSan, valgrind, valgrind-thread, uninstrumented and glibcxx assertions; then `malformed.sh` and `tbpv.py`, one job each, the last over the corpus `tbfetch.sh` writes |
| `matetrack.yml` | `instrumented.py --none` as a basic check, then mate-finding over a position suite |
| `games.yml` | a short self-play match on a debug build; fails on an assertion or a disconnect |
| `avx2_compilers.yml` | a compiler sweep at one architecture, each compiler benching `signature.sh` |
| `msvc.yml` | upstream's MSVC lane: `cl` at avx2 and avx512icl, `signature.sh` on the first -- a runner cannot execute AVX-512, so the second is build-only. Only `stockfish.yml` calls it |
| `arm_compilation.yml`, `universal_compilation.yml`, `wasm_compilation.yml` | the remaining targets, each benching `signature.sh` |
| `iwyu.yml` | `iwyu.sh` in native mode, which is the only mode with an absolute verdict |
| `codeql.yml` | static analysis, and on a pull request the wait for its verdict; it runs no gate under `tests/` |
| `rerun.yml` | no gate: when a Refish run fails and every failed job ended "not acquired" by a runner, it re-runs them, at most five times |
| `upload_binaries.yml` | release artifacts |
| `package_apk.yml` | no gate: it wraps the `arm64-universal` binary of `arm_compilation.yml` in an Android APK, through a wrapper project pinned by commit, and checks the package it built |
| `official_release.yml` | the tagged release, on a manual dispatch only; it builds through the same reusable lanes and runs no gate of its own |
| `perfbudget.yml` | `perfbudget.sh` at two tiers, base against head, then `textequal.sh` as `continue-on-error` -- the codegen comparison informs, it does not block |
| `golden.yml` | `optiondefaults.sh`, then `golden.sh` against the corpora `tbfetch.sh --men 4` and `--men 5` fetch, the second best effort, then `liveness.sh` |
| `controls.yml` | weekly: the rows of `negative_control.sh` that build the engine, over the corpora `tbfetch.sh` writes; the `iwyu` row is the one it lets skip |
| `docs.yml` | `docslint.sh`, `lanecheck.sh`, `shellcheck.sh`, `buildcoverage.sh`, `depcheck.sh`, `actionpins.sh` and `gh actions-lock --verify`, `anchor.sh`, `commitlint.py`, `syncstatus.sh`, then `linkcheck.sh` and `enginelink.sh` |
| `fuzz.yml` | nightly: all four `fuzz.py` harnesses -- `uci`, `tb`, `net`, `shm` -- one job each, then `fuzzsearch.sh`, over the corpus `tbfetch.sh` writes |
| `platformbattery.yml` | the functional battery on Linux arm64 and Windows arm64: `signature.sh` and `uci_driver.py` on both, `instrumented.py` and `malformed.sh` on Linux only, over the corpus `tbfetch.sh` writes |
| `site.yml` | **the documentation site**, on a push to `refish` or `github_ci`: `site.py` refuses an `llms.txt` manifest apart from the nav or the index table and writes `site-src/`, then `zensical build --strict` builds it, failing on a dead link, a missing anchor or a page off the nav; a push to `refish` deploys it to GitHub Pages ([writing.md](writing.md)) |

Both umbrellas fail fast, in the order upstream's `08e3ce59c` "speedup CI" gives
`stockfish.yml`: every heavy lane needs `avx2_compilers.yml` and `iwyu.yml` to pass first, so a
tree that does not build or include cleanly stops in minutes. `docs.yml` and the negative
control read the tree and start at once.

**`docs.yml` also audits the workflows themselves** with `uvx zizmor==1.33.1 .github/`: template
injection, persisted credentials, over-broad permissions, unpinned actions and dangerous
triggers, reading the lockfile so a tag it locks counts as pinned, with the job token for the
online audits. No dispatch input and no step output is spliced into a `run:` script -- each reaches
its command through `env:`; what a script does splice is a matrix value, a commit SHA, the
repository name or the workspace path, none of them free text from the triggering event -- and every
reusable lane is called as `$/.github/workflows/<name>.yml`, the self-repository form.
[`.github/zizmor.yml`](../.github/zizmor.yml) names the findings this tree keeps, each with its
reason: `rerun.yml`'s `workflow_run` trigger, which checks out nothing and reads only job
conclusions, and the four `softprops/action-gh-release` steps of the release plumbing, which run only
on official-stockfish and so could not be exercised here if rewritten. The version is pinned so a
zizmor release cannot redden an unchanged tree; run the same command locally.

**Every job but one names its runner image** rather than a `-latest` alias, so no image moves
under a lane: where upstream writes the alias -- `avx2_compilers.yml`, `wasm_compilation.yml`,
`package_apk.yml`, `codeql.yml` and `msvc.yml` -- this tree names `ubuntu-26.04` and `windows-2025`, the images
those aliases boot today, and `refish.yml`'s matrix step names `ubuntu-26.04` too. The one is
`iwyu.yml`, which keeps upstream's `ubuntu-latest`: its job runs inside upstream's `iwyu-17`
container, so the alias moves the host under the toolchain rather than the toolchain. The
`ubuntu-22.04` rows elsewhere are upstream's own pins and stay. The two
Apple-silicon jobs, the `macOS 26 Apple Clang M1` test row and the macOS universal build, name
`macos-26` rather than upstream's `macos-15`: on one day the `macos-15` arm64 pool placed one of
ten jobs while `macos-26` placed every sibling port's macOS lane in the same hours, and a job either
pool leaves unacquired is retried by `rerun.yml`, which re-runs a failed Refish run only when every
failure was a job no runner picked up. The Linux
universal builds keep upstream's `ubuntu-22.04`, so the binaries keep its glibc floor, and take
GCC 16 from the toolchain PPA, as `sanitizers.yml`, `games.yml`, `matetrack.yml` and the GCC row of
`tests.yml` do. `.github/ci/install_gcc.sh` installs it from the Actions cache once one run has
fetched it, since the PPA answers 503 for long stretches, and a cold cache retries apt and the whole
install. Upstream's `egor-tensin/setup-gcc` step makes one `apt` attempt and does not check it, so a
PPA 503 fails the job one step later. `sanitizers.yml`'s malformed-table job caches its 3-man
corpus under the key `platformbattery.yml` uses, so the tablebase mirror is needed only on a
cold cache: most of `malformed.sh`'s fixtures are bytes of real tables, and the gate fails when
they cannot run. The Android jobs retry `sdkmanager`'s NDK install, which downloads from Google
once and does not retry, and count it done only when the NDK's `clang` is there. Upstream's six
cache saves -- Homebrew, `qemu-user`, matetrack's tables and the syzygy test data -- run only on
the repository's default branch, which is `master` upstream and `refish` here: a pull request
saves nothing, and a cold cache is paid by the next push to `refish`, inside `tests.yml`'s
90-minute deadline.

**`arm_compilation.yml` and `universal_compilation.yml` take a `publish` input, and `refish.yml`
passes false.** Both end by uploading a (pre)-release artifact, and this branch calls no release
job and downloads no artifact, so each upload was produced by a lane and consumed by nothing.
False also drops the strip and clean steps, which exist to package that artifact. What either
lane proves is unchanged: the target still compiles and `signature.sh` still runs against the
anchor. The default is true, so `stockfish.yml` passes nothing and is unaffected.

**`universal_compilation.yml` is the only lane that compiles `src/universal/`**, which is the
runtime dispatch `platform.md` owns -- `grep -rlE 'ARCH=[a-z0-9-]*universal' .github/workflows`
returns it alone -- and the only one running `scripts/check_universal.sh`, which asks whether the
binary selects the right architecture at run time rather than whether it built. Dropping it to
save CI would leave the dispatch layer with no coverage of either kind.

`docs.yml` builds, despite the name: `linkcheck.sh` and `enginelink.sh` both compile the tree.
The zone checks live there rather than in a lane of their own so a reader looking for one finds
the others beside it.

`tests/perft.sh` and `tests/reprosearch.sh` run at exactly one step of `tests.yml`, gated on
the 64-bit configurations, after an avx2 build.

**That step is x86-64 and nothing else -- Linux, Intel macOS and Mingw-w64 -- which is what
`platformbattery.yml` is for.** The compile matrix runs `signature.sh` on Windows arm64, Apple
silicon, Android, ppc64 and loongarch64 too, so the bench anchor travels off x86-64; movegen,
search reproducibility, the UCI surface and the malformed-table refusal travel only through the
battery. It carries the movegen and the reproducibility check through `tests/uci_driver.py`,
which speaks UCI directly, needs no `expect`, and is plain subprocess pipes -- which is what
makes it portable at all.

**Two checks stop at the Linux target and the reasons differ.** `malformed.sh` builds under
AddressSanitizer and UBSan and Mingw-w64 ships no runtime for either. `instrumented.py` is
upstream's harness and no lane runs it off Linux, so a red run on Windows arm64 would leave the
harness and the target both to explain. Both are stated in the lane rather than left as silent
gaps.

It runs on two arm64 targets rather than a wide matrix because it is answering one question --
does this engine SEARCH correctly off x86-64 -- and because the three subsystems this branch
changed most, `shm`, `numa` and `thread_native`, are the three that diverge most across
platforms. **It asserts behaviour and never performance**: a performance figure is per-host by
construction, so a second host's numbers would not pool with the first's.

### Reachability

A gate runs only if something can start the workflow that names it. **Two** entry points fan
out: `stockfish.yml` for the branches upstream builds and `refish.yml` for this one.
`site.yml` triggers itself, `fuzz.yml` and `controls.yml` hang off a cron, `rerun.yml` off a
finished Refish run, and `official_release.yml` off a manual dispatch alone. Every other workflow
declares `workflow_call`, so it runs when an umbrella calls it and never otherwise -- `docs.yml`,
`golden.yml`, `perfbudget.yml` and `platformbattery.yml` add a `workflow_dispatch` on top, which
`lanecheck.sh` deliberately does not count, because a lane only a human can click gates no change.

The two umbrellas call the same reusable lanes but one: `refish.yml` adds `platformbattery.yml`
and the static half of `negative_control.sh`, and omits `msvc.yml`, `package_apk.yml` and the release
plumbing -- `Prerelease`, the two `upload_binaries.yml` jobs, `DevAndroidAPK` and
`PublishPrerelease` -- which publishes artifacts rather than checking anything and self-excludes on a
fork anyway. **`msvc.yml` is a
gap, not plumbing**: `stockfish.yml` is filtered to `master` and `tools`, so nothing starts the
MSVC lane on this branch, and a break only `cl` sees reaches `refish` unreported.
`lanecheck.sh` still lists `msvc.yml` as reachable, because a `uses:` counts whoever writes it,
startable or not.

```mermaid
flowchart LR
    P(["push / pull_request"]) --> SF["stockfish.yml"]
    R(["push to refish / github_ci"]) --> RF["refish.yml"]
    SF --> T["tests.yml"]
    SF --> SAN["sanitizers.yml"]
    SF --> PB["perfbudget.yml"]
    SF --> D["docs.yml"]
    SF --> GO["golden.yml"]
    SF --> OTH["iwyu, codeql, games, matetrack,<br/>avx2_compilers, arm, wasm, universal"]
    SF --> MS["msvc.yml<br/>(stockfish.yml only)"]
    SF --> APK["package_apk.yml<br/>(stockfish.yml only)"]
    SF --> UB["upload_binaries.yml<br/>(official repo only)"]
    RF --> T
    RF --> SAN
    RF --> PB
    RF --> D
    RF --> GO
    RF --> OTH
    RF --> PBAT["platformbattery.yml"]
    RF --> NC["negative_control.sh<br/>(static rows)"]
    R --> SITE["site.yml"]
    SITE --> G9["site.py"]
    PBAT --> G8["signature.sh<br/>uci_driver.py perft<br/>uci_driver.py repro<br/>instrumented.py<br/>malformed.sh (Linux only)"]
    N(["nightly cron"]) --> FZ["fuzz.yml"]
    WK(["weekly cron"]) --> CT["controls.yml"]
    CT --> G10["negative_control.sh<br/>(the rows that build)"]
    T --> G1["signature.sh<br/>perft.sh<br/>reprosearch.sh"]
    D --> G5["docslint.sh<br/>lanecheck.sh<br/>shellcheck.sh<br/>buildcoverage.sh<br/>depcheck.sh<br/>actionpins.sh<br/>anchor.sh<br/>commitlint.py<br/>syncstatus.sh<br/>linkcheck.sh<br/>enginelink.sh"]
    GO --> G6["optiondefaults.sh<br/>golden.sh<br/>liveness.sh"]
    FZ --> G7["fuzz.py (uci, tb, net, shm)<br/>fuzzsearch.sh"]
    SAN --> G3["instrumented.py<br/>malformed.sh<br/>tbpv.py"]
    PB --> G4["perfbudget.sh<br/>textequal.sh"]
    L(["no trigger -- by hand only"]) --> G2["fingerprint.sh<br/>npsab.sh<br/>npsthreads.sh<br/>ltcab.sh<br/>match.sh<br/>perfcounters.sh<br/>perfdecomp.sh<br/>devcite.sh"]
    style G2 stroke-dasharray: 5 5
    style L stroke-dasharray: 5 5
```

The dashed box is the point: those gates are reached by no workflow, so they run when a
developer remembers them or not at all. `tests/lanecheck.sh` holds each to carrying an excuse
that names what runs it instead, and the excuse list in that script is the current one -- one
array of name and reason, because two index-parallel arrays print a reason belonging to a
different script the first time a name is removed without its reason, and exit 0 while doing it.

**`refish.yml` exists so that this branch runs the gates it built.** It is a separate entry
point rather than a branch name added to `stockfish.yml`: `refish` is a fork-private branch, and
naming it in upstream's orchestrator is neither upstreamable nor removable once merged. It calls
the same reusable lanes, so a lane fixed for one is fixed for both -- but the two job lists are
two copies, and they drift: `msvc.yml` is in one and not the other. It adds the one gate
`stockfish.yml` has no reason to carry -- the static half of the negative control.

Six of the eight by-hand gates have a reason a lane cannot fix. `npsab.sh`, `ltcab.sh`,
`match.sh` and `npsthreads.sh` need an idle box -- `npsthreads.sh` needs real cores besides, and
a hosted runner has two shared vCPUs, so a scaling curve taken there describes the hypervisor.
`perfcounters.sh` needs a PMU, which a virtualised runner does not expose. `devcite.sh` reads the
untracked working area, so a clone gives it an empty corpus and it would pass by having nothing
to read -- the worst of the six, because that one looks green.

`fingerprint.sh` and `perfdecomp.sh` are callgrind and deterministic, so their excuse is cost rather
than capability. **Say which of the two it is when reading that list**, because "cannot run here"
and "nobody wired it" look identical in a directory listing.

`fuzz.yml` and `controls.yml` hang off a cron rather than the umbrella because neither is a merge gate. A
workflow with only a `workflow_call` trigger and no caller is in the same position -- it cannot
start, so nothing it names is in a lane, which is what `lanecheck` checks before it looks at any
script.
