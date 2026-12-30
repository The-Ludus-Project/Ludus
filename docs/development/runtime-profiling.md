# Runtime profiling

Ludus runs a fixed set of runtime scenarios on a schedule and keeps their
measurements, Perfetto traces and logs as CI artifacts. This guide covers the
local command, the scheduled workflow, how to read a report and how to add a
scenario. Build-time measurement is separate; see [Build Profiling](build-profiling.md).

Timings are **reported, never gated**, on both shared GitHub-hosted runners and
self-hosted [device lanes](#controlled-device-lane). A run fails only when a
scenario is incorrect: a non-zero exit, a timeout, a missing or malformed trace,
an incomplete sample set, output the runner cannot parse, or a software
rasterizer where a GPU was declared. This follows the hardware/performance lane in
the [engineering quality architecture](../architecture/engineering-quality.md#4-validation-lanes-and-scheduling):
timing gates need controlled hardware and a calibrated variability bound. The
device lane provides the hardware; [Toward a timing gate](#toward-a-timing-gate)
describes the calibration that has to come first.

## Run it locally

Prepare the Profile preset once, plus the pinned shader tools for the world demo
scenarios:

```bash
./init.sh --cli linux-clang-profile --preset-only --with-tests
```

```bash
./scripts/shader-probe bootstrap
```

Then build and run every scenario this host supports:

```bash
./scripts/profile-engine
```

The default preset is the host's `-profile` preset (`linux-clang-profile` or
`macos-clang-profile`). The command configures that preset with the CMake options
the selected scenarios declare, builds only their targets, runs each scenario's
warmups and measured repetitions, and writes `out/runtime-profile/<preset>/`.

| Option | Effect |
| --- | --- |
| `--list` | List scenarios, owners and required capabilities. |
| `--scenario ID` | Run only this scenario (repeatable). It must be runnable on this host. |
| `--capability NAME` | Declare a capability the runner cannot detect, such as `editor` for prepared Qt editor dependencies, `presentation` for a desktop session or a GPU class `gpu-<class>` (repeatable). |
| `--device TEXT` | Declared adapter, OS and driver identity, recorded in the report. Required with a GPU class. |
| `--repetitions N` | Override every scenario's measured repetitions (1–50). |
| `--baseline FILE` | Compare medians against an earlier `report.json`. |
| `--output DIR` | Write elsewhere. The runner only replaces a directory it created. |
| `--no-build` | Run already-built executables. |

For example, on a macOS desktop session:

```bash
./scripts/profile-engine --capability presentation --baseline out/previous/report.json
```

To include the GPU scenarios, declare the machine's GPU class and identity:

```bash
./scripts/profile-engine --capability presentation --capability gpu-apple-m5 --device "Apple M5 (8 GPU cores), Metal, macOS 26.6"
```

A GPU class is `gpu-` followed by a short lowercase name for the adapter family
(`gpu-apple-m5`, `gpu-nvidia-rtx4090`). Declaring one also provides the `gpu`
capability that GPU scenarios require; `gpu` cannot be declared on its own, so
every GPU report names its device. `gpu` means a hardware-backed adapter,
physical or virtual; CPU software rasterizers such as llvmpipe are rejected. A
virtual GPU names itself in its class and identity, as the hosted macOS lane's
`gpu-apple-paravirtual` does, because its timings are not hardware evidence.

## Output

| Path | Contents |
| --- | --- |
| `report.json` | Schema 1 report: commit, dirty state, preset, compiler, host identity, [host conditions](#host-conditions), CI run and runner identity, capabilities, device identity, and per-scenario metrics (median, min, max, relative spread and every sample). With `--baseline`, also per-metric deltas. |
| `summary.md` | The same results as Markdown tables; the workflow appends it to the job summary. |
| `traces/` | Chrome/Perfetto JSON. Startup keeps each measured launch under `<scenario>-run-<index>.json`. Other trace scenarios keep the last measured run as `<scenario>.json`. Open these in [Perfetto](https://ui.perfetto.dev). |
| `logs/<scenario>-<run>.log` | Combined stdout/stderr of every warmup and measured run. |

Metric names are paths: `iterations=10000/workers=4/median_ns`,
`case=xxh3_64/ns_per_operation`, `scope=WorldTick/p95_ns`,
`R7/layers=8/merge=1/gpu_duration_median_ns`. Names ending in `_ns`
or `ns_per_operation` are nanoseconds. Every scenario also reports
`process/wall_ns`. Scenarios that use the Perfetto scope parser report each
scope's `count`, `median_ns`, `p95_ns` and `max_ns`, plus `frames/count`
and the median, p95 and maximum interval between consecutive
`LUDUS_PROFILE_FRAME()` markers. The marker placement defines the observation
point. Each other instant marker reports its `mark=<name>/count`. Percentiles
use the nearest-rank convention shared with `scripts/benchmark-rhi`.

An interval counts as long when it exceeds 1.5 times the run's median interval.
Read the two shares together to distinguish frequent delays from rare stalls.

- `frames/long_interval_fraction` counts long intervals divided by all intervals.
- `frames/long_interval_time_fraction` divides the full duration of those long
  intervals by the elapsed time between the first and last markers. When all
  markers coincide, both shares report zero.

For example, 99 intervals of 1 ms and one of 101 ms give a p95 of 1 ms.
Only 1% of intervals run long, yet that stall occupies 50.5% of the measured
time. A uniformly slow run has a slower median and no long intervals.
These CPU marker intervals include pacing and scheduling. A missed refresh
can double the interval under FIFO presentation. Use
[#3016](https://github.com/The-Ludus-Project/Ludus/issues/3016) for
backend-reported display timing.

Each `max_ns` or `interval_max_ns` sample is the longest observed value in one
measured repetition. The Markdown row's **Median** gives the typical
repetition's maximum and its **Max** gives the longest sample across all
measured repetitions. Use these rows to spot a single stall that leaves p95
steady. Reproduce the suspected workload in a controlled run to locate it in
the trace. The saved trace is from the last measured repetition and may come
from a different run than the stall. Older baselines simply lack these rows.

Reports identify the percentile method as `nearest-rank`. Historical reports
without that marker used a lower rank that understated p95 for some sample
counts. The first comparison with such a baseline keeps median comparisons and
omits p95 deltas; subsequent runs compare matching conventions.

A metric is marked **notable** against its baseline when all of these hold:

- the median moved by at least 10%;
- the measured repetition ranges do not overlap;
- for trace-derived timings, the shift is at least 250 ns. Trace timestamps are
  quantized by the platform clock (41.67 ns per tick on Apple Silicon).

Shares, the metrics whose names end in `_fraction`, compare by absolute
difference instead, because a baseline of zero has no relative change. They
are notable when the repetition ranges do not overlap and the median moved by
at least one percentage point. The summary shows their change in points.

"Notable" is a prompt to look at the traces, not a regression verdict. Compare
like with like: the summary warns when the baseline host or declared device
identity differs.

The report's `device` object records three views of the GPU, so a reader can
check that a lane measured what it claims:

| Field | Source |
| --- | --- |
| `declared` | `--device`, written by whoever registered the lane. |
| `gpu_classes` | The declared `gpu-<class>` capabilities. |
| `system_reported` | The OS report: `system_profiler SPDisplaysDataType` on macOS (model, vendor, cores, Metal family; no display serials), `vulkaninfo --summary` on Linux when installed. Best effort and empty when unavailable. |
| `engine_adapters` | The adapter the RHI actually selected, decoded from the scenarios' `R7ADAPTER` observation: name, vendor and device IDs, software classification, raw driver version, driver kind and native ID, driver name and info, and conformance version. Unavailable driver values are null. |

GPU scenarios fail if the engine selects a known software adapter, or if the
adapter, enabled profile or backend changes between runs.

### Host conditions

Background load, power source and CPU frequency policy move timings between
sessions on the same host. The report's `host_conditions` object records what
the host reports, best effort, and `null` for anything it does not:

| Field | Source |
| --- | --- |
| `power_source` | `ac` or `battery`: a `Mains` supply in `/sys/class/power_supply` on Linux, `pmset -g batt` on macOS. `null` on desktops and virtual machines that report no supply. |
| `cpu_frequency_governors` | The distinct `cpufreq` scaling governors across CPUs on Linux, such as `performance` or `powersave`. |
| `cpu_boost` | Whether frequency boost is enabled: `cpufreq/boost`, or the inverse of `intel_pstate/no_turbo`, on Linux. |
| `low_power_mode` | macOS Low Power Mode from `pmset -g`. |
| `load_average_1m` | The one-minute load average at the start and end of the run. A high value means other work shared the host. |

The summary prints these conditions. With `--baseline`, it warns when power
source, governors, boost or Low Power Mode differ from the baseline's; a
condition either report lacks is not compared. Rerun both sides under the same
conditions before acting on a change. The runner records conditions and does
not change them: fix the governor or close other applications yourself before
a comparison.

## Qualify a bounded CPU hitch capture

The native World replay uses the real CPU-only World demo model, the normal
JobSystem profiler hooks and the existing Perfetto JSON exporter. Build it in
the optimized **Profile** preset. The fixture is opt-in and requires no shader
compiler, graphics device or editor. It can also be built in the
`tests/sdk_consumer/gameplay_agents` project against a profiling-enabled
installed SDK using the same `LUDUS_BUILD_HITCH_FIXTURE` CMake option.

```bash
cmake --preset macos-clang-profile -DLUDUS_BUILD_HITCH_FIXTURE=ON
cmake --build --preset macos-clang-profile --target ludus_world_hitch_replay
python3 scripts/python/hitch_profile.py run \
  out/build/macos-clang-profile/apps/world_demo/ludus_world_hitch_replay \
  out/hitch-qualification --build-id "$(git rev-parse HEAD) macos-clang-profile"
```

On Linux, substitute `linux-clang-profile`. Use a new output directory for
each run. The executable accepts a scenario, `off`, `record` or `export`, and a
trace path. The driver saves the trace set, per-frame tick samples and query
counts, build and trace identities, and the observer-effect samples. It rotates
recording modes across repetitions. Frame tails use consecutive CPU loop
boundaries. File serialization runs after the measured loop and is timed
separately. These are CPU workload measurements, with no presentation or
overlay, and have no calibrated platform performance threshold.

The fixture budget is 3 ms. Frame 48 is the named comparison anchor; the fixed
hitch adds 5 ms inside one call to `HitchFixedCall`. Frame IDs refer to
intervals ending at the corresponding boundary. The pressure case wraps the
same two-chunk slab used by the incomplete case. The earlier pressure should
retain the six intervals before the trigger, while later pressure should
mark part of that window unavailable. The export records the slab's exact
bytes and the count of overwritten events. Those bytes exclude the export
buffers and are independent of total elapsed recording time.

Open `delay.json` and `control.json` in [Perfetto](https://ui.perfetto.dev).
Search for `HitchComparisonAnchor` to find the report's anchor, then open the
`HitchFixedCall` slice on the main thread. Use the offline comparison to
recompute counts and durations from the exact raw events, including the
original `traceEvents` row indices. A matched-frame call-count delta of zero
and inclusive and exclusive deltas of approximately 5 ms are expected.

```bash
python3 scripts/python/hitch_profile.py compare \
  out/hitch-qualification/delay.json out/hitch-qualification/control.json \
  --expect out/hitch-qualification/matched.json
python3 scripts/python/hitch_profile.py compare \
  out/hitch-qualification/incomplete.json out/hitch-qualification/control.json \
  --expect out/hitch-qualification/matched-incomplete.json
```

Use `--before 2` to narrow the window, or `--scope HitchWorldQuery` to inspect
a different operation. A previously saved report from the wider window will
fail the `--expect` check. The trace JSON uses microseconds with fractional
precision. The offline query converts those timestamps to integer nanoseconds.
It leaves unavailable rows out of the matched count and keeps scope identity
and Chrome event row indices beside the measured costs.

The driver also checks the following comparisons against their scheduled work:

- Single-frame and repeating World queries report executed calls and verify the
  tick replay hash against equivalent controls. Separate interventions remove
  the extra queries and the coincident distractor. Only removing the extra
  queries should clear the hitch.
- The isolated and clustered trials replay the same World ticks and queries,
  then export a controlled frame-marker timeline through the ordinary recorder.
  Each complete capture has 95 intervals. The raw median and p95 are exactly
  5 ms and the raw maximum is exactly 30 ms in both captures. The shared
  budget is 20 ms. The isolated case crosses it on frame 48 and the cluster
  crosses it on frames 48, 49, and 50. The partial capture begins at boundary
  49 and counts only the observable crossing on frame 50. These are scripted
  frame timestamps. The measured observer-effect runs continue to use
  the monotonic CPU clock.
- Worker captures start from frame 48, inspect its main-thread `JobSystem::Wait`
  and follow the existing `JobDispatch` flow into `HitchRequiredJob` and from it
  into `HitchPublishForFrame`. The drill-down exposes dispatch-to-start,
  execution and wait times, exact flow IDs and the related raw event rows.
  Separate cases move the delay from execution to the worker queue, remove each
  job's delay in turn, and make flow evidence unavailable by shrinking the slab.
- The path report compares increased selection frequency with unchanged
  frequency and increased cost. The ordering report requires three consecutive
  comparable frames to establish a sustained reversal. The lag report searches
  three frames on either side of the hitch and reports signed offsets. Incomplete
  continuity leaves lag and ordering unavailable.
- The action-aligned test replays the same headless input turn twice, applying
  the delay at the turn and during the preceding idle stretch. The
  [native route fixture](#compare-a-hitch-at-the-native-doorway-and-during-idle)
  compares the doorway and idle cases in the Metal player.

### Compare a hitch at the native doorway and during idle

Use the existing scripted two-World Metal route in a profiling-enabled native
player. It presents the same route in three runs with no injection, a doorway
injection at route frame 17, and an idle injection at frame 3. The two injection
runs wait 200 ms on the CPU immediately after the scripted input stage. Use a
100 ms budget for this route fixture. The fixture verifies that all three runs
present the same World, spawn, pose, and sampled pixel on each frame.

```bash
cmake --preset macos-clang-profile -DLUDUS_BUILD_SHADER_WORKER=ON
cmake --build --preset macos-clang-profile --target ludus_first_person_player
python3 apps/first_person_player/tests/route_fixture.py \
  out/build/macos-clang-profile/apps/first_person_player/ludus_first_person_player \
  --hitch-output out/native-route-hitch
```

The output includes the cooked inputs, raw Perfetto exports, and report.
Compare the interval ending at each injection, the largest interval, and the
chronological frames over budget. The report also gives steady-frame median
and p95 excluding the idle probe and both doorway transitions. The boundary timestamps
are taken on the CPU after a successful presentation return and before the
fixture's pixel readback. The named probe precedes the injected wait and the
consuming simulation step. Perfetto boundary IDs are one greater than the
zero-based route frame numbers. This fixture measures CPU frame timing. The
participant and display-response work is tracked in
[#1838](https://github.com/The-Ludus-Project/Ludus/issues/1838).

### Recheck the exact frame and worker schedules

Use the same executable to record just these cases.

```bash
python3 scripts/python/hitch_profile.py run-scheduled \
  out/build/macos-clang-profile/apps/world_demo/ludus_world_hitch_replay \
  out/hitch-scheduled --build-id "$(git rev-parse HEAD) macos-clang-profile"
```

Recheck either the focused output or the full replay output offline.

```bash
python3 scripts/python/hitch_profile.py check-scheduled out/hitch-scheduled
```

The query reads the original Perfetto events. For the frame comparison, it
checks each complete interval against the injected schedule and recomputes
median, nearest-rank p95, maximum, and the chronological list above budget
without quantizing timestamps.

For the short-worker comparison, start at frame 48 in
`worker-short-before.json` and `worker-short-after.json`. Both worker graphs
publish their completion in that frame. The fixture orders the independent
completion before the measured `JobSystem::Wait` in the first run and opens its
worker gate after Wait begins in the second. Both variants keep the required
graph and its completion flow. A fixed frame pacing deadline gives the two
graphs the same capture window. The frame's measured Wait joins the required
graph. The independent graph is joined during teardown.

The frame bucket lists both tasks as candidates. The exact query uses the
`HitchWaitForFrame` scope and each `JobDispatch` flow ID to recover dispatch,
execution, and completion rows. The report records wait and completion times
relative to frame start, the false candidates in the frame bucket, and query
time. In `worker-short-missing.json`, the fixture suppresses only the start
event for the required completion flow. Both job scopes remain visible and
the conclusion is unresolved.

The optional live analysis trial passes a bounded stream of per-frame query
counts to a fixture-owned consumer. It compares its peak and coverage to the
offline count derived from the raw CPU scopes. The stalled variant fills the
summary queue and counts its lost observations. The report includes queued
bytes, analysis time and all frame samples for the recorder-off, recording,
live and stalled variants. The raw trace retains its own slab and reports
its own coverage.

For a review handoff, record a claim and the evidence that could change it.
For example, compare the hypothesis that the required worker delayed frame 48
with the hypothesis that the nearby independent worker was responsible.
Predict which intervention clears the frame budget before opening
`worker-undelayed.json` and `worker-no-other.json`. Check the main-thread
wait and its dependency flow in `report.json` against the row indices in
`worker-delay.json`. Use `worker-missing.json` to record which conclusion
remains unresolved when the required endpoints are unavailable. Supply the
trace hashes and saved comparison with a review so a second contributor can
verify it without the producer's build directory.

## Find hot code with a sampling profiler

A Perfetto trace shows which scope and which frame are slow. It cannot show
which line or instruction inside an uninstrumented call costs the time. Answer
that second question with the platform's sampling profiler. Run it on the same
Profile build and scenario command, then confirm the fix in the scenario's
millisecond medians.

1. **Pick the scope from the trace.** Open the scenario's trace and find the
   scope whose median, p95 or maximum moved. Sampling then shows which calls
   inside that scope take the time. A sampler averages over the run, so it
   cannot show a single slow frame; the trace remains the tool for spikes.
2. **Run the scenario command under the sampler.** Each scenario's
   `executable` and `arguments` in the manifest form the command. The
   executable path is relative to `out/build/<preset>/`. Record a separate run:
   sampling slows the program, so its timings are not scenario measurements.
3. **Read callers, then lines.** Check which callers reach the hot function
   before you change it. In the source or disassembly view, the most-sampled
   instruction is often just after the slow one: out-of-order execution and
   sample skid move samples. A load from memory that missed the cache often
   shows up as cost on the instruction that uses its result.
4. **Test a memory hypothesis with counters.** When the hot instructions are
   loads from scattered objects, count cache misses before changing data
   layout. Compare the counts before and after the change.
5. **Confirm in milliseconds.** Rerun `./scripts/profile-engine` with
   `--baseline` and the original report. Accept the change only when the
   **notable** rule in [Output](#output) reports it. A smaller shift may be
   noise.

On macOS, record with Instruments' Time Profiler from the command line, then
open the trace in Instruments:

```bash
xcrun xctrace record --template 'Time Profiler' --output out/sampling/containers.trace \
  --launch -- out/build/macos-clang-profile/tools/container-bench/ludus_container_bench
```

```bash
open out/sampling/containers.trace
```

Add `--trace-output` paths only to scenarios that declare `trace`, as the
runner does. To sample the Profile editor, start it with
`./scripts/editor --preset macos-clang-profile` and pass `--attach <pid>`
instead of `--launch`. Apple Silicon keeps frame pointers, so call stacks need
no extra build options. For counters, record the same command with
`--template 'CPU Counters'`. Its default **CPU Bottlenecks** mode divides
cycles into useful work and delivery, processing and discarded bottlenecks.
To sample L1 data-cache misses, switch the template's mode in Instruments and
save it as your own template.

On Linux, record with `perf` and read the result in `perf report` or Hotspot.
Clang omits frame pointers in optimized x86-64 builds, including the Profile
preset, so walk stacks with DWARF unwind information:

```bash
perf record --call-graph dwarf -o out/sampling/world-headless.data -- \
  out/build/linux-clang-profile/apps/world_demo/ludus_world_demo --headless --frames 2000
```

```bash
perf report -i out/sampling/world-headless.data
```

For counters, repeat the command under `perf stat`, which reports the spread
across its runs:

```bash
perf stat -r 5 -e cycles,instructions,cache-references,cache-misses,branch-misses -- \
  out/build/linux-clang-profile/apps/world_demo/ludus_world_demo --headless --frames 2000
```

`perf` may need the machine owner to lower `kernel.perf_event_paranoid`. Shared
hosted runners and most virtual machines expose no hardware counters, so record
counters on a physical machine or a [device lane](#controlled-device-lane).
DWARF unwinding copies part of each sample's stack and makes large files; keep
recordings short. Whether the Linux Profile preset should keep frame pointers
instead is tracked in
[#3019](https://github.com/The-Ludus-Project/Ludus/issues/3019).

Thanks to Tony Albrecht,
[*Profiling: Measurement and Analysis*](https://www.riotgames.com/en/news/profiling-measurement-and-analysis),
Riot Games Technology blog, 6 February 2018 ("Measuring the Units" and
"Profiling the Code"). This workflow adopts its pairing of an instrumented
trace with a sampling profiler, its caution about sample attribution on
out-of-order CPUs, and its step of testing a cache-miss hypothesis with
counters before changing data layout. Its millisecond and frame-variation
advice is already the policy in [Output](#output) and
[Toward a timing gate](#toward-a-timing-gate).

### Investigate a CPU hotspot with AMD uProf

On a physical Linux x86-64 host with a supported AMD CPU, use
[AMD uProf](https://www.amd.com/en/developer/uprof.html) when timer samples or
aggregate counters leave a specific question about a hot instruction. For
example, Instruction-Based Sampling (IBS) can help identify which loads are
associated with cache misses in a hot World query. Check which collection
modes the installed tool exposes for that CPU and OS.

AMD's [uProf 6.0 User Guide, §9.5.3](https://docs.amd.com/r/en-US/57368-uProf-user-guide/9.5.3.-Options)
documents an explicit DWARF call-stack mode for the optimized Linux Profile
build. From the repository root, launch the same `world-headless` command
used in the perf example:

```bash
mkdir -p out/sampling/uprof
AMDuProfCLI info --list collect-configs
AMDuProfCLI collect --config ibs --call-graph dwarf -o out/sampling/uprof \
  out/build/linux-clang-profile/apps/world_demo/ludus_world_demo --headless --frames 2000
```

Open the generated session directory in uProf or pass its path to
`AMDuProfCLI report -i`. Keep the matching executable and debug information.
Check that the expected World tick callers appear before interpreting samples
by call path. If IBS is unavailable or unwinding is incomplete, record that
limitation and use the perf recipe above. Treat the sampled run as diagnostic
evidence and measure any fix with a separate scenario baseline.

For an editor stall, identify the relevant scope with an
[Editor CPU recording](editor-workspace.md#recording-cpu-and-gpu-profiling),
then sample the Profile editor while repeating the same action. For CPU work
in a game, target the game's executable or process. To analyze the shipped
Windows build, use the exact Release executable and its matching
[PDB from the symbol payload](game-packaging-publishing.md#install-a-release-payload-and-its-symbols).
For Radeon graphics pass analysis, use the
[external Radeon GPU profiling workflow](../architecture/graphics-debugging.md#external-radeon-gpu-profiling).

### Sample a Windows build with PIX

On Windows, take a PIX Timing Capture with CPU sampling. Launch the same
Windows build and command you would otherwise trace, for example the
[World demo's Windows command](../examples/world-demo.md#windows-direct3d-12).
Note its build flavor, and compare samples only between runs of the same
flavor. In the Timing Capture options, enable **CPU Samples** in the **CPU**
section and choose a rate. Microsoft lists 1k, 4k and 8k samples per second;
higher rates add overhead.

PIX resolves sampled functions from the executable's PDB. Microsoft
requires PDBs linked with `/DEBUG:FULL`: functions shown as unknown can mean
a `/DEBUG:FASTLINK` PDB. When you open the capture away from the build
machine, add the PDB directory under **PDB Search Paths** or set
`_NT_SYMBOL_PATH`, then reload symbols. Check that the expected World tick
callers resolve before you read the samples.

Ludus sends its CPU scopes to Perfetto, not to PIX. A Timing Capture shows
Ludus's names only for GPU work, in the `Ludus/Frame` and pass regions on the
D3D12 command list. Find the slow scope and its thread in the Perfetto trace
first. Then select that thread and time range in PIX. Read the aggregate in
**Range Details** with **Item Type** set to **Sampled Functions**, as a stack
tree or a function list. The **Source Analysis** tab maps samples to source
lines; the attribution cautions above apply. Treat the sampled run as
diagnostic evidence and measure any fix with a separate scenario baseline.
Record the PIX version, sample rate and build flavor with the capture.

Thanks to Brian Rasmussen and the Microsoft PIX team,
[*PIX 1803.25 – GPU Occupancy, CPU sampling, automatic shader PDB resolution, and more*](https://devblogs.microsoft.com/pix/pix-1803-25/)
(27 March 2018, "CPU sampling in timing captures"). That release added CPU
samples to Timing Captures to show code that PIX events do not cover; Ludus
uses it for exactly that, because its CPU scopes are not PIX events. The option names,
rates and PDB requirements come from Microsoft's current
[CPU samples guide](https://learn.microsoft.com/en-us/windows/pix/timing-captures/analyze-cpu-samples)
and [PDB symbol configuration](https://learn.microsoft.com/en-us/windows/pix/timing-captures/configure-pdb-symbols).
This recipe has not yet been run on a physical Ludus Windows host; that run
is part of [Windows D7 qualification](https://github.com/The-Ludus-Project/Ludus/issues/1273).

## Check a GPU budget on target hardware

Choose a minimum supported device, a renderer profile, an internal render
resolution and a presentation target before tuning a representative scene.
At 60 FPS the presentation interval is about 16.67 ms (`1000 / 60`). Choose a
rendering budget below that interval and state the intended headroom. Record
the actual adapter, backend, OS and driver, internal and output pixel extents,
scene and camera route, build profile, and refresh or frame cap. Keep power
mode and measurement conditions comparable. On thermally constrained hardware,
warm up with representative play and check sustained performance as well as
short captures.

1. In the [native World viewport](editor-workspace.md#recording-cpu-and-gpu-profiling),
   record **Both** while exercising the scene. In Perfetto, use completed frame
   samples for the GPU budget and named physical pass samples to investigate
   where time went. Keep the sample count and coverage beside the duration
   distribution. Report unavailable or incomplete timings explicitly. Pass
   intervals can overlap and may omit work outside the measured submissions.
2. Use **Play This World** in a separate window for the [World demo adapter](editor-workspace.md#save-recovery-and-play)
   if the scene uses that adapter. The game's render path can differ from the
   editor's. The demo's native [`--pacing-report`](../examples/world-demo.md#run-the-application)
   measures frame-loop intervals. An SDK app can opt into the
   [RHI timing probe](../architecture/profiling-final.md#basic-gpu-timing-for-perfetto)
   to measure its own GPU submissions.
3. Repeat the same workload with the [verified Release package](editor-game-releases.md)
   on the physical target. Record the archive hash and the measurement scope.
   Report available GPU durations and observed frame intervals independently.
   When app telemetry is unavailable, use a supported external profiler such
   as [Metal System Trace in Instruments](https://developer.apple.com/metal/tools/)
   for a macOS Metal app.
   When testing a lower render resolution or cheaper rendering profile, change
   one setting at a time and repeat the route to compare cost and image quality.

Thanks to Roberto Lopez Mendez, [*GPU Processing Budget Approach to Game
Development*](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/gpu-processing-budget-approach-to-game-development)
(Arm, 2017), for the device, frame-rate and resolution budgeting method. The
article's shader-core frequency calculation gives a theoretical throughput
estimate for the selected GPU. Ludus uses measured elapsed time on the target
for workload evidence. On Mali, offline compiler estimates for the exact
shader variant can help investigate register spills and pipeline cost, with
application measurements from [Arm Performance Studio](https://developer.arm.com/tools-and-software/arm-performance-studio).

### Find what limits an expensive pass

Ludus's timings say which pass costs the most, not why. To find the cause,
use a hardware-counter profiler for the adapter, such as NVIDIA Nsight Graphics,
AMD [Radeon GPU Profiler](../architecture/graphics-debugging.md#external-radeon-gpu-profiling),
PIX on Windows or the Xcode Metal tools. Work from the top down:

1. **Choose one pass.** Record **Both** as described above and rank the
   `GPU/Pass/<name>` samples by median. The pass names are also the native
   debug labels (Metal command groups, and Vulkan debug-utils labels and D3D12
   PIX regions where available), so the same name finds the pass in the
   external profiler. A merged
   physical pass contains several authored passes, and work submitted outside
   the frame command buffer, such as ray-query batches, has no pass sample.
2. **Find the busiest hardware units.** In the profiler, select the pass's
   region and read each unit's achieved throughput as a percentage of its
   peak: shader cores, texture/L1, L2, memory, raster output and so on. Note the
   few busiest units and the texture and L2 hit rates. Unit names and counter
   definitions differ between vendors and tool versions.
3. **Decide from the top unit's percentage.** Above about 80%, the pass is
   throughput-bound on that unit: remove work from it, for example fewer
   instructions, fetches or bytes per pixel. Below about 60%, the GPU is idle or
   stalled: look for idle gaps between passes, low shader-core occupancy and
   long memory-latency stalls before reducing work. Between the two, check both.
   These bands are the article's rules of thumb for NVIDIA GPUs, not Ludus
   thresholds.
4. **Change one thing and measure again.** Keep the scene, camera, render size
   and build profile fixed. Compare the pass's Ludus timing before and after,
   and keep both external captures with the result.

GPU clocks can change between runs and with temperature. Some profilers fix
the clock for the measured range; Ludus's own timings use whatever clock the
GPU is running at. Compare medians within one session, alternating the two
variants as `scripts/benchmark-rhi` does, rather than across separate runs.
Ludus records frame passes on one queue and has no asynchronous compute
path. Check the profiler's queue view for other work running at the same time,
such as a separately submitted compute or ray-query batch.

Thanks to Louis Bavoil, [*The Peak-Performance-Percentage Analysis Method for
Optimizing Any GPU Workload*](https://developer.nvidia.com/blog/the-peak-performance-analysis-method-for-optimizing-any-gpu-workload/)
(NVIDIA Technical Blog, 2019), for the top-down method: frame breakdown by
marker range (Steps 2–3), per-unit throughput as a percentage of peak and
the 80% and 60% decision bands (Section 4.2 and Summary), and the idle and
stall investigation (Section 5). The article uses NVIDIA's Range Profiler and
NVIDIA unit names. Ludus applies the method to its own pass labels and timings,
leaves hardware counters to the vendor tools, and has not yet checked the
workflow on NVIDIA hardware ([#2193](https://github.com/The-Ludus-Project/Ludus/issues/2193)).

### First-room macOS Release budget pilot

Build the pilot from a prepared macOS checkout with a matching installed Release SDK.
The fixture uses the World demo's first-room extraction at tick zero, its quad renderer,
linear scene target, tone mapping and surface composite. The camera holds the authored
view, doubles its orthographic span, then holds a 1.5× span reserved for validation.
Each hold warms up for 300 presented frames and records the following 1,200 frames.
The target is 60 Hz. Each hold must have all 1,200 completed GPU samples and a
nearest-rank p95 at or below **12.5 ms**, leaving about 4.17 ms of frame headroom.
Missing a hold or a timing makes the GPU verdict inconclusive. A completed hold
over budget makes a fully sampled configuration a miss. Record present-return
intervals separately. They include CPU scheduling and exclude display scanout.

Use a 2× Retina display and keep the 480 × 320 point window on that display.
The Metal drawable and intermediate targets scale together, with the compositor
mapping to the same 960 × 640 backing area. Compare 960 × 640, 720 × 480 and
480 × 320. Keep geometry fixed. If reducing the resolution changes authored-view
p95 by at least 0.25 ms and 10%, fit the fixed-geometry intercept, internal pixel
count and nonblack pixel count to the authored and wide views. Check absolute
p95 prediction error and false under-budget decisions on the withheld view.

```sh
python3 tests/scenes/gpu_budget/package.py out/metal-budget
app="$PWD/out/metal-budget/extracted/MetalBudget.app/Contents/MacOS/MetalBudget"
for pair in full-timed half-timed medium-timed full-disabled; do
    size=${pair%-*}
    "$app" "$size" "${pair#*-}" >"out/metal-budget/$pair.bin" || exit 1
    python3 tests/scenes/gpu_budget/analyze.py "out/metal-budget/$pair.bin" "$size" out/metal-budget/evidence || exit 1
done
python3 tests/scenes/gpu_budget/estimate.py out/metal-budget/evidence
```

The archive hash printed by the package command identifies the measured binary.
Capture the matched Development comparisons using the native editor's
`[.metal-budget-preview]` case with `LUDUS_EDITOR_PROFILING_CAPTURE` set to a
new absolute JSON path, and a separate-window `ludus_world_demo --level
apps/world_demo/levels/first-room.world.json --frames 1200 --frame-rate 60 --pacing-report`.
The editor records its preview with Both, and the Development player advances
simulation. The package freezes simulation to control the submitted geometry.

#### Apple M5 first-room result

The 8-core Apple M5 (Mac17,3, 16 GiB) on macOS 26.6 (25G72) passed at all three sizes. The app
selected Metal on Apple M5. Both attached displays ran at 60 Hz with 2× backing.
The package did not record which display contained the window. It ran with
AC power and Low Power Mode off. macOS reported fair thermal state before and
after each capture. Other desktop applications were active. Each run presented
4,500 frames over approximately 82 seconds, including warm-up. Inputs and
geometry stayed fixed across sizes. Each counted frame drew 60 visible quads in
one instanced draw, then two full-screen indexed quads for tone mapping and
presentation, for three draws and 124 triangles in total.

| Internal and Metal drawable | GPU p95 in ms, authored / wide / held-out | Worst hold p95 present-return interval | Completed GPU samples | GPU verdict |
| --- | --- | ---: | ---: | --- |
| 960 × 640 | 1.772 / 1.401 / 1.397 | 17.033 ms | 3,600 / 3,600 | Pass |
| 720 × 480 | 1.576 / 1.265 / 1.592 | 17.600 ms | 3,600 / 3,600 | Pass |
| 480 × 320 | 1.228 / 1.188 / 1.190 | 17.382 ms | 3,600 / 3,600 | Pass |
| 960 × 640, timer disabled | Unavailable in every hold | 17.495 ms | 0 / 3,600 | Inconclusive |

The renderer owner can retain full resolution for this room on this device.
Reducing to half resolution saved 0.544 ms (31%) at authored-view p95 with the
same geometry. The [full-resolution image](gpu-budget-evidence/full.png) and
[half-resolution image](gpu-budget-evidence/half.png) preserve room layout and
colors. Diagonal edges have coarser steps in the smaller render. The full-size
timed and disabled textures were byte-identical for each camera hold. The
frame-loop owner can investigate scheduling and presentation if a p95
present-return interval within 16.67 ms is required. Enabled and disabled
pacing distributions overlap. This single run per setting does not isolate a
causal instrumentation cost. The measurement owner should enable timing or
collect a supported trace for a GPU verdict on a timing-unavailable run.

Triangle count alone gives the same prediction across the three resolutions.
The six training observations gave a fixed-geometry p95 estimate in ms of
`1.105 + 0.262 × internal megapixels + 0.999 × nonblack megapixels`.
The held-out errors at full, medium and half size were 0.108, 0.262 and
0.015 ms. None of the three predictions falsely passed the budget. All three
measured values were well below it, so this pilot leaves prediction accuracy
near the threshold untested.

The [measurement archive](gpu-budget-evidence/apple-m5-first-room.zip) contains
the per-frame CSVs, all twelve display textures, quantiles, withheld estimates,
environment and package manifest. Times are elapsed nanoseconds in the CSVs,
and unavailable durations are blank. The extracted archive SHA-256 was
`3407136f50d732043b19a5f04ec6df939987735c64c67fccb2e8f42403f19b2f`.
The SDK used Clang 23.1.3, arm64 Release at engine base
`9def10d461343b26e56560e0728508eaa1052770` with the bundled Cocoa startup
fix. The archive also records the installed Platform library hash.

The Development comparisons used the same first-room source. The native Cocoa editor
opened the World through its adapter, showed the authored camera in Albedo shading,
and recorded five seconds in Both mode. It completed 153 of 153 eligible frame
timings (p50 1.211 ms, p95 4.371 ms, p99 5.572 ms), plus 306 physical pass samples.
Submission timestamp intervals had p50 34.632 ms and p95 36.350 ms. The trace
contains no compositor or scanout intervals. This comparison used Development
editor objects from SDK manifest revision `62f86866e782009f6d20985bdd932b192078570a`
and the pilot's capture fixture.

The separate-window Development player ran the current World player sources against
installed Clang 23 Development SDK `bba94d8774`, with a 60 Hz cap and the
normal 960 × 640 point window. It presented 1,200 frames. A second 1,200-frame
run confirmed the player window was onscreen after activation. Its 1,198 reported
present-return intervals had p50 99.998 ms, p90 100.624 ms and p99 103.601 ms.
The cadence is consistent with the player's 10 Hz occlusion policy. The report
does not expose the per-frame visibility decision or standalone GPU durations.
The player/platform owner can trace visibility and pacing policy selection on
this desktop. Both play logs and the editor trace are in the measurement archive.

#### Energy per counted presentation

**The original archive cannot establish energy per frame.** The
[#1510 archive](gpu-budget-evidence/apple-m5-first-room.zip) has one timed
run per setting, relative return intervals and screenshots. It contains
neither meter readings nor a shared timestamp for joining a meter to
successful presentations. See the [separately qualified live replay](#live-first-room-replay-on-apple-m5)
for the [#1837](https://github.com/The-Ludus-Project/Ludus/issues/1837)
measurements and the limits of that comparison.

Recompute the available evidence with
`python3 tests/scenes/gpu_budget/audit_energy.py`. Each row spans 1,200
return intervals, starting with the gap from the last warm-up return.
The rate describes the completion-polled fixture. A gap longer than 1/60 s
does not establish a dropped display frame.

| Setting | Hold | Seconds | Returns/s | Gap p95 ms | Gaps over 1/60 s | GPU p95 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Full | Authored | 20.150 | 59.553 | 16.938 | 641 | 1.772 |
| Full | Wide | 20.083 | 59.752 | 16.882 | 623 | 1.401 |
| Full | Held out | 20.108 | 59.677 | 17.033 | 616 | 1.397 |
| Half | Authored | 20.017 | 59.949 | 16.967 | 637 | 1.228 |
| Half | Wide | 20.333 | 59.017 | 17.038 | 620 | 1.188 |
| Half | Held out | 21.128 | 56.796 | 17.382 | 598 | 1.190 |

##### Capture a comparable pair

1. For the original fixture, verify `shasum -a 256 game.zip` against the hash above. Use the extracted
   app and commands above with `full timed` and `half timed`. Alternate
   full–half and half–full blocks on the same Mac. Retain the command line,
   binary identity, raw traces, conditions and matched PNGs for each run.
   Hold the foreground display, brightness, refresh rate, AC supply, power
   mode, background load and thermal state fixed. For a wall meter exclude
   battery charging and discharging. Measure idle with the game closed.
2. Freeze the counter boundary, resolution, window error bound, mean power
   ceiling and window plan before capture. Keep the 60 Hz target, 12.5 ms
   GPU p95 limit and complete three-hold timing qualification above. Check
   room layout and colors against each corresponding reference image, allowing
   coarser half-resolution edges. Keep the 960 × 640 backing area fixed.
   The setting changes both internal and drawable size. Start with the
   authored hold. For the two-window trial confirm the wide view produces a
   repeatably different workload before using it as the second window.
3. For `scope=fixture` label the two observable markers within each warmed
   hold and record zero ticks. The binary polls for completion every frame
   even with GPU timing disabled. It cannot verify equivalent gameplay or
   a stop and resume. For `scope=standalone` separately retain the qualified
   Release archive hash (`standalone_sha256`) and evidence path (`qualification`).
   Verify normal overlap, compare rate and p95/p99 gaps with instrumentation
   on and off, and repeat the route and image checks. Freeze the input replay,
   start and end state identifiers and completed simulation ticks. For
   `stationary`, stop input at a named checkpoint for equal durations in the
   foreground, hold the viewpoint and pacing, then resume to the same endpoint.
4. Align counter readings and successful drawable events or accepted present
   submissions on one nanosecond clock. Save the mapping, its worst-case
   uncertainty and the trace loss count. Include between-frame time. Keep warm-up,
   camera changes, image readback and teardown outside every interval. Use
   cumulative joules at the exact markers, or zero and the measured total
   for a window meter. Include alignment error in the energy bound. Do not
   infer counts from a cap, loop iterations or `EndFrame`. A whole-system
   meter supports only whole-system conclusions.

##### Read and reproduce the paired report

Generate a **synthetic** input example and run the same reporter used for
captures. The example exercises the decision rules without measuring a Mac.

```sh
mkdir -p out
python3 tests/scenes/gpu_budget/example_energy.py > out/controlled.json
python3 tests/scenes/gpu_budget/energy.py out/controlled.json
python3 -m unittest discover -s tests/scenes/gpu_budget
```

For a real report replace the example path with the archived capture JSON.
Use the example's `plan`, game-closed `idle` and ordered `blocks` structure.
For each measured run add its actual archive SHA-256 as `package` and the
corresponding `analyze.py` JSON as `gpu_budget` (or the same three-hold
summary from the standalone qualification). The reporter checks all three
holds even for a single energy window. The plan lists windows in replay
order. Each window supplies `range_ns` and
`counter_j` endpoint pairs, observed `markers`, completed `ticks`, trace
`coverage_ns`, `lost_events`, and ordered `events` pairs of successful event
time and matched completed GPU duration, both in ns. Include events around
the markers. Attach the `screenshot` path and record the human `quality`
verdict. Set `complete` only after checking the endpoint and `resumed` only
after a successful stationary trial. These declarations, the clock mapping
and the underlying instrument coverage need independent review.

The report counts events in `[start, end)` and excludes a block for uncertain
assignment, missing evidence or unequal work. It reports gross joules,
watts (joules / seconds), and nJ per output pixel (joules × 10⁹ / counted
frames / 960 / 640). The route sums just the selected active windows.
It never bridges the gaps between them. Stationary comparisons use joules
per equal stop even when there are no frames. Individual frame or pass
energies cannot be recovered from a window total.

| Controlled block | Order | Full J / events | Half J / events | Half − full J/event |
| --- | --- | ---: | ---: | ---: |
| 1 | Full then half | 17 / 120 | 16 / 120 | −0.008333 |
| 2 | Half then full | 16 / 118 | 17 / 120 | +0.006073 |
| 3 | Full only | Missing partner | — | Excluded |
| 4 | Half then full | — | 59 of 60 wide ticks | Excluded |

Pool summed joules over summed counts for each setting. Here full uses
33/238 and half 33/240 J/event. Half's apparent saving of 0.00116 J/event
falls inside the larger run range of 0.00833 J/event. The report requires
both orders and a difference exceeding that range plus both settings'
worst per-event error bounds. It also checks total joules for matched work.
GPU p95 favors full (2 vs 3 ms). Both route means pass 10 W, yet full draws
11 W in the authored window and half draws 11 W in the wide window. Repeat
the interleaved experiment independently to check half for authored and
full for wide. No runtime setting changes follow from this example.

Give a reviewer the report alone. Ask which setting the observations support,
what the meter covers, which rows justify the choice and what run would resolve
uncertainty. Check the answer against the paired rows, window limits and
quality checks. Record the answer and revise misleading wording before using
the report to select a setting.

**Reader check, 13 December 2026.** At the maintainer's request, a separate
AI agent read only the measured and controlled text reports, without a
walkthrough. This checks one agent's interpretation. It provides no
evidence about human comprehension.

The reader recommended neither setting for the live route. It identified
the device-wide GPU model, accepted submissions, both passing image and
budget checks, and the difference below the decision threshold. It proposed
repeating both orders with better counter timing or a lower-error meter.
Checking the raw rows confirmed its savings estimates for half of 0.486
and 0.166 mJ per submission in blocks 1 and 3. Block 2 failed clock
alignment even though its GPU samples were complete.

In the controlled example the reader identified the whole-system boundary,
the ordering reversal, both excluded blocks and the nominal saving inside
the observed range. It proposed independently testing half for authored
and full for wide. Those choices match the two 11 W failures above.
The reader also distinguished the stationary result from the active route.
Its feedback led to separate labels for aggregate and window verdicts,
an explanation of long gaps at the pacing target, and a note identifying
the blocks reserved for stationary play.

Thanks to Lou et al., [*Energy Profiling in Games*](https://doi.org/10.1109/MS.2025.3646195),
for the frame metric, Johnsson and Akenine-Möller,
[*Measuring Per-Frame Energy Consumption of Real-Time Graphics Applications*](https://jcgt.org/published/0003/01/03/paper.pdf)
(§§3.1 and 5.2), for including idle gaps and testing forced completion, and
Akenine-Möller and Johnsson, [*Performance per What?*](https://jcgt.org/published/0001/01/03/paper.pdf)
(§2), for pixel normalization.

##### Live first-room replay on Apple M5

The [replay evidence](gpu-budget-evidence/apple-m5-energy.zip) includes
meter brackets, surface-counter observations, tick and state hashes, the
raw timing CSVs, display images and AC, display and thermal observations.
Use `python3 tests/scenes/gpu_budget/replay_energy.py out/repeat` after
extracting the archive into `out`. The trial is report-only.

**Neither setting earns a recommendation.** In two complete blocks, half
used 21.871 mJ per accepted submission and full used 22.197 mJ. The
0.326 mJ difference was smaller than the 0.816 mJ threshold, which
includes the larger within-setting range (0.283 mJ for full, 0.038 mJ
for half) and both settings' alignment allowances. Pooled GPU p95 favored
full at 11.384 ms versus 11.597 ms. Both settings passed the image check,
4 W mean GPU ceiling and 12.5 ms GPU p95 limit in both windows. There
is no measured reason to switch settings by camera. A repeat on a quieter
desktop with better characterized counter latency could resolve the ranking.

| Block and order | Full J / submissions | Half J / submissions | Half − full mJ/submission | Verdict |
| --- | ---: | ---: | ---: | --- |
| 1 full then half | 26.8062 / 1,200 | 26.2227 / 1,200 | −0.4862 | Both pass |
| 2 half then full | — | — | — | Full read took 14.887 ms. Half had an event inside the uncertainty margin. |
| 3 half then full | 26.4667 / 1,200 | 26.2678 / 1,200 | −0.1658 | Both pass |

| Block | Window | Full W / mJ per submission / GPU p95 ms | Half W / mJ per submission / GPU p95 ms |
| --- | --- | ---: | ---: |
| 1 | Authored | 1.329 / 22.203 / 8.022 | 1.318 / 22.009 / 6.150 |
| 1 | Wide | 1.349 / 22.474 / 0.240 | 1.302 / 21.696 / 6.709 |
| 1 | Route | 1.339 / 22.338 / 2.853 | 1.310 / 21.852 / 6.524 |
| 3 | Authored | 1.321 / 22.053 / 4.595 | 1.312 / 21.921 / 12.359 |
| 3 | Wide | 1.323 / 22.058 / 12.126 | 1.312 / 21.858 / 12.130 |
| 3 | Route | 1.322 / 22.056 / 11.802 | 1.312 / 21.890 / 12.153 |

The repeat held the two displays at 2× and 60 Hz on AC, battery at 80%
without charging, Low Power Mode off and thermal state fair at both ends.
Other desktop work continued. The app requested foreground activation,
but focus and brightness were not independently logged. Treat the readings
as gross device-wide GPU model estimates on this desktop. The game-closed
reference was 6.5819 J in 5.0110 s (1.3135 W). The archive retains each
pre-launch reading, including the one before the rejected second block.

Authored ticks 360–960 and wide ticks 1,860–2,460 each span 600 updates
and 600 accepted submissions. The route sums these two windows with their
idle gaps. It excludes the stop, warm-up, transitions and readbacks.
Full and half change both internal and drawable size from 960 × 640 to
480 × 320 in the same 960 × 640 backing area. Authored and wide covered
537,600 and 134,400 nonblack pixels at full size. The three matched camera
images preserved room layout, color and object positions, with coarser
edges at half size. Each replay image matched its corresponding control
byte for byte. Every included run had 1,200 completed GPU samples in
each of the three holds, including the held-out camera.

For the instrumentation check, the full and half controls returned
59.976 and 59.254 times/s with p95/p99 gaps of 18.343/18.792 and
18.239/18.622 ms. With timing and event logging, block 1 returned
59.971 and 59.898 times/s with gaps of 18.230/18.682 and
18.202/18.604 ms. These are whole-hold diagnostics across the three
cameras. The report separately counts observed counter increments in the
meter windows. Gaps longer than 16.67 ms occurred with both settings.
Neither return cadence nor GPU time establishes display cadence.
Across the accepted active routes the rate was 59.925–59.957 submissions/s,
with 590–610 of 1,198 gaps over one target period. Whole-hold return
rates in block 3 were 58.557 and 59.973/s. These observations cannot
isolate the effect of instrumentation from changes in background load.

###### Foreground stationary play

**Neither setting has a demonstrated energy advantage at this checkpoint.**
Two matched pairs on the physical M5 averaged 0.7432 J at full size and
0.6539 J at half size per three-second stop. Half used 0.1386 J less in
block 9 and 0.0400 J less in block 10. The mean difference of 0.0893 J
exceeded the observed within-setting ranges (0.0276 J full, 0.0710 J
half). Adding the two 0.16 J alignment allowances to the larger range
gives a 0.3910 J threshold. The result is inconclusive.

| Block | Setting in run order | Stop J | Stop s | Mean W | Accepted submissions | GPU p95 ms | Game closed J / s | Idle W | Stop − idle W |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 9 | Half | 0.61842 | 3.002300 | 0.2060 | 180 | 0.418 | 1.15669 / 5.005374 | 0.2311 | −0.0251 |
| 9 | Full | 0.75697 | 3.001307 | 0.2522 | 180 | 0.767 | 1.20429 / 5.006182 | 0.2406 | +0.0117 |
| 10 | Full | 0.72939 | 3.001592 | 0.2430 | 180 | 0.458 | 1.01794 / 5.004642 | 0.2034 | +0.0396 |
| 10 | Half | 0.68941 | 3.001347 | 0.2297 | 180 | 0.636 | 1.32197 / 5.005551 | 0.2641 | −0.0344 |

All four stops passed the image, power and GPU timing checks. Each
had 30 or 31 foreground observations including the bracketing samples,
with at most 106 ms between observations. The nearest counted or adjacent
event was over 6.5 ms from either edge, beyond the 4 ms uncertainty margin.
These are accepted Metal submissions. The energy totals include the time
between them and stay separate from the active route totals.

The text report's “W above idle” column retains the original 1.3135 W
game-closed reference. The table here also shows the game-closed interval
immediately before each launch, measured on the same displays with AC
power and the same thermal class. Idle readings varied between launches.
The gross counter covers all GPU activity on this M5, including other
desktop work. Subtracting idle cannot isolate the game's contribution.

For stationary play, MetalBudget advances one tick per frame with no
player input from local tick 961 through 1,320. In the authored view,
the meter spans the checkpoint after tick 1,020 through tick 1,200.
The pilot keeps the actual duration within 4 ms of three seconds and
never rescales the energy. The script resumes input at tick 1,321.
All replays reached tick 4,500 with state `b56b861b3aaf77c4`.

The [archive](gpu-budget-evidence/apple-m5-energy.zip) retains all attempts.
Blocks 1–3 lacked focus observations. In block 3 full reached only tick
1,194. Blocks 4 and 5 recorded the game outside the foreground while the
screen was locked. Block 5 stopped before half. Blocks 6 and 7 lost focus
with the screen unlocked. In block 7 half reached tick 1,198 and full
reached tick 1,136. Full also lacked one authored GPU sample.

Block 8 had verified focus, matching checkpoints and 180 submissions per
stop. Full lacked its last GPU timing in the held-out camera, so the
report excludes the pair from the comparison. The active comparison
above still uses only blocks 1 and 3.

To repeat the stop trial, leave the Mac unlocked and keep MetalBudget
in front. Use the same package and condition logger described below.
After preparing `out/trial` and `record_conditions`, compile the archived
`out/foreground.swift` with
`xcrun swiftc out/foreground.swift -o out/foreground`. Start
`out/foreground > out/trial/focus.txt` in another terminal before the first
launch and stop it after the last run. It samples whether MetalBudget is
frontmost about every 100 ms. The reporter requires positive observations
bracketing and throughout each stop with no gap over 250 ms. In
`trial.json`, append each ordered pair to `stop_only` and map each run name
to `focus.txt` under `foreground`. Block 4 used direct execution. Later
blocks used Launch Services with a named pipe for the event stream.

```sh
for run in 8-full-replay 8-half-replay 9-half-replay 9-full-replay 10-full-replay 10-half-replay; do
    pair=${run#*-}
    record_conditions > "out/trial/$run.conditions"
    PYTHONPATH=tests/scenes/gpu_budget python3 out/launch.py "$package" "out/trial/$run" "${pair%-*}" replay || exit 1
    record_conditions >> "out/trial/$run.conditions"
done
```

###### Package and reproduction

**Package decision, 13 December 2026.** The maintainer accepted the
independently qualified standalone package from
[PR #3382](https://github.com/The-Ludus-Project/Ludus/pull/3382) for
[#1837](https://github.com/The-Ludus-Project/Ludus/issues/1837).
The #1510 hash identifies the reference workload only. The measured
package has its own hash and qualification below.

The original archive was unavailable. Rebuilding the historical sources
with the Cocoa fix produced the same SDK metadata, engine lock and release
configuration but a different executable. The frozen rebuild SHA-256 was
`a58824224551f6bba44208cc17bd3f9719bc1ea6d2b08235858f80744f20697e`.
The first live replay SHA-256 was
`fa268246b85d43b487e36bf94542f533e140865321ccc9af86a0e5a465b47eda`.
All four initial runs reached the same endpoint, but between three and six
of 3,600 GPU timings per run were still pending. Individual meter reads
took up to 49.1 ms. One wide interval spanned 14.167 s for 600 ticks.
Both blocks are excluded. Run the reporter on `out/initial` for their
readings and rejection reasons. That directory includes the source
differences from the repeat.

The repeat used
`76affcd8b8cc7df204dae3808211b58902f00e092e1f88b7b3672c3ed11013bb`.
It requested only the GPU channel and read the previous timing after the
next frame's update, just before rearming the probe. Neither change waits
for GPU completion. This is a scripted Release workload. Its results apply to its own pacing.

To reproduce the measured source combination, start in an isolated copy
at `9def10d461343b26e56560e0728508eaa1052770`. Apply the changes through
`93effea61` to `modules/platform`, `apps/world_demo` and
`tests/scenes/gpu_budget`. Build and install the macOS arm64 Release preset
with Clang 23.1.3, warnings as errors and ccache off. Use the current
`pilot.cpp` with that checkout’s `package.py` and `WorldPilot.cmake`.
Set `CMAKE_PREFIX_PATH` to the absolute `out/conan/macos-clang-release`
directory for FreeType and HarfBuzz. Run `package.py out/standalone` there.
From the current tree set `package` to that absolute working directory.
The archive includes the Swift helper used to log the displays, thermal
class and power mode. The following commands also remove the battery ID.

```sh
mkdir -p out/trial
xcrun swiftc out/conditions.swift -o out/conditions
record_conditions() {
    date -u
    out/conditions
    pmset -g batt | sed -E 's/\(id=[0-9]+\)//'
}
for run in c-full-control c-half-control 1-full-replay 1-half-replay 2-half-replay 2-full-replay 3-half-replay 3-full-replay; do
    pair=${run#*-}
    record_conditions > "out/trial/$run.conditions"
    python3 tests/scenes/gpu_budget/capture_energy.py "$package" "out/trial/$run" "${pair%-*}" "${pair#*-}" || exit 1
    record_conditions >> "out/trial/$run.conditions"
done
```

Before replaying a new dataset, use the archived `trial.json` as the plan.
Freeze the settings, power ceiling, uncertainty, sequence and expected states.
Supply the actual package hash, expected condition lines and independently
reviewed control PNG hashes. Retain all attempts. Do not select the idle
reading or an order based on which setting appears to win.

Each camera hold advances 1,500 simulation ticks with one update per frame
and no forced GPU completion inside the loop. The player reverses direction
every 30 ticks, acting at each turn. Input stops for local ticks 961–1,320
and resumes through the hold end. The guard disappears during warm-up.
The live room has 59 visible quads. Readbacks follow the holds.
The control omits timing, counter observation and event export. Replay
polls the previous GPU sample once. A pending sample stays unavailable.
The Metal surface counter advances when the
backend commits a command with a drawable queued for presentation.
The timestamp records when the app observes that increment. There is
no scanout measurement.

The counter is the macOS 26.6 IOReport Energy Model channel named
`GPU Energy` in nJ. It covers GPU activity across the device, including
other desktop work. The channel is private and uncalibrated. The unit
does not establish accuracy. Never add the overlapping mJ channel.
Thanks to [macmon](https://github.com/vladkens/macmon) and the
[SiliconScope channel map](https://github.com/si-software-lab/siliconscope/blob/main/docs/ioreport-channels.md)
for identifying the group and unit differences.

Use the midpoint of each counter read bracket on the same uptime clock
as the event stream. The pilot allows 4 ms either side and rejects a read
longer than 8 ms or an event inside that margin. The 0.16 J sensitivity
allowance assumes up to 20 W across both 4 ms edges. It covers software
alignment only. The model’s internal update latency and absolute error
are unknown. These observations cannot identify a particular pass.

## Scheduled workflow

[`.github/workflows/performance.yml`](../../.github/workflows/performance.yml)
runs nightly at 03:17 UTC on `main` and can be started manually from the
**Actions → performance → Run workflow** button, selecting the lanes (`all`,
`hosted` or `device`), optional scenario ids and a repetition override. Named
scenarios must be runnable on every selected lane; for example, `world-presented`
and the GPU scenarios fail the Ubuntu lane, which has neither `presentation` nor
a GPU. GitHub runs schedules from the default branch only, so a
change to the workflow takes effect after it lands.

| Lane | Runner | Preset | Declared capabilities |
| --- | --- | --- | --- |
| `ubuntu` | `ubuntu-24.04` | `linux-clang-profile` | `editor` (headless, no GPU) |
| `macos` | `macos-15` | `macos-clang-profile` | `editor`, `presentation` (hosted macOS already presents Metal frames in CI) and `gpu-apple-paravirtual`, with a `--device` identity naming the virtual GPU |

The hosted macOS lane runs the GPU scenarios every night on GitHub's paravirtual
Metal GPU. That catches benchmark breakage (an image mismatch, a crash, an
incomplete sample set or missing GPU timings) within a day, at no cost. Its
timings show only large trends: the GPU is virtual, shared and changes with the
runner image, so they are not evidence about any real adapter.

Each lane:

1. Prepares the locked Profile preset with the Editor, using the shared native
   or macOS setup action and the pinned shader tools. Both lanes measure CPU
   texture conversion; macOS also measures the native editor viewport.
2. Downloads the `runtime-profile-<lane>` artifact from the most recent completed
   run on `main` as the baseline, if one exists.
3. Runs `./scripts/profile-engine` and appends `summary.md` to the job summary.
4. Uploads `out/runtime-profile/<lane>/` as `runtime-profile-<lane>` with 90-day
   retention, even when a scenario failed.

The workflow never runs on pull requests and is not a required check. To compare
a branch, run the command locally on the same machine for the base and head
commits, then pass the base `report.json` as `--baseline`. For a change to GPU
performance, use a real GPU and run both sides in one sitting, on mains power
with other applications closed. Check the [host conditions](#host-conditions)
in both summaries. On the base commit:

```bash
./scripts/profile-engine --capability gpu-apple-m5 --device "Apple M5, Metal, macOS 26.6" --scenario rhi-ordered-graph-gpu-timing --scenario renderer-clustered-lighting --output out/runtime-profile/base
```

Then on the head commit:

```bash
./scripts/profile-engine --capability gpu-apple-m5 --device "Apple M5, Metal, macOS 26.6" --scenario rhi-ordered-graph-gpu-timing --scenario renderer-clustered-lighting --output out/runtime-profile/head --baseline out/runtime-profile/base/report.json
```

A notable change there is a prompt to repeat the pair, not a verdict; fanless
laptops throttle under sustained load.

### Lanes that found no runner

When GitHub has no hosted runner free, usually for macOS, it cancels the queued lane
before any step runs. The run's summary then lists it under **Missing hosted lanes**.
`.github/workflows/performance-runner-retry.yml` re-runs only such lanes of a scheduled
run: 15 minutes apart, at most six times, and for at most 5.5 hours. A lane that started
and failed is never repeated. The report comes from the same commit and appears as a
later attempt of the same run. If no runner turns up, **Performance runner retry** fails
and names the lane. Manual runs are not retried; re-run the lane from the Actions page.

## Weekly performance review

Reserve one investigation or optimization slot each week. The reviewer, a
developer or an agent, reads the nightly evidence, checks open performance work
in [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1), and
advances the highest-priority actionable item within the available slot. Carry
forward an active investigation before starting a new one. Pick new work in
[board order](../wiki/contribute/index.md#prioritize-roadmap-work).

Start with these measurements from `report.json`. Each reported median of a
p95 metric is the median across repetitions of their individual p95 values.

| Workflow | Scenario and metric | Use |
| --- | --- | --- |
| Editor camera navigation | `editor-viewport-navigation`, `EDVIEW/workload=<workload>/latency_p95_ns` | Review analytic-light and mesh-light workloads individually. Inspect `cpu_p95_ns`, `gpu_p95_ns`, the log's `EDVIEWPASS` rows and the trace to attribute a change. The latency metric reaches the test's new-presentation and GPU-sample observation, so it moves in display-refresh steps: a frame whose GPU work no longer fits before the next refresh adds a whole interval. |
| Engine frame pacing | `world-presented`, `frames/long_interval_fraction`, `frames/long_interval_time_fraction`, `frames/interval_p95_ns` and `frames/interval_max_ns` | Compare how often intervals run long with how much time they occupy. The frame marker follows presented frames only. Use `scope=WorldFrame/p95_ns` and the trace to inspect frame work, `scope=WorldPresent/p95_ns` for surface acquisition and presentation, and `mark=WorldUnpresentedFrame/count` for frames the renderer refused. |
| Engine simulation | `world-headless`, `scope=WorldTick/p95_ns`, `scope=WorldWater/p95_ns` and `scope=WorldTick-without-WorldWater/p95_ns` | Track the fixed simulation fixture. The room's water field is most of the tick, so review the tick without it as well; otherwise a slower phase stays hidden. Settled water runs no solver work, so read `scope=WorldWater/max_ns` and the trace before crediting a lower median to a faster solver. Inspect tick phase scopes when either moves. |

Use `renderer-view-preparation`, `editor-texture-display`, and the other module
benchmarks to investigate affected paths. Keep build and iteration costs in
[Build Profiling](build-profiling.md). The nightly runtime suite does not yet
measure launch to usable Editor, project open to first usable viewport, or
import to asset ready. Add coverage in that order unless current user impact
justifies moving another journey ahead. Keep cold and warm runs distinct and
time the point at which the user can act. Record the fixture, timing endpoints,
and capability requirements before setting a budget.

### Check for drift over four weeks or more

Each week, compare the latest hosted measurements with a fixed monthly reference
as well as the previous night. Five successive 3% increases compound to about
16% even though each step falls below the nightly threshold.

On scheduled `main` runs, the archive job copies the first successful, clean
`report.json` for each hosted lane and UTC month to the
`runtime-profile-history` GitHub prerelease. Assets such as
`ubuntu-2026-11.report.json` keep their original bytes beyond the 90-day
artifact window. The job never replaces a published asset. A missing or failed
lane can contribute on a later night without changing the other lane's reference.
Only the archive job has release write access. Manual runs, device lanes, logs
and traces stay out of this archive.

1. Download the last seven scheduled runs as described below. For each of
   `ubuntu` and `macos`, choose the newest monthly reference whose
   `created_utc` precedes the nightly measurement by **at least 28 full days**.
   A calendar month boundary alone is insufficient. If the archive has no
   eligible month yet, record a gap or use an older scheduled artifact still
   available on Actions.
2. Run the offline comparison from the checkout, substituting the lane and
   month. Keep only the runs being reviewed under the numbered directories.

   ```bash
   lane=ubuntu
   month=2026-11
   asset="$lane-$month.report.json"
   gh release download runtime-profile-history --pattern "$asset" --dir out/performance-review --skip-existing
   ./scripts/profile-engine --baseline "out/performance-review/$asset" \
       --review-drift out/performance-review/[0-9]*/runtime-profile-"$lane"/report.json
   ```

3. Read the JSON verdict, run IDs, commits and `gaps`. The command checks
   newest first and retains reasons for skipping newer runs. A different host,
   OS release, runner image, preset, compiler, device record, percentile method
   or known power or frequency setting rules out a comparison. Older reports
   may lack host conditions. Only settings known on both sides are compared.
   A changed or missing fixture, observation, metric set or unsuccessful
   scenario appears in `scenario_gaps` when other scenarios match. Reports
   predating the recorded fixture definition cannot establish fixture parity.
4. For comparable metrics, inspect both medians, the relative `fraction`
   (absolute `difference` for shares) and the [nightly notice rule](#output)
   in `notable`. Check the actual scene and timing endpoints across commits
   before attributing a change. Both drift and gaps are report-only. Reproduce
   a persistent signal with a controlled same-device base/head run before
   acting on it.

### Turn a nightly signal into work

1. **Gather the last seven completed scheduled runs on `main`.** Open the
   `performance` workflow and use the per-lane job summaries and artifacts.
   From a repository checkout with authenticated GitHub CLI access:

   ```bash
   gh run list --workflow performance.yml --branch main --event schedule --status completed \
       --limit 7 --json databaseId,createdAt,headSha,conclusion,url
   gh run download RUN_ID --pattern 'runtime-profile-*' --dir out/performance-review/RUN_ID
   ```

   Record failed or missing reports and skipped capabilities. A setup or sample
   failure is a measurement gap that needs a fix. A lane that
   [found no runner](#lanes-that-found-no-runner) is a capacity gap: record the
   night and the retry's outcome, but do not treat it as evidence about the code.
   A successful job with no physical-device lane provides hosted signals only.
2. **Check whether a change persists.** Compare successful repetitions of the
   same scenario and workload, using the same preset, compiler, host CPU, OS,
   runner image, percentile method and, where applicable, adapter and driver.
   Check the fixture and its measured endpoints when commits differ. Use the
   runner's [notable-change rule](#output) to screen changes. Compare two recent
   runs against the same earlier comparable report to see whether a step change
   persisted after the workflow adopted it as the previous-night baseline.
   Compare physical measurements with their declared budgets as well, so a
   consistently slow workload can still enter the queue. If evidence is sparse
   or the host changed, record the gap and specify the rerun needed.
3. **Track the user impact.** Reuse an existing issue when its acceptance
   covers the finding. Otherwise file a focused issue for the owning module
   or Editor workflow. Include the scenario and metric, run links and SHAs,
   absolute values and deltas, sample counts and ranges, trace evidence,
   reproduction command, and the next measurement or improvement to verify.
   Keep a recurring hosted signal provisional pending controlled reproduction.
   Add the issue to Kanban with an owner, priority and rationale following the
   contributor guide. Rank by user impact and frequency, then by the strength
   of the evidence. Track recurring measurement failures as coverage work.
4. **Validate the selected fix.** Reproduce the issue using an isolated base
   and candidate build on the same device. Alternate their repetitions, keep
   the scene, quality, build profile and input route fixed, and report the
   same metric with ranges and sample counts. For a change in one phase,
   measure the end-to-end journey too. Keep the scenario's correctness checks
   and link before and after reports from the PR and issue. Close the item
   after integration and acceptance evidence, and check the next comparable
   nightly report for recurrence.

Record meaningful changes, measurement gaps, and the selected action in the
weekly review. When all monitored metrics lack an actionable signal, carry
forward existing work or advance the next coverage item. Leave timing checks
advisory. For the [analytic-light viewport pilot](#analytic-light-viewport-pilot),
use the [controlled-device calibration](#toward-a-timing-gate).

## Controlled device lane

The `device` job runs the same command on self-hosted machines with a physical
GPU, where the GPU scenarios run and timings vary less than on shared virtual
machines. It is opt-in: without the `LUDUS_PERF_DEVICE_LANES` repository
variable the job is skipped rather than queued for a runner that does not exist.

Each lane is one entry in that variable, a JSON array:

```json
[
  {
    "lane": "macos-m5",
    "os": "macos",
    "gpu_class": "gpu-apple-m5",
    "preset": "macos-clang-profile",
    "device": "Apple M5 (8 GPU cores), Metal, macOS 26.6",
    "capabilities": "presentation"
  }
]
```

| Field | Meaning |
| --- | --- |
| `lane` | Short lowercase id; the artifact is `runtime-profile-device-<lane>`, and its previous run is the baseline. |
| `os` | `macos` or `linux`; matches the runner's default OS label (labels are case-insensitive). |
| `gpu_class` | The runner label and the declared `gpu-<class>` capability. |
| `preset` | `macos-clang-profile` or `linux-clang-profile`, matching `os`. |
| `device` | Adapter, OS and driver identity passed as `--device`. Update it, and expect a new baseline, after a driver or OS update. |
| `capabilities` | Space-separated extra capabilities; `presentation` only when the runner has a desktop session. Add `editor` to prepare and measure editor workloads; Qt must already be installed on a device runner. |

The job runs on runners labelled `[self-hosted, ludus-perf, <os>, <gpu_class>]`.
It validates the entry, prepares the Profile preset with
`./init.sh --cli --preset <preset> --preset-only --locked --with-tests --no-system-install`
and the pinned shader tools, then profiles, publishes and uploads like a hosted
lane. It installs nothing system-wide and uses no secrets.

### Trust boundary

Ludus is a public repository, so a self-hosted runner must never execute code
from a pull request or a fork. The
[engineering quality plan](../architecture/engineering-quality.md#7-reproducible-platform-setup-artifacts-and-caches)
forbids untrusted contributor code on persistent hardware agents, and says trust
admission never comes from a file the pull request supplies. The workflow
condition alone cannot provide that: a pull request controls its own YAML and
could add a job that targets the `ludus-perf` labels. Three layers apply:

1. **Workflow.** The job runs only for `schedule` and `workflow_dispatch` events
   on `refs/heads/main` of `The-Ludus-Project/Ludus`. The workflow has no
   `pull_request` trigger, read-only permissions and no persisted checkout
   credentials.
2. **Runner admission hook (the boundary).** Each device runner runs
   [`tools/ci/perf-runner-job-started.sh`](../../tools/ci/perf-runner-job-started.sh)
   as its `ACTIONS_RUNNER_HOOK_JOB_STARTED` script. It is installed outside the
   workspace and is not writable by the runner account. The runner executes it
   before any step and fails the job unless `GITHUB_WORKFLOW_REF` is
   `performance.yml` on `refs/heads/main` of this repository and the event is
   `schedule` or `workflow_dispatch`. Workflows cannot overwrite these
   `GITHUB_*` variables, so a pull-request job assigned to the runner fails
   before its code runs.
3. **Repository settings.** Set **Settings → Actions → General → Approval for
   running fork pull request workflows** to require approval for all external
   contributors. This narrows exposure but does not replace the hook.

The organization is on GitHub's Free plan. Runner groups restricted to selected
workflows require GitHub Enterprise Cloud; if the organization moves to it,
restrict the runner's group to
`The-Ludus-Project/Ludus/.github/workflows/performance.yml@refs/heads/main` as
an additional layer.

Thanks to GitHub's [secure use reference](https://docs.github.com/en/actions/reference/security/secure-use),
[pre-job script documentation](https://docs.github.com/en/actions/how-tos/manage-runners/self-hosted-runners/run-scripts)
and [variables reference](https://docs.github.com/en/actions/reference/workflows-and-actions/variables)
for these controls.

### Physical GPU suites

Hosted Linux runners have only llvmpipe, so the `gpu-device` workflow
([`.github/workflows/gpu-device.yml`](../../.github/workflows/gpu-device.yml),
[#2970](https://github.com/The-Ludus-Project/Ludus/issues/2970)) runs the GPU
test suites on a declared physical adapter. It is a second device lane with the
same three trust layers: scheduled (05:41 UTC) or dispatched `main` runs only, no
`pull_request` trigger, read-only permissions, no secrets, no persisted checkout
credentials, repository registration, and its own admission hook,
[`tools/ci/gpu-runner-job-started.sh`](../../tools/ci/gpu-runner-job-started.sh),
which admits only `gpu-device.yml` on `refs/heads/main`. A runner admits exactly
one workflow, so a machine that hosts both lanes registers one runner for each.
The lane adds no pull-request job and no batch work: it runs only after
promotion, outside the batch and its promotion concurrency group, on SDKs that
`sdk-publish.yml` has already published. Its contract tests run in the existing
tooling suite in about two seconds.

The workflow does not build the engine on the device. It tests the newest
promoted commit that has a [published SDK](continuous-integration.md#publish-prebuilt-sdks-after-promotion),
or the `commit` a manual run names, which must be in `main`'s history. Driven by
[`scripts/python/gpu_device_lane.py`](../../scripts/python/gpu_device_lane.py),
it:

1. validates the lane entry and points `VK_DRIVER_FILES` at its declared ICD,
   so a software driver cannot be selected instead;
2. checks out the tested commit, installs its Linux X64 Development SDK and the
   official LLVM archive that built it (both checked against the release
   manifest's size and SHA-256; the LLVM archive is unpacked once per digest
   under the runner's tool cache), and that commit's pinned CMake, Ninja and
   shader tools inside the workspace;
3. records the device identity from `vulkaninfo --summary`: adapter, PCI ID,
   driver (Mesa) version, kernel, OS, the host's compositor and the selected ICD.
   It fails before any test if the declared PCI ID is not visible, or if more
   than one Vulkan driver exposes it (for example RADV and AMDVLK installed side
   by side for one Radeon). A PCI ID alone then cannot name the driver under
   test; the failure lists the drivers, and declaring the lane's `icd` selects one;
4. **stage 1:** builds the renderer SDK consumer (`tests/sdk_consumer/renderer`)
   against the installed SDK and runs its CTest selection one test at a time,
   including `ludus_sdk_ray_storage_*`;
5. **stage 2** (manual runs with `engine_tests`): builds and runs the RHI,
   renderer and render-graph GPU test executables (see below);
6. writes the report, even after a failure.

The tested commit's
[`config/gpu_device_lane.json`](../../config/gpu_device_lane.json) holds the
selection, so it changes with the commit and not with the workflow, which runs
`main`'s definition. It declares each stage's CTest name pattern, label and
executables, a default deadline for tests without their own `TIMEOUT` (300 s)
and a maximum that no selected test may exceed (600 s). Known device-loss cases
stay out of the default selection, each with its issue, and the change that
fixes the issue removes its entry. None is excluded now: the Light Transformer
render tests returned to the selection when
[#2773](https://github.com/The-Ludus-Project/Ludus/issues/2773) bounded the
query that had reset the whole i915 render engine.

Results are classified per test. A test that skips with the
[uniform capability tag](gpu-coverage-ledger.md#skip-a-test-on-a-missing-capability),
such as `[capability-unavailable:inline-ray-queries]` on Intel UHD 620, is a
**capability skip** and does not fail the run. For commits from before that tag,
the selection's `capability_skips` patterns name the capability instead. A skip that names no declared
capability, a failure, a timeout or a test that did not run fails it; a
`VK_ERROR_DEVICE_LOST` in a test's output is marked in the report. The artifact
`gpu-device-<lane>` (90 days) holds `report.json` (schema
`ludus.gpu-device-report/1`), `summary.md`, `ledger.md`, `device.json`,
`vulkaninfo.txt`, and for each stage its `ctest-<stage>.log`, `junit-<stage>.xml`,
selection and build times. The report step runs
[`gpu_coverage.py`](gpu-coverage-ledger.md#generate-rows-from-a-ctest-log) over the
stages' CTest logs and the device record, and writes the run's
[GPU coverage ledger](gpu-coverage-ledger.md) rows to `ledger.md`, `report.json`
(`ledger_rows`) and the job summary.

Lanes are entries of the `LUDUS_GPU_DEVICE_LANES` repository variable; without it
the job is skipped:

```json
[
  {
    "lane": "linux-uhd620",
    "gpu_class": "gpu-intel-uhd620",
    "pci_id": "8086:3ea0",
    "device": "Intel UHD 620 (8086:3ea0), Mesa ANV, Ubuntu 26.04, shared GNOME Wayland desktop",
    "icd": "/usr/share/vulkan/icd.d/intel_icd.x86_64.json"
  }
]
```

| Field | Meaning |
| --- | --- |
| `lane` | Short lowercase id; the artifact is `gpu-device-<lane>`. |
| `gpu_class` | The runner label; runners are labelled `[self-hosted, ludus-gpu, linux, <gpu_class>]`. |
| `pci_id` | Lowercase `vendor:device` PCI ID the run must see, such as `8086:3ea0`. |
| `device` | Human-readable adapter, OS and driver identity. The report records the measured identity beside it. |
| `icd` | Absolute path of the Vulkan ICD manifest to select, or empty for the loader's default. |

#### Engine GPU test executables

Stage 2 runs the `gpu`-labelled CTest cases of `ludus_rhi_render_tests`,
`ludus_rhi_ray_tests`, `ludus_renderer_render_tests`,
`ludus_render_graph_ray_tests` and `ludus_point_neighbors_render_tests` with the
same deadlines and classification. Two ways to provide the executables were
considered:

- **Build on the device (implemented, opt-in).** The tested commit's `init.sh`
  prepares `linux-clang-development` with tests, the preset is configured with
  the pinned shader tools, and only the listed targets are built, through
  `ccache` when the runner has it. The report records
  initialization and build seconds and `ccache` statistics, so the first runs
  measure whether a warm incremental build fits the nightly schedule on a
  four-core laptop. It needs Conan dependencies and several tens of GB of disk in
  the runner account.
- **Run executables a batch uploads.** The renderer and render-graph test
  executables embed absolute build-tree paths (`LUDUS_TEST_SCENES_DIR` and the
  `LUDUS_RG3_*_DIRECTORY` package directories), so a batch artifact would have to
  carry its build tree or those paths would have to become run-time inputs. The
  batch would also upload them from `main`'s workflow definition, by pattern,
  with the executable list in a candidate file. Choose this only if the measured
  device build is too slow.

Enable stage 2 in the nightly schedule once its measured time and results are
recorded on [#2970](https://github.com/The-Ludus-Project/Ludus/issues/2970).

### Register a device runner

A repository administrator and the device owner do this once per machine:

1. **Prepare the machine.** Use a dedicated machine with a physical GPU and a
   standard user account that has no other credentials. Install the
   prerequisites from [Building Ludus](building.md) (Clang 23, Python 3.10 or
   newer, Git), plus the GitHub CLI `gh` for the baseline download. On Linux,
   install the GPU vendor's Vulkan driver and `vulkan-tools`.
2. **Install the admission hook.** From a reviewed `main` checkout, copy the
   hook to a directory the runner account cannot write, outside the runner and
   workspace directories:

   ```bash
   sudo install -d -o root -m 0755 /usr/local/libexec/ludus-perf
   ```

   ```bash
   sudo install -o root -m 0755 tools/ci/perf-runner-job-started.sh /usr/local/libexec/ludus-perf/job-started
   ```

3. **Register the runner.** In the repository's **Settings → Actions → Runners
   → New self-hosted runner**, follow GitHub's download steps on the machine.
   Registering on the repository rather than the organization keeps the runner
   to this repository. Then configure it with the lane labels; the `self-hosted`
   and OS labels are added automatically:

   ```bash
   ./config.sh --url https://github.com/The-Ludus-Project/Ludus --token <registration token> --labels ludus-perf,gpu-apple-m5 --name ludus-perf-macos-m5 --work _work
   ```

   The registration token is single-use and expires within an hour; do not
   store it. Prefer `--ephemeral` with automated re-registration when the
   device can support it, so every job starts from a fresh runner.
4. **Enable the hook.** In the runner directory, add the hook to `.env` before
   starting the runner:

   ```bash
   echo "ACTIONS_RUNNER_HOOK_JOB_STARTED=/usr/local/libexec/ludus-perf/job-started" >> .env
   ```

5. **Run it as a service.** Use `./svc.sh install` and `./svc.sh start`. On
   macOS this installs a LaunchAgent in the user's session; keep that user
   logged in and the display awake when the lane declares `presentation`.
   Restart the service after any `.env` change.
6. **Declare the lane.** In the repository's **Settings → Secrets and
   variables → Actions → Variables**, add the entry to
   `LUDUS_PERF_DEVICE_LANES`.
7. **Verify.** Start **Actions → performance → Run workflow** on `main` with
   `lanes: device`. The job log starts with the hook's
   `ludus-perf admission: accepted` line. Check the summary's device line and
   the report's `engine_adapters` against the declared identity. Starting the
   workflow from another branch must not reach the runner; if a job from
   another branch does reach it, the hook must refuse it.

When the hook changes on `main`, reinstall it on every device runner.

Keep measurement conditions stable: mains power, a fixed performance mode
(macOS Low Power Mode off; a fixed CPU frequency governor on Linux), no other
runners or scheduled work on the machine during the 03:17 UTC window, and
automatic OS or driver updates outside it. To retire a lane, remove its entry
from the variable first, then remove the runner.

#### Register a physical GPU suite runner

A [physical GPU suite](#physical-gpu-suites) runner follows the same steps with
these differences. They assume a Linux laptop whose owner also uses its GNOME
desktop, such as the Intel UHD 620 machine of
[#2970](https://github.com/The-Ludus-Project/Ludus/issues/2970):

1. **Dedicated account.** Create a standard account for the runner only, with
   no SSH keys, Git credentials or `gh` login, and never log in to the desktop
   with it. Add it to the `render` and `video` groups so it can open the GPU's
   render node without a display; the GPU tests run headless.

   ```bash
   sudo adduser --disabled-password --gecos "" ludus-gpu-runner
   ```

   ```bash
   sudo usermod -aG render,video ludus-gpu-runner
   ```

   Install the prerequisites once: Python 3.10 or newer with `venv`, Git,
   `zstd`, `vulkan-tools` and the Mesa Vulkan driver. The job downloads the
   pinned LLVM and every other tool into the runner's directories and installs
   nothing system-wide. Leave 15 GB free for the LLVM cache and the consumer
   build, and several tens of GB more before enabling stage 2.
2. **Install the GPU hook** from a reviewed `main` checkout:

   ```bash
   sudo install -d -o root -m 0755 /usr/local/libexec/ludus-gpu
   ```

   ```bash
   sudo install -o root -m 0755 tools/ci/gpu-runner-job-started.sh /usr/local/libexec/ludus-gpu/job-started
   ```

3. **Register** as the runner account, in its own directory, with the
   `ludus-gpu` labels. If the machine also hosts a performance lane, that is a
   second runner with its own directory, labels and hook:

   ```bash
   ./config.sh --url https://github.com/The-Ludus-Project/Ludus --token <registration token> --labels ludus-gpu,gpu-intel-uhd620 --name ludus-gpu-linux-uhd620 --work _work
   ```

4. **Enable the hook** in that runner directory's `.env`:

   ```bash
   echo "ACTIONS_RUNNER_HOOK_JOB_STARTED=/usr/local/libexec/ludus-gpu/job-started" >> .env
   ```

5. **Run it as a service** of the runner account, so it works while the owner's
   GNOME session is locked or logged out:

   ```bash
   sudo ./svc.sh install ludus-gpu-runner
   ```

   ```bash
   sudo ./svc.sh start
   ```

6. **Declare the lane** as an entry of `LUDUS_GPU_DEVICE_LANES` (see
   [Physical GPU suites](#physical-gpu-suites)). Set `icd` to the Intel ICD
   manifest, or to an isolated per-process ICD such as the fixed Mesa driver of
   [#2773](https://github.com/The-Ludus-Project/Ludus/issues/2773).
7. **Verify.** Start **Actions → gpu-device → Run workflow** on `main`. The log
   starts with `ludus-gpu admission: accepted`, the summary shows the adapter,
   PCI ID, Mesa version, kernel, compositor and ICD, and the
   `ludus_sdk_ray_storage_*` cases are listed as capability skips. Record the
   run's wall time and link the run from
   [#1236](https://github.com/The-Ludus-Project/Ludus/issues/1236) as recurring
   physical Vulkan evidence. Then check a refusal: push a throwaway branch with a
   `workflow_dispatch` workflow whose job has `runs-on: [self-hosted, ludus-gpu]`
   and no condition, dispatch it, and confirm the job fails before its first
   step with `ludus-gpu admission: refusing job`. Delete the branch afterwards.

The lane does not need the maintainer's desktop session, but it shares the GPU
with it. A GPU hang resets the i915 render engine for every process, including
GNOME Shell, which is why device-loss cases stay out of the default selection.
To pause the lane, stop the service or remove the variable entry.

## Scenarios

Scenarios live in
[`config/runtime_profile_scenarios.json`](../../config/runtime_profile_scenarios.json).
The runner rejects unknown keys, duplicate ids and inconsistent settings before
it builds anything.

| Id | Owner | Measures | Requires |
| --- | --- | --- | --- |
| `world-headless` | `apps/world_demo` | 2000 simulation ticks with a trace of the world tick phases | `shader-tools` |
| `world-presented` | `apps/world_demo` | 240 presented frames with a trace of frame, tick, extraction and presentation scopes. One frame marker follows each presented frame. `WorldFrame` covers events, simulation, extraction and the renderer update, and `WorldPresent` covers surface acquisition and presentation. A frame that runs but presents nothing, for example while earlier frames are still in flight, emits a `WorldUnpresentedFrame` instant instead of a frame marker. | `shader-tools`, `presentation` |
| `rhi-ordered-graph` | GraphicsRhi | Merged and unmerged ordered raster graph at 1/8/16/31 layers: CPU setup, execute and readback wait, with every image checked against the unmerged oracle | `shader-tools`, `gpu` |
| `rhi-ordered-graph-gpu-timing` | GraphicsRhi | The same workload with GPU timestamp probes armed: device-clock GPU duration of each available sample, plus instrumented CPU timings | `shader-tools`, `gpu` |
| `renderer-clustered-lighting` | Renderer | L5 640×360 clustered, direct-reference and direct-optimized lighting: view preparation, recording and completion/readback CPU latency, with paired image checks | `shader-tools`, `gpu` |
| `threading-jobs` | FoundationThreading | Job graph submit-to-completion by worker count and work size | — |
| `strings-corpus` | FoundationStrings | String construction, sharing, hashing and lookup per operation | — |
| `input-reducer` | Input | Keyboard reducer step and batch latency | — |
| `containers-associative` | FoundationContainers | Sorted/hash/tree lookup and insertion by element count | — |
| `editor-texture-display` | Editor | Production RGBA8, HDR and depth display conversion at 320×180 and 1280×720, with every output pixel checked | `editor` |
| `editor-startup-cold`, `editor-startup-warm` | Editor | Native process launch to a painted Start Page and successful Command Palette input | `editor`, `shader-tools`, `presentation` |
| `editor-viewport-navigation` | Editor | Native raster viewport navigation with analytic and emissive mesh lights: active GUI work, GPU frame duration, interaction-to-presentation latency, CPU trace and idle retention | `editor`, `shader-tools`, `presentation`, `gpu` |
| `renderer-view-preparation` | Renderer | Camera-view CPU preparation at 128/512/1024 ordered heterogeneous objects, with visibility and batching checks on the deterministic RHI backend | — |

The world demo scenarios use the demo's `--trace-output <path>` option. With
`--headless`, `--frames N` selects the number of simulation ticks (see the
[world demo guide](../examples/world-demo.md#run-the-application)). The viewport
scenario uses the same option of the editor test executables: their shared
Catch2 entry point accepts `--trace-output <path>` in every editor
configuration, records a CPU capture with the viewport wall-clock spans around
the whole session, and fails with exit code 3 instead of writing nothing when
the build has profiling disabled or the file cannot be written. An unknown
option is rejected by Catch2 before any test runs, so a scenario log that
reads `Unrecognised token: --trace-output` means the entry point was built
without the option, not that the viewport failed.

The GPU scenarios run the benchmark sections of `ludus_rhi_render_tests` and
`ludus_renderer_render_tests` with the same environment switches and sample-set
checks as `scripts/benchmark-rhi` and `scripts/benchmark-renderer` (see
[Paired native measurements](fullscreen-rendering.md#paired-native-measurements)
and the [renderer measurement notes](../architecture/renderer-systems.md#correctness-and-measurement)).
Those scripts remain the tools for a one-off qualification record;
the scenarios put the same workloads on a schedule. `rhi-ordered-graph` is the
uninstrumented control for `rhi-ordered-graph-gpu-timing`: compare their CPU
metrics to see the probe cost, without subtracting it. GPU durations use the
device clock and only count samples whose timing state is available; each
group's `samples` metric shows how many were. A run with no available GPU timing
sample fails, because it did not measure GPU duration. Durations are not correlated with
the CPU clock or the display.

The native [editor recording workflow](editor-workspace.md#recording-cpu-and-gpu-profiling)
provides interactive CPU/GPU/Both capture, separately from this scheduled benchmark
runner. The [GPU Perfetto contract](../architecture/profiling-final.md#basic-gpu-timing-for-perfetto)
starts with duration counters and explicit sampling coverage; benchmark output
does not establish calibrated GPU execution lanes or pass-level timing.

For an AMD Vulkan compute workload, see
[Qualify workgroup shapes on AMD Vulkan](../architecture/renderer-systems.md#qualify-workgroup-shapes-on-amd-vulkan)
for the paired renderer benchmark and separate native shader inspection.

### Editor workloads

Prepare an optimized editor before comparing editor workloads:

```bash
./init.sh --cli linux-clang-profile --preset-only --with-tests --with-editor --locked
./scripts/profile-engine --capability editor --scenario editor-texture-display
```

Use `macos-clang-profile` on macOS. `./scripts/editor --preset linux-clang-profile`
also launches the prepared Profile editor for an interactive investigation.

#### Launch to a usable Start Page

Prepare the Profile Editor and the pinned shader tools as described above. Run
both startup scenarios in an unlocked Linux or macOS desktop session. The
window needs focus to deliver the input. The hosted macOS performance lane
selects both scenarios with its prepared shader tools and `editor` and
`presentation` capabilities. A Linux device
lane can declare those capabilities when it runs in a desktop session. The
headless hosted Ubuntu lane skips both.

```bash
./scripts/profile-engine linux-clang-profile --capability editor --capability presentation \
  --scenario editor-startup-cold --scenario editor-startup-warm
```

Each sample starts a fresh `ludus_editor` process with no project and an
isolated settings, workspace and recovery directory. The default Ludus keymap
is selected for the fixture. Startup audio and the macOS crash collector and
consent prompt are disabled during the capture. Cold runs start with empty
Editor state. Warm runs reuse the settings and workspace layout saved by an
unmeasured launch in the same scenario. Both collect five measured launches
by default. Every process initializes its own Qt and built-in Render Graph
catalog. The host may reuse OS page, loader and font caches in either scenario.
Project, shader and viewport startup are outside this journey.

The launcher starts a monotonic timer immediately before spawning the process.
The Editor waits for the Start Page to paint in an exposed, active window. It
opens the Command Palette through the Editor's command action. When the
palette is exposed and its search field is focused, the probe posts a Qt key
event and verifies that the search field accepted the expected text. The launcher stops timing when
it reads the flushed completion record. `startup/launch_to_usable_ns` includes
process creation and completion-record delivery. The CPU trace starts in the
Editor before `QApplication` construction and ends at input acceptance, before
trace export and shutdown. Its separate markers provide the time to the visible
workspace and from the workspace to accepted input. The report includes Qt
version, its native platform plugin, host identity and each sample. Qt input
injection measures Editor dispatch after window exposure. Physical keyboard
routing, compositor scanout and project loading are outside this measurement.

An out-of-order or missing readiness marker, an incorrect input result, a
failed layout save or a lost trace event rejects the sample. If the process
exits or times out, inspect `logs/editor-startup-<state>-<run>.log` and any
partial trace in `work/`. Time before the Editor capture and after the final
trace marker cannot be split further by this CPU trace. Synchronous spans such
as Qt initialization can contain both CPU work and blocking OS or storage calls.

Use the trace's contiguous phases to account for launch once. The
`EditorBuiltInRenderGraphCatalog` span is nested in window construction on the
current path. It covers the first Qt resource read, JSON parse and validation.
Its full elapsed span bounds the savings from removing that synchronous work
while preserving all other measured dependencies and the same endpoint. Do
not add it to window construction or assume every millisecond of wall time is
CPU time. Compare the bound with the variation of the repeated launches before
choosing whether to test build-time catalog generation.

#### Texture conversion, view preparation and viewport navigation

`editor-texture-display` invokes the same `MakeDisplayImage` implementation as
the texture viewer and graph readback display. It measures 20 conversions per
encoding/extent after three warmups, checking pixels outside the timed call.
RGBA8/HDR use the ordinary manual [0, 1] range; depth also exercises automatic
range detection. It reports conversion CPU median/p95, without GPU or window
server requirements. It does not measure ordinary shared-texture presentation,
which bypasses CPU pixel conversion.

`renderer-view-preparation` tracks the renderer's CPU preparation used during
editor navigation. It prepares already ordered heterogeneous opaque objects at
three counts, requiring all objects to remain visible in two instance batches.
The deterministic RHI backend isolates CPU work from driver/GPU variance; it does
not measure native uploads or GPU execution. Its median/p95 by object count helps
identify a return to quadratic packet-ordering work.

On a desktop with a GPU class and identity, add the viewport scenario:

```bash
./scripts/profile-engine --capability editor --capability presentation --capability gpu-intel-uhd620 --device "Intel UHD 620, Vulkan, local driver identity" --scenario editor-viewport-navigation
```

The viewport workload runs the editor's actual Qt presentation, World extraction,
graph service and raster renderer on the analytic-light and emissive-mesh
fixtures. Five warmup navigation steps precede 30 measured steps per workload at
a 640×480 logical widget size. GPU output must remain on the
shared-device path, output readback must remain zero, and an unchanged graph must
retain its view without producing more timed GPU frames. Each row reports active
GUI service CPU work, a completed device-clock GPU frame duration, and wall-clock
latency from issuing the orbit through observing the new presentation, graph
revision, and GPU sample. That latency includes event-loop and presentation
scheduling. GPU timestamps use the device clock. The report records the adapter and
retains a CPU Perfetto trace for diagnosing preparation and scheduling delays.

The scenario log also carries report-only rows that the parser does not summarize.
`EDVIEWFIRST,<workload>,<nanoseconds>` is the wait from starting the preview to its
first presentation, which includes program, shadow-map and sky-map preparation and
is excluded from the orbit samples. A first frame approaching the 60 s deadline
shows up here before the run fails. The shared-device viewport keeps asking Qt
Quick to draw a frame it has taken from the graph until Qt draws it, and after
100 ms delivers the update request itself. Before #2445, a single dropped request
left a published frame undrawn, with the CPU and GPU idle, until an unrelated
window update arrived. The `[.render-native]` case "Viewport draws a taken
mesh-light frame after Qt drops its update requests" drops the window's update
requests around the first and a replacement mesh-light frame. It then requires
each frame to be drawn within 5 s and the previous frame to stay retained.
`EDVIEWPASS` rows give each completed per-pass
GPU sample from the batches the editor's GPU recording uses:
`workload, sample, batch, scope, kind, ordinal, duration_ns, dropped_passes`.
A timed operation belongs to the outermost open scope, so the default raster graph
reports its pass name, such as `Main/raster/draw`, and `ordinal` separates its
native operations in encoding order. The renderer's nested scopes
(`Deferred/Material`, `Deferred/Lighting`, `Deferred/Overlays`) label native
captures only. Metal raster durations are vertex-to-fragment envelopes and can
overlap, so the operations need not sum to the frame duration. A pass batch can
skip a frame while it is pending; `sample` is the orbit in progress when the batch
completed. Compare medians per scope and ordinal across builds of the same
scene, and check that the scope and ordinal sets match before attributing a
change.

These workloads participate in the existing baseline comparison, notable-change
summary and 90-day artifacts. Timing changes remain report-only on shared hosts;
coverage failures (including lost frames, missing GPU timings and malformed
traces) fail the workflow. Device runners opt in with the `editor` capability.

### World viewport density

For [#1497](https://github.com/The-Ludus-Project/Ludus/issues/1497), use
[Logical](editor-workspace.md#world-viewport-navigation) when navigating a
pixel-bound World on a dense desktop display. It tracks panel resizes, keeps
the panel's aspect ratio and leaves the project's render graph alone. A fixed
preset can letterbox the image. A saved render scale also affects other uses
of that graph. Keep **Fill** as the default. One Mac and one graph cannot
establish the quality tradeoff for other preview profiles.

#### Reproduce the comparison

Run the hidden `[.viewport-density]` case of `ludus_editor_tests` with a visible
native shared-device viewport and GPU timing enabled on the device. For each
run, set `LUDUS_DENSITY_PROJECT` to the project root, `LUDUS_DENSITY_WORLD` to
the World path relative to its assets directory and `LUDUS_DENSITY_OUTPUT` to
a fresh capture directory. The test reads the start camera unless
`LUDUS_DENSITY_CAMERA` names a saved viewport navigation JSON file. Keep it
unchanged between runs. Use a separate process per scale. On a 2× Mac use
`QT_SCALE_FACTOR` values of 0.5, 0.75 and 1 and check the ratio in `DEVICE`.
Keep the window uncovered throughout. Discard an occluded replay.

The test loads the World into a temporary workspace with the engine default
raster graph. It alternates one-step orbits around the same pose, discards
four warm frames and records 12 GPU samples per target. Bistro used
`LUDUS_DENSITY_SHORT=1` for two warm frames and four samples because a
single frame could take several seconds. Each `FRAME` line
gives mode, sample, width, height, GPU duration and elapsed time in nanoseconds.
The 50% control uses the graph resource resolver with a 1/2 scale and feeds
that extent to the same raster graph. Both targets follow RenderSize and
this graph has no upscale pass. This isolates the sizing effect without
saving a graph edit. See [output and render resolution](render-graph-authoring.md#output-and-render-resolution).

| Display | Fill | 50% | Logical | 720p |
| --- | --- | --- | --- | --- |
| 1× | 960 × 540 · 3.96 | 480 × 270 · 0.99 | 960 × 540 · 3.96 | 1280 × 720 · 7.03 |
| 1.5× | 1440 × 810 · 8.90 | 720 × 405 · 2.22 | 960 × 540 · 3.96 | 1280 × 720 · 7.03 |
| 2× | 1920 × 1080 · 15.82 | 960 × 540 · 3.96 | 960 × 540 · 3.96 | 1280 × 720 · 7.03 |

Each cell gives pixels and nominal MiB for one RGBA8 color and Depth32Float
pair at eight bytes per pixel. This excludes alignment, internal deferred
attachments, scene resources, retained frames and the display surface.

#### Apple M5 measurements

On 2026-12-13 a MacBook Air with an eight-core M5 GPU, Metal, macOS 26.6
and Qt 6.12 rendered a 960 × 540 logical panel. Dolomites Survival used
the saved mountain view, Sample's Sponza used the saved close-up view
and Sample's Bistro used the authored street view. The results below give
median and nearest-rank p95 GPU milliseconds. These short runs share the
machine with other work. Treat them as diagnostic observations. Even equal
extents can differ between runs.

| World | Display | Fill | 50% | Logical | 720p |
| --- | --- | --- | --- | --- | --- |
| Dolomites | 1× | 9.2/13.1 | 3.7/3.9 | 12.6/14.2 | 20.4/24.0 |
| Dolomites | 1.5× | 25.8/32.5 | 5.3/8.1 | 13.3/15.0 | 21.1/27.2 |
| Dolomites | 2× | 51.8/71.4 | 8.8/13.6 | 18.0/21.1 | 21.2/23.0 |
| Sponza | 1× | 12.2/14.4 | 6.7/7.8 | 14.2/16.6 | 27.1/30.7 |
| Sponza | 1.5× | 35.1/40.2 | 11.2/14.0 | 14.5/18.1 | 27.0/31.3 |
| Sponza | 2× | 60.3/73.8 | 17.5/23.1 | 16.4/23.1 | 23.7/33.0 |
| Bistro | 1× | 1155.1/1186.9 | 388.7/447.7 | 1186.9/1239.3 | 2160.0/2233.2 |
| Bistro | 1.5× | 3124.3/3233.1 | 675.0/786.2 | 1399.2/1433.1 | 2259.3/2446.2 |
| Bistro | 2× | 5207.9/5358.5 | 1324.5/1392.8 | 1355.3/1403.3 | 2395.4/2424.1 |

Bistro had two authored lights and 13 emissive surfaces. Setting
`LUDUS_DENSITY_DISPLAY_ONLY=1` marked the emitters display-only in memory,
keeping the same camera and geometry. At 2× this yielded 76.8 ms median
for Fill and 23.8 ms for Logical. This points to the cost of mesh lighting
in that view. It changes illumination, so it is a diagnostic only.

The display captures retained the full physical dimensions and sharp
orientation labels. The Qt toolbar retains its usual display density.
Fine features such as Bistro's balcony rails and shop lettering lose detail
when enlarged. Switching to Logical leaves the scene's lighting and the
cloud streaks in the mountain view unresolved. Scene-rendered effects still
follow the target resolution. The render-only PNGs followed the target,
including exactly 1280 × 720 at all three display densities.

The nine pick probes matched across sizes in Sponza and Bistro. In the saved
mountain view every probe missed, even at native density. Matrix inversion
reported `IllConditioned` at every size. The Dolomites start camera gave
positive hits at 2×. Treat the saved-camera problem separately. The
`[viewport-size]` interaction test also picked a known object and committed
the same placement through World undo at all six extents with a single
camera revision.

#### Drag and release

At 2× replay 60 one-step orbit inputs 16 ms apart, pause for 300 ms,
reverse for 60 steps and restore the camera on release. Each arm starts
and ends at its requested size. The temporary arm starts at Fill, requests
Logical after two consecutive gaps over 33 ms and requires eight consecutive
gaps under 24.75 ms to return to Fill during input. Restart clears the
counters. This adapts the detail experiment in Tang and Linton's
[Pacers, §§3–5](https://sites.cc.gatech.edu/classes/AY2002/cs4470_fall/p35-tang.pdf#page=3).
Set `LUDUS_DENSITY_SKIP_DRAG=1` to omit the replay, as for Bistro, where even
one Logical frame took longer than a leg of the gesture.

The table counts observed changes in the Qt frame serial before release.
Gaps are median/p95 milliseconds, measured from the last observation or
the start of a leg. Switches count size requests. Release measures the first
newly presented revision at the starting extent after release, including
any pending work before it can appear. See `PRESENT`, `SWITCH` and `RELEASE`
in the log for nanoseconds.

| World | Arm | Frames | Gap (ms) | Switches | Release (ms) |
| --- | --- | --- | --- | --- | --- |
| Dolomites | Fill | 23 | 83.2/166.6 | 0 | 15.3 |
| Dolomites | Logical | 61 | 31.1/95.3 | 0 | 16.2 |
| Dolomites | Temporary | 45 | 33.3/101.7 | 2 | 342.9 |
| Sponza | Fill | 22 | 98.5/128.8 | 0 | 32.7 |
| Sponza | Logical | 60 | 33.4/43.1 | 0 | 16.4 |
| Sponza | Temporary | 40 | 33.3/83.4 | 2 | 659.8 |

Prefer the explicit setting. A fixed lower target improves navigation
without switching. The temporary arm adds a visible wait for full detail
after release. Leave automatic switching out until a cheaper transition
can be demonstrated. This replay covers camera navigation. Changing a
size preset still cancels an active object manipulation.

### Add a scenario

Add an entry with every field:

| Field | Meaning |
| --- | --- |
| `id` | Lowercase id, unique in the manifest. |
| `owner` | The module or application directory that owns the workload. |
| `description` | What the workload measures. |
| `target`, `executable` | CMake target and its path relative to the preset build directory. |
| `arguments` | Fixed command-line arguments. |
| `cmake_options` | `LUDUS_*` options (`ON`/`OFF`) the target needs; every runnable scenario must agree. |
| `environment` | `LUDUS_*` variables set for this scenario's runs. A variable any scenario sets is removed from every other scenario's inherited environment. |
| `requires` | Capabilities: `shader-tools` is detected from `out/shader-tools`; `gpu` comes from a declared GPU class; anything else is declared with `--capability`. |
| `trace` | `true` appends `--trace-output <path>`; the executable must write a valid, nonempty Perfetto trace there. Numeric parsers may retain a diagnostic trace while deriving their stable metrics from sample rows. |
| `parser` | How to read metrics (below). |
| `warmup`, `repetitions`, `timeout_seconds` | Unmeasured runs, measured runs and the per-run deadline. |

| Parser `kind` | Fields | Reads |
| --- | --- | --- |
| `perfetto-scopes` | optional `excluding` | The requested trace (only with `trace: true`). `excluding` maps a scope to one scope nested in it, and adds the outer scope's duration without the nested one as `scope=<outer>-without-<nested>/...`. A trace missing either scope fails the repetition. |
| `key-value` | `identity`, `metrics` | Lines of `key=value` tokens; identity keys name the row. |
| `csv` | `header`, `key`, `metrics`, `ignore` | The table after the exact `header` line; rows whose key is in `ignore` are skipped. |
| `regex` | `pattern` | Lines matching the pattern; named groups other than `label` are metrics. |
| `editor-startup` | `state` (`cold` or `warm`) | Observed launch-to-input latency plus validated startup trace milestones. Warm state requires at least one warmup launch. |
| `tagged-rows` | `tables`, `observe` | CSV sample lines that start with a tag, such as `R5,...`. Each table names its `tag`, positional `columns`, grouping `key`, `metrics`, a `where` filter of exact column values and the exact number of `rows` a run must print. Each group reports the median, p95 and sample count of each metric. `observe` lists identity tags (such as `R7ADAPTER`) that must appear once per run and stay identical across runs. |

Keep workloads deterministic and bounded: fixed seeds and inputs, no network, and
a few seconds per run on a hosted runner. Instrument engine code with
FoundationProfiling scopes (see the [module guide](../modules/foundation/profiling.md))
so trace scenarios break the work into named phases. Run
`PYTHONPATH=scripts/python python3 -m unittest test_runtime_profile -v` after
changing the manifest or the runner.

## Toward a timing gate

The runner writes `timing_policy: report-only` and implements no gate. A timing
metric may become a gate only for one device lane, scenario and metric at a time,
after these steps:

1. **Calibrate on an unchanged commit.** Run the scenario in at least ten
   separate sessions on the lane (separate jobs, not just repetitions within
   one) without changing the commit, OS or driver. The variability bound is a
   high percentile, such as p99, of the relative difference between session
   medians. It belongs to the exact device identity, meaning the declared
   identity plus the engine adapter and driver.
2. **Choose a minimum practical effect.** The owning module states the smallest
   change worth acting on. For trace-derived timings it must exceed clock
   resolution. The gate threshold is the larger of the bound and this effect.
3. **Compare base and head in one job.** Build both commits on the same device
   and interleave their repetitions, alternating which runs first, as
   `scripts/benchmark-rhi` alternates merged and unmerged runs. Flag a
   regression only when the head median exceeds the base by more than the
   threshold, the repetition ranges separate, and a rerun confirms it.
   Comparing against the previous night's artifact stays report-only: OS,
   driver and thermal changes fall between those runs.
4. **Version the calibration.** Store the bound with its device identity,
   sample counts and date beside the scenario. Treat it as invalid when the
   identity changes, and recalibrate after OS or driver updates.
5. **Promote gradually.** Run the gate as advisory first, then as release-candidate
   acceptance for declared devices
   ([section 4](../architecture/engineering-quality.md#4-validation-lanes-and-scheduling)).
   It never runs on pull-request code on device runners.

### Analytic-light viewport pilot

Use this [weekly review](#weekly-performance-review) exercise for one question.
Did a change increase the analytic-light orbit-to-presentation-and-GPU-observation
p95 on the calibrated physical Metal device? Only
`EDVIEW/workload=analytic-lights/latency_p95_ns` contributes to the decision.
The runner still checks the mesh-light workload. Keep the result report-only.

**Before collecting.** Follow the [device trust boundary](#trust-boundary).
Use this procedure after the tools and fixture have reached trusted main.
On a dedicated Mac with an exposed desktop, prepare separate clean, locked
`macos-clang-profile` builds of two reviewed main commits. Build each from its
own sources with the Editor, preview, tests and pinned shader tools. Verify
the binaries belong to those commits and inspect scene and endpoint changes.
The collector checks ancestry against the local `origin/main` and compares the
scenario and fixture sources. Neither check establishes trust in a checkout
or a prebuilt executable. Never point it at a PR.

Set mains power, disable Low Power Mode, keep clocks fixed where supported,
close unrelated work and establish an idle load ceiling before measuring.
The operator verifies the frequency policy and absence of foreground work for
each job. Record OS build and Metal driver in the device declaration because
Metal can leave the raw driver version empty. Have the Editor owner set the
minimum worthwhile increase. Substitute real values for **all** placeholders
in `out/orbit/plan.json`. The two numeric fields must be positive numbers.

```json
{
  "lane": "physical machine identifier",
  "device": "adapter, Metal, OS build and driver",
  "gpu_class": "gpu-apple-m5",
  "frequency_policy": "CPU and GPU policy or OS-managed limitations",
  "maximum_load": null,
  "minimum_percent": null,
  "base": "full trusted calibration commit",
  "head": "full trusted candidate commit"
}
```

Run the first command **once per separate job**, preserving the same directory.
Supply absolute paths to the two builds' source roots. Recheck the quiet state
between jobs. The second command audits existing evidence offline.

```bash
python3 scripts/python/viewport_pilot.py out/orbit --capture --base "$BASE" --head "$HEAD"
python3 scripts/python/viewport_pilot.py out/orbit
```

Keep the directory together. Each `job-*` contains its plan, elapsed seconds
and numbered runner directories with the original reports, logs and traces.
`pilot.json` lists accepted sessions in acquisition order, run p95s, session
medians, device, conditions, fixture, raw log paths, exclusions and the next job.
A failed job contributes no samples. Fix its recorded cause and repeat that
whole job. Start a fresh directory after any change to the declaration, machine,
OS, driver, compiler, route or fixture. Check both load readings on every report.

1. Alternate ordinary-first and long-first across four unchanged jobs.
   Each regimen retains one process warmup and three measured processes.
   The long lead-in adds ten orbits and waits for the initial pose to be
   restored before the ordinary five warmup orbits and 30 measured steps.
   The pilot records the measured navigation hash and per-step frame serial
   and drawable size after sampling. If the nearest-rank median absolute
   session shift reaches the declared minimum, collect ten fresh long-warmup
   sessions. Otherwise retain the ordinary four and collect six more.
2. Take the nearest-rank p99 of all unordered pairs of session medians,
   using 100 × (larger − smaller) / smaller. With ten sessions this is the
   largest observed difference. The 45 pairs share sessions. This descriptive
   bound cannot establish a population tail or an effect interval.
3. Review the bound, time and minimum before spending another job. If the
   threshold would hide changes worth investigating, record that limitation
   and stop. Otherwise run three blocks with base, head and a second base
   control, reversing order and alternating which logical size goes first
   (640×480 and 800×600). Compare actual drawable sizes separately. Inspect
   per-step latency and GPU times for a possible extra refresh only when
   display pacing supports that explanation. Never transfer the baseline
   threshold to the exploratory extent.
4. Report the signed change between the head and base medians. An increase
   strictly above the larger of the minimum and bound with separated ranges
   calls for a repeat job. Investigate only if that job reproduces it.
   Check unchanged control spread and record the time, variation, revisions,
   evidence links and whether another comparison is worthwhile in weekly
   triage. An incomplete or incompatible job has no timing verdict.

**Offline reviewer exercise.** Supply a trusted complete runner report with
its adjacent logs. A hosted capture is suitable as the missing-data answer
key only. Add `--pilot out/orbit` to use an audited calibration and include
its measured comparison when available.

```bash
python3 scripts/python/viewport_review.py out/trusted/report.json out/review.html
```

Open the local file. Record a prediction before seeing the evidence, read
the effect and choose an action, then check the runs and revise the answer.
The tight and centered views use identical values. The constructed interval
uses the range of six independent paired block effects, with 96.875% coverage
for a continuous population median under that assumption. The three real
blocks do not support that interval. Neither a bound nor an interval confirms
an effect. The missing-data exercises remove observations from copies of the
first complete orbit. Check the signed change, action, uncertainty errors,
cue and recapture instructions separately in the downloaded record. Compare
chart-hidden answers with the numeric evidence. Revise wording or prefer a
scale only on repeatable errors. Keep reviewer notes local.

## Limits

- Hosted runners are shared virtual machines. Their timings vary between runs and
  between image updates, and their GPU timings describe a paravirtual GPU, not
  hardware. The macOS lane presents through a virtual display; its frame
  intervals follow display pacing, not GPU cost.
- Linux hosted runners have no display or GPU. They skip `world-presented`, both
  Editor startup scenarios and the GPU scenarios.
- Device lanes reduce noise but do not remove it: thermal state, background
  work and driver updates still move timings. GPU durations come from timestamp
  queries on the device clock and cover each workload, not a whole frame.
- The filesystem benchmark needs a generated pack corpus, and the smoke app
  runs until its window closes; neither is a scenario yet.
- Calibrated timing gates (above) and base/head comparison jobs remain future
  work in the engineering quality plan.

## Windows qualification measurements

The [Windows qualification runner](../architecture/windows-direct3d12.md#physical-runtime-evidence)
reuses the World and ordered-graph scenarios on a named physical adapter.
The shared scenario executor resolves Windows executables with their `.exe`
suffix. Tagged tables retain minima and maxima for native samples alongside
median and p95 values, so peak allocation limits can use the observed maximum.
The GPU timing workload also records logical bytes, API accounting availability
and peak API bytes. Direct3D 12 queries the selected adapter's padded committed-resource
requirements for buffers, textures, private depth and retained texture uploads.
These counts exclude surface/facade allocations, descriptor heaps and transfer
rings; they do not measure physical residency. Detached resources remain counted
until their public lifetime dependencies and queue submissions permit retirement.
The Windows qualification limits are scoped to the declared
device and workload.
