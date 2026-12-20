# S7 reference performance and release acceptance

Status: **in progress**. This slice adds reproducible Linux x86_64 evidence
for the installed-SDK scripted-game encounter and a reviewed door replay fixture
for the two-to-three-interaction authoring task. It does not complete the S7
production acceptance criteria in the [scripting architecture](scripting.md).
[S5](behavior-s5.md) owns the authoring workflow; [S6](behavior-s6.md) owns safety
and platform qualification. No runtime API, scheduler or additional language
provider is introduced here.

## Workload and measurement boundaries

`config/behavior_qualification.json` records the reference workload: 100 ready
encounters, 1,000 inactive records, 30 warm-up batches and 300 measured batches.
The harness dispatches only its ready list. These are externally stored declared
state records, not 1,100 scheduled tasks or proof of 10,000 waiting tasks.
Each encounter re-arms after 100 interactions. Execution uses the installed
production transaction and provider APIs, generated project bindings, and paired
offline cooker. The native handler independently implements the same effects.

Thirteen cases compare native and Luau empty, scalar and operation handlers;
a Luau heap-peak fixture; native, handwritten Luau and generated sequence
encounters; and dormant versions of those three encounter paths. Equivalence checks include boundary input/state
combinations, command contents, entity tokens and capabilities. Measured runs
also validate expected aggregate state and command counts and inactive records.

The timing executable records every batch in nanoseconds using FoundationTime,
with nearest-rank p50/p95/p99 and maximum. Startup, package loading and shutdown
are outside the measured interval. The separate counting executable replaces
only FoundationMemory's aligned, nothrow allocation boundary. It records requests
and requested bytes during the same batches, without failure injection or added
allocation headers. These counts do not represent every process heap allocation.

Three memory quantities stay distinct:

| Quantity | Field | Meaning |
| --- | --- | --- |
| VM-accounted live bytes between batches | `boundary_live_max_bytes` | `LuauProvider::LiveBytes` sampled before and after every measured batch. |
| VM-accounted high water inside a batch | `vm_batch_peak_max_bytes`, `batches_above_boundaries` | `LuauProvider::PeakLiveBytes`, reset at each batch start. It uses the LiveBytes definition, headers and retained capacity included, and covers the moment a reallocation holds both its old and new storage. The second field counts batches whose peak exceeded both surrounding boundary samples. |
| Cumulative allocation traffic | `aligned_requests`, `aligned_requested_bytes` | Requests through the aligned, nothrow boundary during the measured batches, counting executable only. |

Process memory, such as resident set size or allocator retention, is not
measured. The `luau.transient` fixture grows a 4,096-element local array in
every invocation and drops it on return. Each batch therefore holds short-lived
VM allocations that its boundary samples miss, and qualification requires that
its peak exceeds both boundaries. The counting executable also keeps a
test-owned ledger at the same boundary. It is a fixed pointer-to-size table that
charges each block's requested bytes until release. For every batch it checks
that the ledger's high water rose by exactly as much as the provider's, and it
reports the count in `ledger_checked_batches`. Luau paces its incremental
collector partly by elapsed time, so live bytes and peaks vary between runs, and
the counting probe's slower allocations shift them further. Qualification
therefore checks each run's byte figures on their own and does not compare the
timing run's with the counting run's. These are reference-fixture peaks, not a
game's heap budget. Thanks to Grzegorz Czajkowski and Thorsten von Eicken,
[JRes: A Resource Accounting Interface for Java, OOPSLA 1998, "Accounting for Heap Memory"](https://www.cs.cornell.edu/slk/papers/oopsla98.pdf),
for measuring memory at an explicit resource owner and separating live heap from
allocation activity; Ludus applies the distinction at the provider's VM
allocator. Both executables require zero
provider-owned live bytes after close.

### Collector pauses

Pause time is a fourth quantity, separate from the three memory fields above.
Luau collects incrementally: an allocation can run one collector step, and the
step's work counts against the batch that allocated. The scripting runtime times
each step and `LuauProvider::GetCollectorPauses` reports the totals since the
last `ResetCollectorPauses`. The benchmark resets it at each batch start.

| Field | Meaning |
| --- | --- |
| `collector_steps` | Completed collector steps in all measured batches. |
| `batches_with_collection` | Batches in which at least one step ran. |
| `collector_step_max_ns` | Longest single step. |
| `collector_batch_p99_ns`, `collector_batch_max_ns` | Nearest-rank p99 and maximum of each batch's total step time, over every measured batch. |

Qualification requires that no step or batch pause exceeds its batch's measured
time, that native and dormant cases run no step and that `luau.transient` runs at
least one. Luau paces its collector partly by elapsed time, so step counts, like
pause times, vary between runs and are not compared between the timed and
counting runs. Thanks to the Luau
authors at Roblox:
[`luaC_step` in VM/src/lgc.cpp at the pinned revision](https://github.com/luau-lang/luau/blob/1eca9fda3e4753a1592000f6cfdf659aaa778b7d/VM/src/lgc.cpp)
invokes the VM's interrupt callback once before and once after
each step with a non-negative argument. The runtime times the pair with
`lua_clock`, the clock Luau's own collector statistics use, so the VM is not
patched. The pause covers mark, atomic and sweep work; allocator calls outside a
step are not included. These are fixture pauses on the measuring host, not a
game's pause budget.

The proposed 833,333 ns budget (5% of a 60 Hz tick) is **report-only**. Shared CI
machines are not suitable for a deterministic timing gate. A report identifies
its OS, architecture, CPU, SDK manifest, source hashes, paired cook identity and
raw samples. A passing report means its correctness and packaging checks passed;
it does not certify a game's capacity or latency target.

## Run against an installed SDK

Prepare tools and dependencies explicitly; qualification never downloads them.
Use the pinned compiler and a Behavior-enabled SDK. The first Release payload
policy is a headless Linux x86_64 build without the Wayland dependency:

```bash
./init.sh --cli --preset-only linux-clang-release --locked --with-tests --no-system-install
./scripts/script-provider bootstrap
out/host-tools/venv/bin/cmake --preset linux-clang-release \
  -DLUDUS_USE_INIT_OPTIONS=OFF -DLUDUS_BUILD_BEHAVIOR=ON \
  -DLUDUS_BUILD_BEHAVIOR_ACCEPTANCE=OFF -DLUDUS_BUILD_TESTS=OFF \
  -DLUDUS_BUILD_EDITOR=OFF -DLUDUS_PLATFORM_ENABLE_WAYLAND=OFF \
  -DLUDUS_WARNINGS_AS_ERRORS=ON
out/host-tools/venv/bin/cmake --build --preset linux-clang-release --parallel 2
./scripts/install-sdk linux-clang-release
./scripts/script-qualification --sdk out/install/linux-clang-release \
  --output out/behavior-s7-release --check
```

`--verify-only` accepts a Development or sanitized SDK and runs the same consumer
acceptance tests without publishing timing, release or iteration evidence. For
example, after building a Behavior-enabled ASan/UBSan profile, install that SDK
with `cmake --install out/build/linux-clang-asan-ubsan` and stage its prepared
redistributable dependencies with the existing installer command:

```bash
out/host-tools/venv/bin/python scripts/python/engine.py bundle-sdk-dependencies \
  linux-clang-asan-ubsan --prefix out/install/linux-clang-asan-ubsan
```

Then pass
`--sdk out/install/linux-clang-asan-ubsan --verify-only`. The benchmark targets
inherit the installed SDK's sanitizer flags and stay exception-free.

Each invocation creates a separate `run-*` directory beneath the requested
`out/` location. It copies and relocates the SDK and project, generates local
presets, lists selectable configure/build/test presets, then performs a real
configure/build/test. `--check` also checks benchmark formatting and every
consumer translation unit with the pinned clang-tidy. Successful runs publish
`evidence.json` and atomically update `current.json` with its SHA-256; failed runs
leave diagnostic files and preserve the previously published pointer. Reports
are consistency evidence for trusted local builds, not signed attestations.

## Iteration and shipping checks

A saved Luau edit changes the encounter's threshold from two interactions to
three. The installed cooker publishes a new immutable package, and a fresh
provider process loads it and observes the changed behavior. The reported metric
is **save → cook → fresh-process provider observation**, with cook and observation
subtimes. It is not native compilation, GameHost hot reload, or an Editor UI
latency measurement. An invalid strict edit must preserve the old candidate,
which is executed again. A layout-only graph edit must reuse its cook key.

The Release payload contains the statically dispatched GameHost player, a
shipping-source acceptance executable, notices and runtime licenses. The latter
executes the sample's actual `src/game.cpp` against the
[door replay fixture](#door-replay-fixture). Its expected threshold is test
input: the project's own CTest passes `--threshold 2` for the saved build, and
qualification packages the edited project and passes `--threshold 3` from the
extracted payload. The GameHost player independently proves headless startup.

Packaging strips native debug sections, checks all ELF dependencies against the
existing closed Linux system-library policy, and audits **unstripped** executable
symbols for unselected compiler, AST, CodeGen and Qt dependencies. The ZIP is
extracted and checked against the file/hash/mode inventory. Both executables run
from the extracted directory while copied SDK/project directories are hidden and
loader override variables are removed. This proves the declared system ABI plus
payload is sufficient on the qualification machine. The paired cook retains its
current S4 debug profile; this slice does not claim stripped Luau debug metadata.

## Door replay fixture

The authoring task is "make the door open on the third interaction", starting
from the saved two-interaction build. The game invokes the structured sequence
asset `0x100`; its `If` node `0000000000000030` governs the `DoorOpen` command.
`examples/scripted-game/benchmarks/door_fixture.h` states the task's inputs and
outcomes without reading that asset, its generated script or provider output:

| Part | Contents |
| --- | --- |
| Host input | Per tick: `idle`, `press`, `hold`, `release` or `focus-loss`. A key held across a focus change stays suppressed until a genuine release and press, as Ludus::Input reports it. Only `press` is a fresh interaction. |
| Journey | 14 reviewed ticks from no interactions and a closed door: presses at ticks 2, 5, 7, 10 and 14, a held tick after the third press, and a focus change while held. Each row lists the interaction count and the door commands for thresholds 2 and 3. Threshold 3 opens at tick 7 with exactly one command. |
| Checkpoint | Saved after tick 6: two fresh interactions with the key released. A fresh generation restored from it must finish the journey exactly like uninterrupted play. |
| Matrix | Every valid sequence of up to four events after the checkpoint, 120 in all, each in a freshly restored generation. Expected: interactions grow by fresh presses only, and the door command publishes once, on the press that reaches the threshold. The matrix runs only when the target reached the reviewed checkpoint state. |

Two drivers replay the same fixture. `scripted_game_qualification --replay
<package> <threshold>` loads a cooked candidate into an isolated provider, loads
a fresh VM for every generation and never touches a running game.
`scripted_game_release_verify --threshold <n>` drives the packaged game through
its game API; each restore goes through the candidate, validate and commit path
of a reload. Both print one JSON report:

| Field | Meaning |
| --- | --- |
| `journey`, `restored` | `first_divergent_tick` (0 when matched) and, on a difference, the tick's `input` with `expected` and `observed` interactions, commands and door state. |
| `matrix` | `seeded`, the number of `sequences` and `failures`, the `shortest` failing input and its first `divergence`. |
| `why` | Answers for each [why-case](#explain-a-missing-door-opening): whether it `run`, its `execution`, `nearest` and `earliest` decisions, the `rejection` status of a rejected request, and whether the answer is `consistent` with the reviewed one. |
| `passed` | All replays matched, the matrix ran, and every why-case that ran is consistent. |

Both reports add the [two-instance variant](#two-door-instances) as
`instances`. The packaged report also adds the SDK build `identity`, the embedded
`package` key, the number of game `generations` and
`single_door_checkpoint_restored`. Exit status 7 means that the replay ran and
differed from the fixture; other nonzero statuses are tool failures. The
`scripted_game_door_replay` test replays the accepted build at threshold 2.

Qualification checks each candidate before it replaces the qualified build:

1. The accepted two-interaction cook against threshold 3 opens early, at tick 5,
   and leaves the matrix unseeded.
2. A strict-valid narrow rule (threshold 4) misses the third press at tick 7; the
   shortest failing matrix input is a single `press`. The report links the rule
   to its node and generated line through the candidate's cook source map.
3. An invalid threshold (11) fails to cook, keeps the published pointer, and the
   retained candidate replays with an unchanged report.
4. The repaired rule (threshold 3) passes every replay. It is saved into the
   qualified project, which rebuilds its Release players. The build must cook the
   same package key that the replay checked before packaging and extracted-payload
   execution.

Evidence records each candidate's key, report, rule link and why-case answers
under `door`, and the packaged replay under `release.executions`. These are
automated checks of the task's mechanics, not observations of a human author.

Thanks to Martin Monperrus's
[Bootstrapping Coding Agents, author preprint §4.2](https://arxiv.org/html/2603.17399v1#S4.SS2)
for writing complete observable behavior down before checking independent
implementations, and to Porfirio et al.,
[Authoring and Verifying Human-Robot Interactions, UIST 2018](https://pages.cs.wisc.edu/~aws/papers/uist18.pdf),
for checking reachable interaction states against declared rules. Ludus applies
both to one small, enumerated corpus.

### Explain a missing door opening

The why-cases ask one question: why is the door still closed at tick 7, where
the requested rule opens it? Each replays the journey's first seven inputs in a
fresh generation under host conditions that the fixture controls:

| Case | Host condition | Requested rule (threshold 3) |
| --- | --- | --- |
| `journey` | None; the control. | Opens at tick 7. |
| `quiesced` | The second press, at tick 5, arrives while the encounter is quiesced, as during an activation. The game consumes the input edge without invoking the rule. | Closed: the third press reaches the rule with two interactions. |
| `rejected` | The door is locked at tick 7: the host invokes the rule without the door capability. | Closed: the rule requests the door and command admission rejects it with `MissingCapability`. |

The replay records, per tick, whether the rule ran, and from the provider's
diagnostic whether it requested the door and the admission status. The answer
uses these records and the journey inputs only:

- **Nearest decision.** The last evaluation at or before tick 7: `below-threshold`
  (the rule ran and requested nothing), `rejected`, or `opened`.
- **Earliest failed prerequisite.** The first fresh press that never reached the
  rule (`not-evaluated`), else the first rejected request, else the threshold at
  the nearest evaluation.

Both carry the tick, the interaction count after it and the generation's
execution. The narrow rule's `journey` case and the repaired rule's `quiesced`
case show the same result: three presses and a closed door at tick 7. The
narrow rule fails at the threshold at tick 7. The repaired rule's earliest
failure is at tick 5, where the press never reached the rule. Qualification
checks each candidate's answers against a reviewed table and links a
`below-threshold` decision to the `If` node and a `rejected` one to the
`DoorOpen` request line through the cook source map.

The packaged player sees a rule run as an advance of its published invocation
tick. The game publishes the last invocation's door request, its operation and
admission status, in its checkpoint, so the player reports the same decisions
as the provider. It runs `quiesced` through its own Quiesce and Resume. For
`rejected` it holds the game's lock action (A or Left) with the tick 7 press;
the game then invokes the rule without the door capability. Its answers must
match the repaired provider's, including `rejected` with `MissingCapability`.
Without a source map the player reports the rule path as unavailable. A
replay target that records no request evidence would report `unrecorded`
where the provider reports `below-threshold` or `rejected`, and `undetermined`
for an earliest prerequisite that only request evidence could identify.

Thanks to Andrew J. Ko and Brad A. Myers for
[Designing the Whyline, CHI 2004](https://www.cs.cmu.edu/afs/cs.cmu.edu/Web/People/marmalade/papers/Ko2004Whyline.pdf) and
[Finding Causes of Program Output with the Java Whyline, CHI 2009](https://faculty.washington.edu/ajko/papers/Ko2009JavaWhylineUI.pdf).
Both start from a missing output and walk back through recorded decisions to
the conditions that prevented it. Ludus answers one fixed question about one
door from a bounded trace, not from a full execution history.

### Two door instances

The two-instance variant checks which instance's state a shared rule evaluates.
Two doors with stable instance IDs 1 and 2 share the `Door` label and the same
structured sequence. Each has its own declared state and door slot. The
interleaving leaves the first door one press short of the requested threshold
and the second door two short. Then each receives one more press:

| Row | Press on | Interactions (1, 2) | Requested rule opens | Accepted rule opens |
| --- | --- | --- | --- | --- |
| 1 | 1 | 1, 0 | none | none |
| 2 | 1 | 2, 0 | none | door 1 |
| 3 | 2 | 2, 1 | none | none |
| 4 | 1 | 3, 1 | door 1 | none |
| 5 | 2 | 3, 2 | none | door 2 |

The provider replay runs the five rows in one generation. It then reruns them
with a checkpoint after row 3 and finishes rows 4 and 5 in a restored
generation. After every row it compares both doors' interaction counts,
commands and door states with the table. Each admitted door command must name
the receiving instance's own door slot. The report gives, for each run, the
first divergent row, the receiving `target`, the differing `instance`,
`own_target`, and the `expected` and `observed` values. The narrow rule misses
door 1 at row 4. The accepted rule opens door 1 early at row 2.

The packaged sample game has both doors. Space interacts with door 1; holding D
or Right while pressing Space selects door 2. The Release verifier runs the
same table through the game API. Its restore goes through a schema 2
checkpoint, created by the game's own candidate, validate and commit path.
Each door's interaction count and door state come from that checkpoint; a
command applies to the door its entity argument names, and `own_target` fails
when another door's count changed. The single-door journeys, the Editor
debugger journey, the browser player and the Windows consumer still use door 1
and stay as the control.

#### Sample checkpoint schema

The game writes schema 2: tick, door 1 applied commands, previous held actions,
execution, door 2 applied commands, the last door request's operation and
status, and door 1's encoded state size, each a little-endian `uint64`. Both
doors' encoded states follow. `examples/scripted-game/src/checkpoint_layout.h`
owns the offsets. The game still restores a schema 1 checkpoint from the
single-door game into door 1, with door 2 closed, so a reload from an older
module keeps its progress. The Release verifier builds a schema 1 body and
reports `single_door_checkpoint_restored`.

### Seed a replay from Play

An author's Play run can seed the door replay. The sample's debug module keeps
a bounded trace for each generation: the initial tick and both doors' counts,
then up to 48 entries. Each held-action change at an Update is an `edge`
entry with its frame. Each Script Debug press is an `interact` entry. Each
completed invocation is a `decision` entry with its tick, door, interaction
count, applied commands and door request. The trace restarts when behavior
restarts or a checkpoint is restored. The Script Debug `trace` action returns
it with the session, execution, package key and provider.

A capture, `ludus.play-capture` version 1, adds the reviewer's expected
command count and tick and a bookmark: the interaction to stop before, the
asset and the line. **Capture Play** in the Editor and `play_capture.py` in
qualification write the same file. A capture is incomplete while it misses
the expectation or bookmark, was taken with an invocation stopped, starts
from a restored checkpoint, dropped entries past 48 or pressed more than once
in one request. An incomplete capture is saved and marked, but it is not
evidence. A capture of another package or provider is a mismatch and needs a
fresh capture; no repair applies.

Replay turns the entries into held-action frames: each edge is a frame, and a
Script Debug press becomes a release, an interact press and the held state
again. `scripted_game_qualification --replay-trace <package> <frames>` replays
them in an isolated provider, and `scripted_game_release_verify --trace
<frames>` replays them through the packaged game. Both print the decisions in
the trace's row form, so they compare directly with the capture.

The debugger can only issue an unlocked press on door 1. Before restarting
behavior or launching a headless host, bookmark replay reports the first fresh
press that selected door 2 or held the lock. A modifier change while interact
stays down has no effect on that press. The capture remains usable by both
frame replay targets above. To revisit the rule in the debugger, capture a run
with Space alone or **Interact**.

The Linux qualification job captures three Script Debug presses of the
repaired build through its headless GameHost, with a bookmark at the door rule
before the third. The reviewer's statement is one command, on tick 3. The job
checks:

- the capture's decisions meet the statement, and the provider replay of the
  repaired package reproduces them exactly;
- the narrow candidate's provider replay applies no command, so it fails;
- a capture taken while the next press is stopped is refused as incomplete,
  and a capture checked against the narrow package is a mismatch;
- two bookmark replays stop at the rule line with the same tick, two
  interactions and no staged command, and resuming the second reproduces the
  captured decisions;
- the extracted Release player's trace replay reproduces them too.

The report's `play` object holds the capture, its digest, the frames, the
refusals, both provider replays and the bookmark stops. A hidden Editor
journey runs **Capture Play**, the refusal of an incomplete capture, two
bookmark replays and the mismatch after a reload. Its regressions for the
capture file run with the Editor tests.

#### Show whether the door rule ran

**Summarize Rule Activity** in Script Debug is opt-in and reads the same
trace; it does not change the game. For the running execution it counts fresh
interact presses, rule evaluations, evaluations that requested no door
command, admitted door commands and rejected door requests. Those answers
separate no fresh input, an evaluated rule that did not request the command
and a rule that produced it. The receiver's rejection of a locked door counts
as rejected, not admitted. The panel keeps the last four executions' counts
beside their execution identity, so counts from before a reload or restart are
not merged with the new execution. Truncated, restored or pending evidence is
named in the line. The Editor regressions check each category; the hidden
journey checks the counts after three presses and after a reload. Replay and
Linux Release expectations do not read the summary. Whether a summary beside
the rule is worth separate work is a question for the supervised authoring
trial.

## Remaining S7 acceptance

Production completion needs a named game's CPU and iteration budgets; actual
scheduler and waiting-task scale; game-derived GC pause and heap budgets measured
with the [collector fields](#collector-pauses); representative human
designer author/review/debug/edit evidence, including timed door-task trials that
use the fixture above as their oracle and authors' use of the
[why-case answers](#explain-a-missing-door-opening) and
[instance identities](#two-door-instances); and release qualification on each
selected physical device and platform. S6's unimplemented backend/device gates
remain dependencies. Further language providers, JIT and VM worker pools still
require measured game needs. The first reference report establishes the tool and
methodology for those decisions, without turning fixture numbers into product
requirements.
