# Build Profiling

Ludus treats build time as a measured quantity, not a feeling. This page
describes how to profile a build and records the current baseline so future
changes can be judged against numbers.

## How to profile

```bash
./scripts/profile-build linux-clang-profile
```

This performs a **clean** build of the preset (the build tree is wiped first so
runs are comparable) and:

- times CMake **configure** and **build** separately;
- parses Ninja's `.ninja_log` for per-target timings, total wall-time, and
  achieved parallelism (summed compile time / wall time);
- compiles with Clang `-ftime-trace` (via `LUDUS_ENABLE_TIME_TRACE=ON`) and
  aggregates the per-translation-unit traces with
  [ClangBuildAnalyzer](https://github.com/aras-p/ClangBuildAnalyzer) into a
  ranked report of the most expensive headers and template instantiations.

Outputs land under `out/profile/`:

| File | Contents |
| --- | --- |
| `<preset>-profile.json` | machine-readable summary (timings, Ninja stats) — diff this between runs |
| `<preset>-analysis.txt` | ClangBuildAnalyzer ranked report (headers, templates, frontend/backend split) |
| `<preset>-cba.bin` | raw aggregated trace (input to `--analyze`) |

Flags:

- `--no-time-trace` — skip `-ftime-trace`/ClangBuildAnalyzer (Ninja timings only; faster).
- `--ccache` — enable ccache for the profiled build (measure warm-cache rebuilds).

ClangBuildAnalyzer is fetched and built on demand into `out/host-tools/`; it is
**not** part of `./init.sh`, so normal onboarding is unaffected.
The pinned 1.6.0 release updates its bundled simdjson for newer compilers and
recognizes Clang 19 and later header trace events. Thanks to
[Aras Pranckevičius and the release contributors](https://github.com/aras-p/ClangBuildAnalyzer/releases/tag/v1.6.0).
Each analyzer version has its own source/build directory, so an older cached
binary cannot silently satisfy a newer pin. Existing profiling budgets remain
unchanged.
The repository-root `ClangBuildAnalyzer.ini` sets `[counts] header = 50`, so
the per-header budget sees the top 50 expensive headers instead of the default
ten, including test fixtures that rank below widely included engine headers.
`profile-build` runs the analyzer from that directory so it reads the ini.
Bootstrap also adds the explicit `<cstdlib>`, `<type_traits>` and `<exception>`
includes required by its bundled enkiTS and LLVM demangler with libc++ 23.
These marked include edits preserve upstream bodies and licenses, accept an
already applied profile, and reject changed include anchors.

## How to improve, quantitatively

1. Run `profile-build` to get a baseline.
2. Change **one** variable (prune an include, add a PCH, enable a lever).
3. Re-run `profile-build` and diff `<preset>-profile.json` and the analysis
   report. Keep the change only if the numbers improved.

Do not adopt an optimization without a before/after measurement from this
harness.

## CI tracking

CI builds with ccache enabled (`LUDUS_ENABLE_CCACHE=1`) and a persistent cache.
Each run records total build wall-time and `ccache --show-stats` (hit rate) in
the job summary, so cache effectiveness and build-time trends are visible per
commit.

The build-budget job uses `CMAKE_BUILD_PARALLEL_LEVEL=2` to keep CPU contention
stable when summing elapsed frontend timings. Reproduce that job locally with:

```bash
CMAKE_BUILD_PARALLEL_LEVEL=2 ./scripts/check-build-budget --profile
```

The previous unrestricted CI profile in [run 36767757513](https://github.com/The-Ludus-Project/Ludus/actions/runs/36767757513)
reported 129.2 s frontend time, 32.98 s build wall time, and 5.71 effective
parallelism. All reported project headers passed their existing limits. The
aggregate limit remains 120 s; compare future profiles at the same concurrency
before treating timing changes as include regressions.

## Runner speed normalization

Hosted `ubuntu-24.04` runners differ in speed by more than the budget's
headroom. Across eight batch profiles of essentially the same graph (555 to 576
compilations, the same LLVM 23.1.5 snapshot), summed frontend parsing ranged
from 227.6 s to 490.5 s. Every header slowed together, including libstdc++'s
`<string>`, whose average went from 111 ms to 217 ms with an almost unchanged
include count. Three batches failed the raw 440-second aggregate only because
they ran on slow runners.

`check-build-budget` therefore divides measured times by a runner-speed factor
before comparing them with the budgets. The factor is the summed per-include
parse time (total milliseconds over include count) of `<string>`, `<span>`,
`<string_view>` and `<array>`, divided by the same sum from the reference run
recorded in `runner_speed_reference`. The gate prints the factor and both the
measured and normalized values:

| Batch run | Raw frontend | Factor | Normalized |
| --- | ---: | ---: | ---: |
| [40346740570](https://github.com/The-Ludus-Project/Ludus/actions/runs/40346740570) | 310.2 s | 1.35 | 229.4 s |
| [40396154838](https://github.com/The-Ludus-Project/Ludus/actions/runs/40396154838) | 479.8 s | 2.10 | 228.5 s |
| [40424045059](https://github.com/The-Ludus-Project/Ludus/actions/runs/40424045059) | 464.5 s | 2.04 | 227.8 s |
| [40536739338](https://github.com/The-Ludus-Project/Ludus/actions/runs/40536739338) | 373.3 s | 1.60 | 233.0 s |
| [40580197167](https://github.com/The-Ludus-Project/Ludus/actions/runs/40580197167) | 320.4 s | 1.36 | 235.2 s |
| [40606244392](https://github.com/The-Ludus-Project/Ludus/actions/runs/40606244392) | 227.6 s | 0.94 | 241.7 s |
| [40639240762](https://github.com/The-Ludus-Project/Ludus/actions/runs/40639240762) (reference) | 242.8 s | 1.00 | 242.8 s |
| [40735340923](https://github.com/The-Ludus-Project/Ludus/actions/runs/40735340923) | 490.5 s | 2.09 | 234.3 s |

The aggregate budget became reference-run seconds. It was recalibrated from
440 s to 290 s, about 20% above the highest normalized run, following the
existing headroom policy. Per-header limits are unchanged and are compared
after the same normalization; the largest normalized project header in these
runs was `environment.hpp` at 341 ms against 2000 ms.

Limitations:

- A different libstdc++ (a new runner image) or reference compiler changes the
  reference headers' cost. Their paths then disappear from the report or the
  factor shifts, so re-baseline `runner_speed_reference` from a CI profile and
  recalibrate the per-compilation budget in the same change.
- ClangBuildAnalyzer lists only its 50 most expensive headers with the repository
  configuration, and cheaper reference headers can still drop out as project
  headers grow (run 41110487152 lost `<string_view>` with the former top-ten
  report). The factor uses the reference headers listed, comparing the
  same headers' baseline averages. With fewer than `minimum_headers` (two) listed,
  for example on a local libc++ host, or a factor outside the configured bounds,
  the gate falls back to raw timings and prints why.
- The factor removes the host's speed, not CPU contention. Keep the job's
  two-job concurrency unchanged.
- Normalized totals still varied by about 7% across these runs. Treat a single
  run near the limit as a prompt to profile, not as proof of a regression.

## Budget the average compilation

Since 2026-12-25 the graph-wide limit in `config/build_budget.json` is
`frontend_ms_per_compilation`: normalized frontend parsing divided by the number of
compilations. It replaces `total_frontend_seconds`, which grew with every added
source file. In December the total rose by 60% while the cost of a compilation
rose by 6%:

| Batch | Compilations | Total, normalized | Per compilation |
| --- | ---: | ---: | ---: |
| 46701580536 (2026-12-01) | 866 | 293.3 s | 339 ms |
| 49160860494 (2026-12-13) | 1047 | 372.4 s | 356 ms |
| 51549028567 (2026-12-24) | 1176 | 420.2 s | 357 ms |
| 51759136919 (2026-12-25) | 1301 | 467.8 s | 360 ms |

The limit is 400 ms, about 11% above the last measurement. When it fails, each file
got more expensive to parse: compare the **Expensive headers** list with an earlier
report and look for a header whose include count or average grew. The report still
prints the total. Sections below that calibrate an aggregate limit are history.

## Baseline

### LLVM 23 reference-toolchain calibration

The compiler migration changes the reference measurement. These uncached
Ubuntu 24.04 CI runs both used two build jobs and the complete Development
graph, without PCH, source exclusions or reduced tests:

| Measurement | LLVM 18, [run 39067596315](https://github.com/The-Ludus-Project/Ludus/actions/runs/39067596315) | LLVM 23.1.3, [run 39070823313](https://github.com/The-Ludus-Project/Ludus/actions/runs/39070823313) |
| --- | ---: | ---: |
| Ninja edges | 640 | 643 |
| Build wall time | 263.56 s | 277.37 s |
| Summed frontend parsing | 307.8 s | 367.2 s |
| Summed backend/codegen | 175.6 s | 146.3 s |

The build wall time differs by about 5.2%; frontend parsing differs by 19.3%.
The compiler and analyzer versions differ, so these runs do not isolate a
source include regression or establish a controlled optimization result.
ClangBuildAnalyzer 1.6.0 also corrects duplicate frontend-file reporting and
Clang 19+ header events; its compilation-event count is not directly comparable
with the old report. Ninja edges identify the nearly unchanged build graph.

Every reported project header passes its existing limit. The LLVM 23 report's
largest include costs are Catch2's assertion header and standard string/span
headers; no new heavy public include was introduced by the promotion repairs.
The old 320-second aggregate had only about 4% headroom over the earlier
307.8-second run. Recalibrate only that aggregate to 440 seconds, about 20%
above the measured LLVM 23 baseline, following the existing calibration policy.
Keep per-header limits, overrides, assertions, tests and profiling inputs
unchanged. Verify the next complete LLVM 23 run and tighten the aggregate when
comparable repeated profiles justify it; continue to fix avoidable includes.

### Original small-graph baseline

Captured with the pinned toolchain (Clang 18, libstdc++ 14, Ninja, lld) on the
`linux-clang-profile` preset (RelWithDebInfo, `-ftime-trace` on, ccache off),
clean build. Absolute seconds are host-dependent — treat the **ratios and the
ranked lists** as the durable signal.

- Configure: ~0.7 s
- Build (Ninja wall): ~5.0 s across 64 edges, ~7.2x achieved parallelism
- Frontend (parsing) vs backend (codegen): ~23 s vs ~10 s summed across TUs

### Top compile-time costs (baseline)

Most expensive headers, by aggregate parse time across all TUs:

| Header | Aggregate | Note |
| --- | --- | --- |
| `foundation/logging/log.hpp` | ~8.3 s (7×, avg ~1.2 s) | pulls in `<format>` → `<chrono>` + Unicode/format machinery; taxes every logging consumer |
| `catch2/catch_test_macros.hpp` | ~2.7 s (4×) | test-only |
| `<chrono>` | ~2.3 s (6×) | dragged in transitively by `<format>` and Catch2 |
| `foundation/logging/src/sinks/file_sink.hpp` | ~1.7 s (2×) | pulls `<filesystem>` |

### Applied optimizations

- **Type-erase `std::format` at the logging boundary** (ADR 0004). `Log(...)`
  now erases to `std::format_args` and calls a single non-template `VLog` in
  `logger.cpp`, so `std::vformat` is instantiated once instead of per TU.
  Measured on `linux-clang-development`: frontend 52.5 s → 22.5 s (−57%),
  backend 21.9 s → 9.0 s (−59%), `log.hpp` aggregate ~19 s → ~9 s.

### Improvement backlog (measure each before/after)

- **`log.hpp` residual cost** is now `<format>` being *parsed* (still included
  for `std::format_string`/`std::make_format_args`) plus transitive `<chrono>`.
  Next lever: a precompiled header for the stable heavy STL headers, or trimming
  the header further.
- **Precompiled header** for the foundational vocabulary is now available
  (`-DLUDUS_ENABLE_PCH=ON`; `cmake/EnginePch.cmake`, ADR 0007). It precompiles
  `core.h` only — a build accelerator, not a place to park heavy STL. Extending
  a PCH to cover `<format>`/`<chrono>`/`<string>` for the modules that consume
  them would be a *separate*, measured decision, and must not turn the PCH into
  the dependency model.
- **`file_sink.hpp`** still pulls `<filesystem>`/`<format>` into a header — move
  those into the `.cpp`.
- **`version.hpp`** is unexpectedly heavy for a version header — IWYU candidate.
- **ccache** warm-cache rebuild time (enabled in CI; watch hit rate).
- **include-what-you-use** pass to prune transitive includes at the root.

These are candidates, not commitments — each must show a win in
`profile-build` output before it lands.

## Assertion test graph budget recalibration

The supplied assertion-branch CI log shows successful compilation followed by
an aggregate-budget failure: **73.8 s summed frontend time against 65 s**. Build wall
time was **18.51 s**. These are different metrics: the frontend number adds
time across concurrent compiler invocations, including tests and dependency
scanning; it is not the developer's elapsed build time.

All project headers listed in that CI report passed their existing limits:
`log.hpp` averaged 2443 ms (limit 3200), `file_sink.hpp` 1748 ms (2400),
`version.hpp` 547 ms (2000), `debugger_sink.hpp` 1250 ms (2000), and
`formatter.hpp` 623 ms (2000). The aggregate limit had been calibrated to
approximately 45 s before adding the assertion runtime, unit tests, native and
fake backend death tests, allocation probes, logger-lifetime tests, and build
contract tests. The new assertion headers do not include the heavy standard
headers seen in the report. In particular, `<barrier>` is test-only; its two
expensive inclusions came from compiling the same death-test driver twice.

### Optimization and measurement

Compile `assert_child.cpp` once in the private `ludus_assert_test_driver` object
target and use that object in both child executables. Their compiler flags were
identical before this change and remain identical afterward. The driver does
not link FoundationBase: the native child still links the production archive,
while the fake child still compiles its isolated runtime and fake platform
backend. Both executables retain their own state, native termination, and
complete test coverage. No runtime, public API, or installed target changes.

Clean before/after runs used the pinned Clang 18 toolchain, time traces on,
ccache off, and a fixed six-job limit on the same development host:

```bash
CMAKE_BUILD_PARALLEL_LEVEL=6 ./scripts/profile-build linux-clang-development
./scripts/check-build-budget
```

| Metric | Before | After |
| --- | ---: | ---: |
| Summed frontend | 52.1 s | 49.4 s |
| Summed backend | 21.4 s | 22.1 s |
| Build wall (script) | 14.67 s | 14.06 s |
| Compile database entries | 30 | 29 |
| ClangBuildAnalyzer compilation events, including scans | 56 | 54 |

This is one controlled pair, not a statistically established speedup. Removing
the duplicate compiler invocation is deterministic; the timing deltas include
host noise. An initial run without the six-job limit measured 133.0 s frontend
and is not comparable to this pair. Neither local timing is used to calibrate
the CI budget. Raw local evidence is retained under the ignored
`out/assert-budget-review/` directory.

### Budget decision

Raise only `total_frontend_seconds` from **65 to 100**, approximately 35%
headroom over the supplied **73.8 s CI measurement**. This accepts the expanded
test graph while retaining the original policy of headroom for runner noise.
It conservatively uses the observed CI run before the driver optimization;
post-optimization CI timing is not yet measured. All per-header limits and all
tests remain enabled. Local `check-build-budget` passed with 49.4 s frontend.

Existing Logging header costs still warrant their separately reviewed
optimization work; this adjustment does not declare them cheap or raise their
limits. Recalibrate again after integrating the Logging redesign on `main`,
using the actual combined CI graph rather than adding speculative allowances.

### Follow-up validation

`./scripts/test` passed 12/12 for each of `linux-clang-debug`,
`linux-clang-development`, and `linux-clang-profile`, and 11/11 for
`linux-clang-asan-ubsan`. The existing dedicated build trees were validated with
the following commands (the ordinary Release preset disables tests):

```bash
out/host-tools/venv/bin/cmake --build out/build/linux-clang-release-assert-tests -j2
out/host-tools/venv/bin/ctest --test-dir out/build/linux-clang-release-assert-tests --output-on-failure -j2
out/host-tools/venv/bin/cmake --build out/build/linux-clang-assert-tsan -j2
out/host-tools/venv/bin/ctest --test-dir out/build/linux-clang-assert-tsan --output-on-failure -j2
./scripts/check linux-clang-development --all
./scripts/install-sdk linux-clang-development
git diff --check
```

Release passed 12/12, TSan 11/11, format/tidy passed, and the installed SDK
consumer built and ran. Socket/death and sanitizer tests required execution
outside the sandbox's socket/process-inspection restrictions. Replaying the
supplied CI report through the budget checker reproduced the 65 s failure and
passed at 100 s; probes at 100.1 s total and 3201 ms for `log.hpp` still failed.

## Audio content CI calibration

PR #62 adds native streaming/device sources, Content/AudioContent, a pinned C
parser, the packager/sample and three native Catch2 translation units. Its full
uncached CI profile uses the same Ubuntu 24.04 runner class, pinned Clang 18,
Development preset and two-job concurrency as main:

| Measurement | Main `41dd763` | Audio `2da869a` |
| --- | ---: | ---: |
| ClangBuildAnalyzer compilation events | 304 | 336 |
| Summed frontend parsing | 139.6 s | 174.3 s |
| `audio_types.h` average/include | 172 ms | 167 ms |
| `audio_system.h` average/include | 134 ms | 150 ms |
| `core.h` average/include | 29 ms | 42 ms |

Sources: [main CI profile](https://github.com/The-Ludus-Project/Ludus/actions/runs/37128917880/job/111221053785)
and [audio CI profile](https://github.com/The-Ludus-Project/Ludus/actions/runs/37129607360/job/111222059306).
These run on separate hosts; their difference is not an exact attribution of
feature cost. The audio run fails only the aggregate 170 s limit. All ranked
project headers pass, including `audio_source.h` at 123 ms. New content public
headers contain no `<format>`, `<filesystem>` or `<chrono>` includes.

Recalibrate `total_frontend_seconds` to **210 s**, about 20% headroom over the
measured expanded graph, consistent with the preceding main headroom (170 s over
139.6 s). Per-header budgets, overrides, profile inputs and tests are unchanged.
No header is ignored. This replaces the earlier heavily contended local 792.6 s
measurement as the CI calibration input; it does not claim that local measurement
passes. The next CI profile must verify the updated limit; tighten it when repeated
measurements justify doing so.

## Network core CI calibration

The full PR #82 graph at `79ab51b` measured **214.6 s summed frontend parsing**
over **419 compilation events**, with **59.4 s backend time** and **162.21 s build
wall time** on ubuntu-24.04, pinned Clang 18, and two uncached jobs. The evidence
is [CI run 37256537947, Build-time budget job](https://github.com/The-Ludus-Project/Ludus/actions/runs/37256537947/job/111594875472);
its `native-build-profile` artifact retains the raw traces and report. Only the
aggregate 210 s limit failed. The preceding audio-content calibration measured
174.3 s over 336 events. These are separate runners and different complete build
graphs: the difference is not an isolated measurement of NetworkCore overhead.

The reported project headers pass unchanged 2000 ms limits: `audio_types.h`
averaged 165 ms, `core.h` 43 ms, and `audio_system.h` 148 ms. NetworkCore adds four
implementation translation units and one Catch2 test translation unit; its
public headers include fixed-width types and `<span>` only. No heavy standard
header was added to them. Other modules merged on main since the previous
calibration also contribute to the measured aggregate.

Recalibrate only `total_frontend_seconds` from **210 to 260 s**, approximately
21% headroom over this measured complete graph, consistent with the previous
~20% calibration. All per-header limits, overrides, profile inputs and tests
remain unchanged. This accepts the measured graph growth; it makes no runtime
optimization or isolated networking compile-time claim. Verify the new limit
in CI and tighten it when repeated comparable profiles support doing so.

## Native Content CI calibration

PR #114's full native profile at `cb697f2` measured **267.2 s summed frontend
parsing over 502 compilation events**, with **76.7 s backend time**, on the
ubuntu-24.04 runner, pinned Clang 18, Development preset, two uncached jobs.
The [CI profile job](https://github.com/The-Ludus-Project/Ludus/actions/runs/37555651368/job/112581449768)
failed only the aggregate 260 s limit; its `native-build-profile` artifact retains
the complete report. The preceding
[F3 profile](https://github.com/The-Ludus-Project/Ludus/actions/runs/37548495788/job/112558762024)
measured **251.4 s over 493 events**, leaving just **3.4% headroom** at 260 s.
These are separate hosts and different complete graphs; the difference does not
isolate Content overhead or establish an optimization measurement.

The 260 s calibration originated with NetworkCore's 214.6 s over 419 events.
Subsequent modules, pack tests and native persistence coverage increased the
graph. Content adds a private failure-injection backend and two native test
translation units; its public header changes are documentation, with no new
heavy includes or templates. The reported project headers pass their unchanged
limits: `core.h` averages 43 ms and `audio_types.h` 171 ms, both below 2000 ms.
The ranked costs remain existing Catch2/filesystem and standard formatting
consumers. No production header overage was reported.

Recalibrate only `total_frontend_seconds` from **260 to 320 s**, approximately
20% headroom over the observed 267.2 s graph, consistent with the preceding
aggregate policy. All per-header limits, overrides, exclusions, profile inputs
and tests remain unchanged. No performance improvement is claimed. Verify the
next full CI profile and tighten the aggregate when repeated comparable runs
support doing so.

## PR 204 standard-format dependency cleanup

The [PR 204 build-budget job](https://github.com/The-Ludus-Project/Ludus/actions/runs/38178357133/job/114585651898)
measured 343.9 seconds of summed frontend parsing against the unchanged 320-second
budget, with 1376 compile edges and two uncached jobs. Ranked project headers
passed; the aggregate failed. Catch2's unconditional chrono stringification
spread `<chrono>` to 135 compilations (55.148 seconds of inclusive header time).
The report also measured 137 instantiations each of narrow and wide `vformat_to`,
20.181 and 15.344 seconds respectively. These timings overlap; do not add them
or treat them as predicted savings.

Repository-owned `<format>` includes and standard-format calls are banned,
including test fixtures and the independent WebGPU probe. File-sink filenames
and logging fixture names use the existing bounded Ludus formatter. Production
sorting uses Ludus heap/merge sorting; min/max/clamp use scalar helpers or
local comparisons, and fixed buffer copy/fill uses loops.

The pinned local Catch2 3.4.0 recipe rebuilds the test runtime with its adapted
headers, preserving licenses and the assertion model. Its stream insertions
compile behind a test-only boundary and chrono printers are available through
explicit `<catch2/catch_chrono_stringmaker.hpp>`. Benchmark forward declarations
retain their exact `duration<double, nano>` ABI through the qualified vendors'
small duration headers, avoiding calendar/locale/format definitions. Unknown
standard libraries retain the upstream chrono include until separately qualified.
No declarations are invented inside namespace `std`. No binary built against the old
inline definitions is mixed with the adapted test headers. The dependency's
private runtime includes remain in its normal dependency build; every engine
and test translation unit remains in the existing profile, without a PCH or
a budget increase. `./init.sh --with-tests` prepares this recipe; stale upstream
packages fail configuration with a repair instruction. Value-printing and
intentional-failure regressions verify diagnostics and failing exit codes.

`python tools/check_build_time_includes.py` runs before CI compilation and rejects
standard formatting in owned sources and heavy headers in public module headers.
Concepts, traits and explicitly approved low-level operations remain permitted.

## Native C++ module scanning

Ludus uses no C++20 named modules or `import std`. With Ninja and C++23, CMake
3.28+ (policy CMP0155) still runs `clang-scan-deps` on every C++ source and
collates each target's results before that target compiles. The root
`CMakeLists.txt` disabled scanning only for Emscripten; it now sets
`CMAKE_CXX_SCAN_FOR_MODULES OFF` for every engine target.

Measured with `./scripts/profile-build macos-clang-development` (RelWithDebInfo,
tests enabled, ccache off) on a 10-core Apple M5 host. Four before/after pairs
ran interleaved, three with `--no-time-trace` and one with time traces. After
each clean build, `core.h` was touched and the tree rebuilt to measure the
inner loop.

| Measurement | Scanning on | Scanning off |
| --- | ---: | ---: |
| Clean-build `.ninja_log` entries | 1559 | 543 |
| Compiler invocations (`.o`) | 382 | 382 |
| Scan and collation CPU, clean build | 72–91 s | 0 |
| `.ninja_log` entries after touching `core.h` | 1046 | 349 |
| Scan and collation CPU after touching `core.h` | 51–76 s | 0 |
| Configure, median of five interleaved runs | 5.40 s | 5.15 s |

The removed entries are 375 `.ddi` scans, 375 `.modmap` files, and 133 each of
the per-target `CXX.dd` and `CXXModules.json` collation outputs, written by 375
scan and 133 collation commands. Their CPU time comes from the scanning-on runs'
own `.ninja_log`, counting each command once: one collation writes its target's
`CXX.dd`, `CXXModules.json` and all of its `.modmap` files. Scanning and
collation add 8–10% to compile CPU for a clean build and 6–10% after touching
`core.h`.

No wall-time improvement is claimed. The host was shared with other builds
(load average 9–28), and the same 382 compilations summed between 687 s and
1250 s across runs. Clean-build wall time was 72–108 s with scanning and
60–108 s without, and the paired differences changed sign. At full local
parallelism the removed work mostly overlaps compilation; it matters most with
few jobs, such as CI's `CMAKE_BUILD_PARALLEL_LEVEL=2`. Compare the CI job
summaries' build wall time before and after this change.

The ClangBuildAnalyzer aggregate gated by the build-time budget is essentially
unaffected: the time-trace pair recorded 718 and 715 compilation events. Their
frontend totals (423.5 s and 386.1 s) moved with their backend totals (276.5 s
and 249.0 s), which scanning does not touch, so the difference is host load.
No budget changes.

`compile_commands.json` entries no longer reference generated `.modmap`
response files. The installed SDK helpers turn scanning off for the game-project
targets they configure; see
[SDK game project module scanning](#sdk-game-project-module-scanning).
Re-enable scanning for any target that adopts named modules.

## SDK game project module scanning

The installed SDK helpers apply the same setting to the game-project targets
they configure. `CXX_SCAN_FOR_MODULES` is `OFF` on `ludus_add_game`'s module,
host and shipping targets, and on every target passed to
`ludus_apply_app_policy`, including `ludus_generate_reflection` libraries. The
helpers do not set `CMAKE_CXX_SCAN_FOR_MODULES`, so a project's other targets
keep CMake's default. A target that adopts named modules can set the property
back `ON` after the helper call.

Measured on a 10-core Apple M5 host with CMake 3.29.6 and the pinned Clang 18.
`./scripts/install-sdk macos-clang-development` supplied a RelWithDebInfo SDK.
A copy of that prefix, differing only in `LudusConfig.cmake` and
`LudusGame.cmake`, provided the scanning-on side. Each consumer was configured
and built clean against each prefix, alternating order: 18 interleaved pairs
at Ninja's default parallelism (load average 7–15).

| Consumer | Targets the helpers configure | Ninja steps (on → off) | `.ninja_log` entries (on → off) | Scan and collation CPU removed | Compile CPU |
| --- | --- | ---: | ---: | ---: | ---: |
| `examples/cornell-box` | 2 of 2 | 13 → 7 | 30 → 18 | 0.46 s (0.40–1.43 s) | 0.9 s |
| `examples/live-edit-game` | 4 of 4 | 21 → 11 | 40 → 20 | 1.0 s (0.8–7.5 s) | 2.5 s |
| `tests/sdk_consumer` | 2 of 3 | 57 → 52 | 94 → 84 | 0.89 s (0.58–1.09 s) | 17–19 s |

CPU values are medians with their ranges; the `tests/sdk_consumer` split by
target comes from the last 12 pairs. Removed CPU sums the `.ddi`, `.modmap`,
`CXX.dd` and `CXXModules.json` entries of the scanning-on runs, counting each
command once: one collation writes `CXX.dd`, `CXXModules.json` and all of its
target's `.modmap` files. For the two examples, scanning added a median 49% and
38% to compile CPU. The same compilations ran either way, and configure time
was unchanged. `tests/sdk_consumer` keeps scanning its own `ludus_sdk_consumer`
target (22 sources, 5.8 s median), as intended. Its compile commands still
reference `.modmap` files; those of the helper-configured targets no longer do.

At default parallelism, Ninja's build span (first start to last end in
`.ninja_log`) was shorter without scanning in 16 of 18 `cornell-box` pairs
(median 1.24 → 1.02 s, median paired difference 0.15 s) and 17 of 18
`live-edit-game` pairs (1.10 → 0.85 s, 0.29 s). In these small builds, each
target's scan and collation sit on the critical path before its first
compilation. `tests/sdk_consumer` showed no consistent difference (10 of 18
pairs, differences from −1.7 to +0.9 s). Six pairs at `--parallel 2` pointed
the same way for the two examples but are too few to quantify.

## Thread and clock headers in tests

The batch profile of [run 42522837843](https://github.com/The-Ludus-Project/Ludus/actions/runs/42522837843)
(2026-11-08, 723 compilations, 328.5 s frontend, 315.8 s normalized against the
320 s budget) listed only ten headers. Re-analysing its `-cba.bin` artifact with
`header = 70` in `ClangBuildAnalyzer.ini` showed three standard headers that no
project header includes, yet which cost 28.8 s between them:

| Header | Inclusions | Average | Total | Reached through |
| --- | ---: | ---: | ---: | --- |
| `<filesystem>` | 29 | 429 ms | 12.4 s | test sources and three test fixtures |
| `<chrono>` | 19 | 511 ms | 9.7 s | test sources (18 direct) |
| `<thread>` | 29 | 229 ms | 6.7 s | test sources (26 direct), Logging's backend (3) |

On libstdc++ 14 in C++23 mode `<thread>` and `<chrono>` include `<format>`
(`std::formatter<std::thread::id>` and the chrono formatters), so
`std::vformat_to` was instantiated in 64 translation units for 14.2 s although
no Ludus header includes `<format>`. Test translation units were 186 s of the
328 s; the 421 production units were 142 s.

FoundationThreading now provides `Thread`, `SleepFor`, `YieldThread` and
`GetCallingThreadId` over its existing native backends, and FoundationTime
provides `Seconds`, `Milliseconds` and `Microseconds`
([threading guide](../modules/foundation/threading.md#threads-sleeping-and-yielding),
ADR 0003). Every test, benchmark and tool source outside the editor that
included `<thread>` or `<chrono>` uses them instead. One file keeps `<thread>`:
`modules/foundation/base/tests/assert_child.cpp`, whose fake-platform
executable must not link FoundationBase. Logging's `backend.hpp` is unchanged
and keeps its documented override.

Frontend time of six migrated sources on a 10-core Apple M5 (pinned Clang 23,
libc++, `macos-clang-debug` flags, `-ftime-trace` "Total Frontend", minimum of
three serial runs, the same headers on both sides and only the source file
swapped for its `origin/develop` version):

| Translation unit | Before | After | Change |
| --- | ---: | ---: | ---: |
| `modules/foundation/strings/tests/strings_tests.cpp` | 1649 ms | 1177 ms | -29% |
| `modules/foundation/filesystem/tests/async_tests.cpp` | 803 ms | 558 ms | -31% |
| `modules/foundation/logging/tests/regression_tests.cpp` | 808 ms | 545 ms | -33% |
| `modules/graphics/rhi/tests/raster_render_tests.cpp` | 713 ms | 460 ms | -35% |
| `modules/runtime/game_host/tests/session_tests.cpp` | 583 ms | 350 ms | -40% |
| `modules/graphics/renderer/tests/render_graph_reload_render_tests.cpp` | 799 ms | 613 ms | -23% |
| Sum | 5356 ms | 3703 ms | -31% |

These are libc++ numbers from one host, not the budget's metric. No Linux host
was available, so the effect on libstdc++, where the two headers also bring
`<format>`, is not measured here: the profile above bounds it at the 16.4 s the
two headers cost, and the next **Build-time budget** summary is the measurement. The aggregate budget is unchanged. `<filesystem>` in test
fixtures (12.4 s) was the next candidate; see
[Filesystem in test fixtures](#filesystem-in-test-fixtures).

## Filesystem in test fixtures

In the same profile `<filesystem>` cost 12.4 s over 29 inclusions, mostly
through three shared test fixtures that every including test source parsed:

| Fixture | Average per include |
| --- | ---: |
| `modules/content/scene_cook/tests/import_test_support.h` | 817 ms |
| `modules/content/scene_cook/tests/scratch_directory.h` | 710 ms |
| `modules/foundation/filesystem/tests/persistence_fixture.hpp` | 641 ms |

They needed `<filesystem>` (and `<fstream>`, `<random>`) only for scratch
directories, whole-file reads and writes, copies and directory listings.
`ludus_test_files` (`tests/support/test_files.hpp`, defined in
`cmake/EngineTestFiles.cmake`) now provides exactly those operations:
`CreateScratchDirectory`, `CreateDirectories`, `RemoveTree`, `CopyTree`,
`CopyRegularFile`, `RemoveFile`, `ReadFile`, `WriteFile`, `IsExistingPath`,
`IsDirectory`, `GetFileSize`, `GetCanonicalPath` and `VisitDirectory`. Paths
are UTF-8 `std::string_view` inputs, results are `bool` with
`ludus::foundation::String` outputs, and `<filesystem>` is parsed only in
`test_files.cpp`. The library is a static library linked only by test
targets, is never installed, and compiles without exceptions like engine code
(every call uses the `std::error_code` overloads). Production code uses
FoundationFilesystem instead.

The three fixtures no longer include `<filesystem>`; their paths are
`std::string` values joined with `/`. Test sources that use `std::filesystem`
for their own setup (symbolic links, renames, many directory operations) keep
including it directly: `scene_assets_tests.cpp`, `best_effort_import_tests.cpp`,
`reference_emitter_tests.cpp`, `scene_cook_tests.cpp`, `persistence_tests.cpp`,
`persistence_fault_tests.cpp` and `watch_tests.cpp`.

Frontend time of eight test sources on a 10-core Apple M5 (pinned Clang 23,
libc++, `macos-clang-debug` flags from `compile_commands.json`). Each side
compiles the source and its fixture headers as they are on `origin/develop`
(before) or on this branch (after), interleaved. "Trace" is `-ftime-trace`
"Total Frontend", the minimum of five runs (nine for the glTF source); "CPU" is
the minimum user plus system time of a `-fsyntax-only` compile over the same
runs. Other work loaded the host to a load average of 20 to 60 throughout, so
the trace column, which is wall time, is noisy; the CPU column is the steadier
comparison.

| Translation unit | Trace before | Trace after | CPU before | CPU after | CPU change |
| --- | ---: | ---: | ---: | ---: | ---: |
| `modules/content/scene_cook/tests/image_decoder_tests.cpp` | 2285 ms | 676 ms | 867 ms | 555 ms | -36% |
| `modules/content/scene_cook/tests/file_digest_tests.cpp` | 1178 ms | 598 ms | 833 ms | 492 ms | -41% |
| `modules/content/scene_cook/tests/obj_import_tests.cpp` | 1570 ms | 980 ms | 1053 ms | 682 ms | -35% |
| `modules/content/scene_cook/tests/gltf_import_tests.cpp` | 1147 ms | 814 ms | 939 ms | 745 ms | -21% |
| `modules/content/scene_cook/tests/texture_decode_tests.cpp` | 1946 ms | 1074 ms | 1021 ms | 683 ms | -33% |
| `modules/content/scene_cook/tests/ludus_scene_import_tests.cpp` | 1324 ms | 1431 ms | 960 ms | 674 ms | -30% |
| `modules/foundation/filesystem/tests/watch_fault_tests.cpp` | 1339 ms | 1083 ms | 845 ms | 576 ms | -32% |
| `modules/foundation/filesystem/tests/persistence_tests.cpp` | 1059 ms | 756 ms | 898 ms | 666 ms | -26% |
| Sum | 11848 ms | 7412 ms | 7416 ms | 5073 ms | -32% |

`persistence_tests.cpp` still includes `<filesystem>` itself; it gains from the
fixture's `<fstream>` and `<iterator>`. These are libc++ numbers from one
loaded host, not the budget's metric; the next **Build-time budget** summary
measures libstdc++ on the reference runner. The repository-root
`ClangBuildAnalyzer.ini` (`header = 50`, see the profiling section above) lists
enough headers for the per-header budget to inspect such fixtures. Budgets are
unchanged.

## Borrowed views in the RHI headers

The same 2026-11-08 profile ranked the `std::span<$>` template set as the most
expensive instantiation: 49 s over 3490 instantiations. `rhi/raster.h` declared
eleven `std::span<const X>` members and parameters, `render.h` three and
`device.h` one, each instantiated in every translation unit that reaches them.
[PR 1141](https://github.com/The-Ludus-Project/Ludus/pull/1141) replaced them
with FoundationContainers' `BorrowedView` (range-for iteration, no `<span>`
include) and retired the R1 `std::span` exception in
[ADR 0003](../decisions/0003-standard-library-usage-policy.md). The migration
guide for callers is in
[fullscreen rendering](fullscreen-rendering.md).

The two batch **Build-time budget** jobs around the merge show the effect.
[Run 42925791682](https://github.com/The-Ludus-Project/Ludus/actions/runs/42925791682)
validated `4674a7faf` (before PR 1141) and
[run 42957466370](https://github.com/The-Ludus-Project/Ludus/actions/runs/42957466370)
validated `62ec4d11e` (after it). Seconds are converted with each run's own
normalization factor (305.1 / 620.6 and 259.0 / 354.6):

| Analyzer entry | Before | After |
| --- | ---: | ---: |
| `std::span<$>` | 3535 instantiations, 46.9 s | 1638 instantiations, 21.9 s |
| Nine `std::span<const rhi::Raster…>` / `TextureMipUpload` entries | 178 each, 20.8 s | not listed |
| `std::span<const unsigned int>` | 202, 3.1 s | not listed |
| Frontend parsing, normalized | 305.1 s | 259.0 s |

The 46 s aggregate difference also includes the other pull requests merged
between the two candidates, notably
[PR 1139](https://github.com/The-Ludus-Project/Ludus/pull/1139), which shares
renderer and RHI test compilations. The disappearance of the per-type RHI
entries is attributable to PR 1141; the 25 s reduction of the `std::span<$>`
set is an upper bound for it.

Frontend time of eight RHI and renderer translation units on a 10-core Apple M5
(pinned Clang 23, libc++, `macos-clang-development` flags, `-ftime-trace`
"Total Frontend", minimum of three serial runs, before and after compilations
interleaved). The source trees are `26dbd63d8^1` and `26dbd63d8`, the merge of
PR 1141, so only its changes differ. `world_grid.cpp` and
`gpu_preview_camera.cpp` are unchanged by it and measure the headers alone.
Other builds kept the host's load average between 10 and 15:

| Translation unit | Before | After | Change |
| --- | ---: | ---: | ---: |
| `modules/graphics/rhi/src/device.cpp` | 134 ms | 103 ms | -23% |
| `modules/graphics/rhi/src/rhi_metal.mm` | 508 ms | 495 ms | -2% |
| `modules/graphics/renderer/src/renderer.cpp` | 415 ms | 341 ms | -18% |
| `modules/graphics/renderer/src/render_graph.cpp` | 262 ms | 241 ms | -8% |
| `modules/graphics/renderer/src/render_graph_forward.cpp` | 180 ms | 145 ms | -20% |
| `modules/graphics/renderer/src/render_graph_ray.cpp` | 179 ms | 146 ms | -19% |
| `modules/graphics/renderer/src/world_grid.cpp` | 167 ms | 143 ms | -14% |
| `modules/graphics/renderer/src/gpu_preview_camera.cpp` | 203 ms | 172 ms | -15% |
| Sum | 2048 ms | 1787 ms | -13% |

`rhi_metal.mm` is dominated by the Metal framework headers. With
`-ftime-trace-granularity=0`, `world_grid.cpp` instantiates 26 `std::span`
classes before and 6 after; the remaining six are `std::byte` and
`unsigned char` spans reached through headers that still include `<span>`,
such as FoundationContainers' `StaticArray` interoperability. Those container
interfaces, and the `std::span` parameters left in other modules' public
headers, are the next candidates for the same change.

## Borrowed views in the container headers

After PR 1141 the `std::span<$>` set still cost 1638 instantiations, 21.9 s
normalized, in
[run 42957466370](https://github.com/The-Ludus-Project/Ludus/actions/runs/42957466370)'s
**Build-time budget**. Its ClangBuildAnalyzer capture also shows the `<span>`
header itself parsed in 500 of 664 translation units, 28.7 s raw (21.0 s
normalized, factor 259.0 / 354.6). FoundationContainers' `array.hpp` and
`static_array.hpp` were the first includer in 298 of them.

Attribution, measured before the change. Each `std::span` instantiation event in
the capture is assigned to its innermost source file. Container headers trigger
few of them: about 0.7 s raw through `StaticArray`, `Array`, `RingBuffer` and
`StaticBitSet` together. Most come from `content.h` (3.9 s), `byte_order.hpp`
(3.5 s), libstdc++'s `<format>` (2.4 s), the audio headers (3.2 s) and
translation units' own code (9.8 s). The container cost is the `<span>` parse
in translation units that reach it only through a container. The local include
graph of every compilation in `macos-clang-debug` at `9fee583de` (preprocessor
`-M` output) gives each unit's set of `<span>` includers. Combined with the
capture's per-unit timings:

| Headers made span-free | CI units no longer reaching `<span>` | `<span>` parse | `std::span` instantiations | Normalized |
| --- | ---: | ---: | ---: | ---: |
| FoundationContainers | 152 | 8.4 s | 147, 2.7 s | 8.1 s |
| + `log_format.hpp`, `byte_order.hpp`, `string.hpp`, `component_pool.hpp` | 164 | 9.0 s | 168, 3.1 s | 8.8 s |
| + `scene_format/material_program.h` | 217 | 12.2 s | 291, 5.5 s | 12.9 s |
| + `content.h`, `hash.hpp`, `filesystem.hpp` | 245 | 14.0 s | 405, 7.5 s | 15.7 s |

The containers carry most of the gain on their own. Logging, `byte_order` and
strings rarely remain the only includer, so they add little. The next lever is
`material_program.h`, which needs `byte_order.hpp`'s span API first. The
estimate ignores libstdc++ headers that include `<span>` (`<format>`), so it is
an upper bound for the units that include them.

The change converts `Array`, `StaticArray`, `FixedArray`, `RingBuffer`,
`SortedMap` and `StaticBitSet` to `BorrowedView` and drops their `<span>`
includes. `ComponentPool` follows, so `gameplay/world`'s public headers no
longer include `<span>` through it. Callers of other modules' remaining
`std::span` APIs include the opt-in `span_compatibility.hpp` (`MakeSpan`,
`MakeBorrowedView`); see the
[container architecture](../architecture/container-systems.md#borrowed-contiguous-views)
and [ADR 0003](../decisions/0003-standard-library-usage-policy.md).

Frontend time on a 10-core Apple M5 (pinned Clang 23, libc++,
`macos-clang-debug` flags, `-ftime-trace` "Total Frontend", minimum of three
serial runs, before and after compilations interleaved). The source trees are
`9fee583de` and the change's commit; none of these sources changes, so they
measure the headers alone. `renderer.cpp` and `world_grid.cpp` still reach
`<span>` through other headers and serve as controls. The host's load average
stayed between 5.1 and 5.3:

| Translation unit | Before | After | Change |
| --- | ---: | ---: | ---: |
| `modules/foundation/geometry/src/path.cpp` | 44 ms | 35 ms | -22% |
| `modules/gameplay/world/src/entity_registry.cpp` | 39 ms | 30 ms | -24% |
| `modules/foundation/threading/src/worker_queue.cpp` | 37 ms | 28 ms | -24% |
| `modules/tooling/shader_language/src/parser.cpp` | 75 ms | 74 ms | -2% |
| `modules/platform/src/window.cpp` | 85 ms | 82 ms | -3% |
| `modules/graphics/rhi/src/device.cpp` | 97 ms | 96 ms | -1% |
| `modules/graphics/renderer/src/visibility_buffer.cpp` | 98 ms | 96 ms | -1% |
| `modules/graphics/renderer/src/render_graph_storage.cpp` | 94 ms | 92 ms | -2% |
| `modules/graphics/renderer/src/renderer.cpp` (control) | 336 ms | 337 ms | +0% |
| `modules/graphics/renderer/src/world_grid.cpp` (control) | 116 ms | 116 ms | +0% |
| Sum | 1022 ms | 987 ms | -3% |

With `-ftime-trace-granularity=0`, `device.cpp` and `path.cpp` no longer parse
`<span>` or instantiate `std::span`. `renderer.cpp` still parses it, but its
`std::span` instantiations fall from 16 to 5. libc++'s `<span>` is cheap when its
dependencies are already loaded, so on macOS the saving concentrates in small
units, about 9 ms each. On the Linux libstdc++ budget job, `<span>` averages
57 ms per unit because it includes `<array>`. The first batch **Build-time
budget** after the merge is the measurement of record for the estimate above.


## Span-free byte-order and material-program headers

[Issue #1343](https://github.com/The-Ludus-Project/Ludus/issues/1343) moves
`BorrowedView` to FoundationBase and removes `<span>` from the byte-order and
material-program headers. Compiler dependency output confirms that
`scene_format_tests.cpp` drops `<span>`. FoundationBase's
`diagnostic_output.cpp` still includes it and serves as a control.

The clean-compile comparison used the same sources from baseline `9c4b939fc`
with each revision's headers. The compiler was Clang 23.1.3 with libc++ and
macOS Debug flags, with the compiler cache disabled. These are the minima of
three serial before/after pairs, with build order alternated. Times are Clang
`-ftime-trace` **Total Frontend**, in milliseconds.

| Translation unit | Before | After | Before range | After range |
| --- | ---: | ---: | ---: | ---: |
| `scene_format_tests.cpp` | 8,368 | 9,234 | 8,368–14,730 | 9,234–20,939 |
| `diagnostic_output.cpp` (control) | 1,223 | 835 | 1,223–2,659 | 835–1,668 |

The warm edit-to-test check used two equivalent, already-built Ninja trees
with the same Debug flags, Catch2 and FoundationBase support libraries. It
appended the same comment to the material-program test caller on each side.
`ninja -v scene_format_tests` reran only the Clang compile of
`scene_format_tests.cpp` and the link of `scene_format_tests`. Each build was
followed by `./scene_format_tests '[scene_format][materials]'`. All runs passed.

| Warm measurement, three interleaved pairs | Before | After |
| --- | ---: | ---: |
| Edit-triggered build through test result (seconds) | 5.472, 4.935, 5.538 | 5.539, 5.784, 5.680 |
| Caller **Total Frontend** (milliseconds) | 3,410, 3,649, 3,939 | 4,095, 3,869, 3,252 |

The host was shared and under heavy load. Both clean and warm differences were
within run-to-run variation. The local result establishes the include removal
and leaves the aggregate build-time benefit to the batch measurement. The
[pre-change build budget](https://github.com/The-Ludus-Project/Ludus/actions/runs/44871868793/job/136748150276)
recorded 268.7 s of frontend parsing and 251.6 s normalized against the 320 s
budget. The [first successful batch containing the change](https://github.com/The-Ludus-Project/Ludus/actions/runs/45067503758/job/137347040844)
built candidate `6a8ee3979` and recorded 298.6 s of frontend parsing and
281.9 s normalized, within the same 320 s budget. Other changes landed
between these measurements, so the aggregate difference cannot isolate
the cost of removing `<span>`.

## Build graph check

Header parse budgets miss work that the build graph itself repeats: a source
listed by several targets is compiled once per target. The editor application
and its test executables listed the same sources, so render-graph sources were
compiled five times, the application's sources twice, and the renderer shaders
and Qt resources once per executable as well.

`tools/check_build_graph.py` reads a configured tree's `compile_commands.json`,
maps every compilation to the target that owns its object file, and fails when
a source is compiled by more than one target:

```bash
python3 tools/check_build_graph.py out/build/macos-clang-development
```

It counts compilations instead of timing them, so its result does not depend on
host load or runner speed. `config/build_graph.json` lists the exceptions:

- A **variant** compiles differently for each target: fault-injection backends,
  the editor's configuration tests without the GPU preview. Each rule states
  its reason.
- A **baseline** entry is identical duplication not yet migrated. The list may
  only shrink: once a tree containing every target a rule names compiles each of
  its sources once, the check fails until the rule is removed.

The source/tooling job runs its unit tests. The build-time budget, Linux editor
and macOS native jobs run the check on their configured trees and add a
summary table to the job summary. A new duplicate fails the batch; share the
source through a library instead (see AGENTS.md, Build-time hygiene).

### Editor shared objects

The editor now compiles each shared source once in an OBJECT library
(`apps/editor/CMakeLists.txt`, Shared editor objects): the render-graph model,
canvas and authoring panels, presentation, content, project explorer, document
well, texture display, the application objects with their compiled shaders, the
Qt resources, and the tests' Catch2 entry point. Every executable links the
same objects it previously compiled itself, so the linked code is unchanged.
Compilation dependencies belong to the object target that compiles each source;
an executable's usage requirements do not propagate back into its object libraries.
For the browser editor, `editor_files.cpp` uses Qt's private browser file API, so
`ludus_editor_content` privately links `Qt6::CorePrivate` only under Emscripten.
The build-contract regression compiles the actual browser dependency block,
rejects the former executable-only dependency, and checks the native branch
without a Qt package.
The generated LTC table, 213,000 lines of constant data, is likewise compiled
once and linked into the renderer and both renderer test executables.

Renderer tests link the production renderer and RHI archives. The renderer's
CPU reference paths and test oracles use `-ffp-contract=off`. Deterministic tests
supply reference backend objects directly at link time, satisfying the RHI
backend symbols before native device objects are pulled from the archive.
The reference raster and unsupported ray implementations each compile once.
Storage-allocation failure injection is compiled into the shared RHI registry
only when tests are enabled, with its declaration kept in a private header.
`config/build_graph.json` grants no renderer or RHI production-source variants.
The five CPU test oracles (`modules/graphics/renderer/tests/*_oracle.cpp`)
compile once, with `-ffp-contract=off`, in the static `ludus_renderer_test_oracles`
library; see [Renderer and RHI test compilations](#renderer-and-rhi-test-compilations).

The assertion runtime also shares its identical objects between FoundationBase
and the isolated fake-platform death-test executable. Each final binary still
selects its own platform implementation and owns its own assertion state; the
fake executable does not link the native FoundationBase runtime. Its object
target owns the foundational includes directly, including when PCH is enabled,
so it must not acquire a dependency back on FoundationBase.

The shared Catch2 entry object is test-only and keeps exceptions enabled, along
with its generated MOC aggregation unit. The effective exception-policy check
identifies the owning target from the object output, admits test source and that
test target's own generated MOC, and retains exception-free production objects.
Real-compiler regressions reject production opt-ins even when an include path or
definition contains a test-like target name.

Equivalence was checked from the compile databases before and after, with the
exception mode normalized (test executables and their Catch2 entry objects
compile with `-fexceptions`; shared production objects use the engine libraries'
exception-free mode):

- Every shared editor source preprocessed identically (`-E -P`) for all of its
  former consumers, except the variants that now stay per target. Code
  generation flags differed only in the exception mode.
- Each object library's compilation of a source preprocessed identically to the
  former `ludus_editor` or `ludus_editor_tests` compilation of that source
  (158 sources). The one difference is `render_graph_defaults.cpp`'s path to its
  default graph package, which now lives under the object library's build
  directory.

Measured on `macos-clang-development` with the editor, its preview and tests:

| Clean build | Before | After |
| --- | ---: | ---: |
| Compilations (all targets) | 1734 | 1376 |
| Compilations of an already compiled source | 468 | 109 |
| Lines of main source files compiled | 1,866,091 | 1,049,515 |
| Editor compilations | 769 | 413 |
| Editor Qt resource compilations | 86 | 28 |
| Editor shader artifacts compiled by slangc | 42 | 21 |
| Editor host render-graph cooks | 4 | 2 |
| LTC table compilations (213,000 lines) | 3 | 1 |

The remaining 109 are the 94 variant and 15 baseline compilations above.

A clean rebuild of every editor target (engine libraries already built, editor
objects deleted, ccache disabled, `--parallel 8`) on a shared 10-core Apple M5
compiled 747 → 381 translation units and used 1,045 → 626 s of CPU (user plus
system, `/usr/bin/time`), 40% less. Wall time went from 184 to 154 s, but the
host load differed (about 20 and 30), so no wall-time improvement is claimed.
CPU time also rises with contention: a repeat of the after side at load 50–60
used 1,113 s. The pair above ran the before side at the lower load, so its
direction holds; the translation unit counts are the load-independent result.
Generated shaders and graphs were not rebuilt in this pair; their halved counts
are in the table. Compare the CI job summaries' build times across several
batches before drawing conclusions about runner wall time.

### Clean macOS engine and editor build

On an Apple silicon Mac with 16 GiB of RAM, the full default build of
`macos-clang-development` finished about two minutes sooner after the changes
below. Both runs used revision `5f89b1b3b`, first unchanged and then with the
build changes applied. The times describe one pair on a shared host.

| Measurement | Before | After |
| --- | ---: | ---: |
| CMake configure and generate | 12.9 s | 18.1 s |
| Full Ninja build | 665.6 s | 542.5 s |
| Configure plus build | 678.5 s | 560.5 s |
| Build CPU time, user plus system | 1,866.4 s | 1,859.6 s |
| Final editor link, symbols and bundle, included above | 55.8 s | 13.2 s |

The runs used Clang 23.1.3, CMake 3.29.6, Ninja 1.11.1.3, eight jobs,
warnings as errors, render preview and crash capture. Tests and ccache were off.
Each run started with a new build tree and reused the same downloaded sources,
SDK and installed dependencies. Setup and downloads were outside the timing.
For this comparison, the profiling harness used the normal native editor
precompiled headers and Clang time traces. The header budget run disables
precompiled headers, so its numbers answer a different question.

The main changes affect when work runs and how often it repeats.

- The application Qt meta-object scan started 244 s into the build instead of
  366 s. Ninja waits for the generated inputs and can overlap the scan with
  library builds. The application already owns the main window's meta-object.
- Single-source targets skipped six private precompiled headers. The engine
  stopped including `<utility>` in `core.h`, and the filesystem scheduler and
  game host now use FoundationTime for monotonic clock reads.
- On the native LLVM toolchain, one archive command replaces and indexes a
  static C++ library. The total elapsed time summed over static library jobs
  fell from 100.5 s to 35.4 s. Parallel jobs overlap, so these times cannot
  be added to the wall-clock savings.
- The executable linker took about a second in each run. The final step also
  links debug information. On the same executable, switching the system
  `dsymutil` to its parallel linker took 10.6 s versus 19.5 s with its default.
  Both symbol bundles matched the executable UUID and resolved the same source
  lines in `main` and the main window constructor.

CPU time barely changed. Background load varied enough to affect even
unchanged targets. Compare several runs before projecting the savings to
another machine. Check the next unchanged build as well. A Metal ray-query
compute stage previously declared nonexistent GLSL ES raster outputs and
forced ten Ninja steps on each rebuild. With the compute outputs declared,
the next full Ninja invocation found no work and took 0.31 s.

### Renderer and RHI test compilations

The 2026-11-08 batch profile ([run 42522837843](https://github.com/The-Ludus-Project/Ludus/actions/runs/42522837843))
showed `ludus_renderer_tests` recompiling 52 renderer sources (27.6 s parse,
10.5 s code generation) and the RHI sources compiled by three targets, about
17 s more. PR 1139 removed those variants (see Editor shared objects above). Its
reason, the deterministic reference backend, needed a link-time choice, not a
second compilation: the tests link reference backend objects ahead of the RHI
archive, and the storage-failure hook is compiled into the shared registry in
test-enabled builds.

The five CPU test oracles were the remaining renderer duplicates. Each was
compiled by every executable that called it: with `-ffp-contract=off` in
`ludus_renderer_tests`, and with the default contraction in
`ludus_renderer_render_tests`, `ludus_render_graph_ray_tests` and
`ludus_one_more_vertex_oracle_tests` (which also compiled `one_more_vertex_oracle.cpp`
identically to `ludus_render_graph_ray_tests`). No consumer needed contracted
arithmetic, and the renderer's CPU reference paths already disable it. The
oracles now compile once in the static `ludus_renderer_test_oracles` library
with `-ffp-contract=off`, so the CPU oracle tests and the GPU parity suites
compare against the same objects. A static archive lets each executable pull only
the oracles it calls. The oracle variant rule is gone from `config/build_graph.json`;
parity and oracle tolerances are unchanged.

Measured on `macos-clang-debug` with tests and shader tools enabled and the
editor off. The compilation counts come from `tools/check_build_graph.py`.
CPU is the user plus system time of replaying every `compile_commands.json` entry
whose object lies under `modules/graphics/renderer` or `modules/graphics/rhi`,
8 at a time, without ccache, on a shared 10-core Apple M5:

| Tree | Compilations | Extra (variant) | Renderer/RHI compilations | Their CPU |
| --- | ---: | ---: | ---: | ---: |
| Before PR 1139 (`181ee44ab`) | 898 | 97 | 349 | 182.8 s (load 39) |
| PR 1139 (`9c4669f8a`) | 825 | 24 | 276 | 165.3 s (load 27) |
| `develop` before the oracle library (`5c7824bae`) | 899 | 25 | — | — |
| Oracle library | 894 | 20 | — | 1.7 s for the 5 oracles |

PR 1139 removed 73 compilations and about 17 s (10%) of the renderer and RHI
compile CPU in this single pair; the load differed, so the CPU difference is
indicative and the counts are the load-independent result. The oracle library
removes 5 more compilations, about 2 s of CPU. Later `develop` rows include the
sources added since PR 1139.

## Fresh worktree setup cost

A new agent worktree runs
`./init.sh --cli macos-clang-development --preset-only --locked --with-tests`
and then a clean `./scripts/build macos-clang-development`. These runs measure
that cost and the opt-in caches in
[Sharing caches between checkouts](building.md#sharing-caches-between-checkouts).
Every run used commit `8f570f74` on a 10-core Apple M5 with 16 GB. Other
agents' builds shared the host, with load averages from 24 to 109. Wall time
moved with that load, so the tables report ranges and CPU time (user plus
system, from `/usr/bin/time`), which moved much less. Runs during which the
host slept are excluded from wall-time figures.

| Fresh checkout | Checkout-local caches (two runs) | Shared caches, first checkout | Shared caches, later checkouts |
| --- | ---: | ---: | ---: |
| `./init.sh` wall time | 219–814 s | 288 s | 11–16 s |
| `./init.sh` CPU time | 409–491 s | 437 s | 6–14 s |
| Clean build wall time | 342–512 s | 122–1531 s | 79–195 s |
| Clean build CPU time | 517–557 s | 472–964 s | 97–110 s |
| ccache hits | not used | 1 of 392 | 380 of 392 |
| `out/conan/` size | 667–672 MB | 144 KB | 144 KB |
| Shared Conan home | none | 673 MB | 673 MB, shared |
| Shared ccache | none | 52 MB | 61 MB after four builds, shared |

`out/host-tools/` stayed 155 MB in every checkout. The later-checkout init
times ran at load 24–31; the first-checkout init ran at load 37–58.

### Where a checkout-local init spends its time

A checkout-local init builds five Conan packages from source: Catch2,
FreeType, HarfBuzz, and Conan's own `ninja` and `pkgconf` build tools. In the
slower baseline run, at load 60–76, the Conan install took 728 of 814 s.
HarfBuzz alone took 417 s, including 55 s to unpack its source archive. The
virtual environment and pinned Python packages took 51 s at that load and
4 s at load 24. The macOS SDK compile/link probe runs twice per init, at
0.8–7 s each. Downloads were at most about 15 s. A checkout-local cache also
keeps 517 MB of build folders in its 672 MB.

### Conan sharing options

| Option | Saved per later checkout | Per-checkout cost | Notes |
| --- | --- | --- | --- |
| `core.download:download_cache` | Downloads only, about 15 s | Still builds all five packages, 672 MB | Conan locks it for concurrent use |
| `conan cache save` / `restore` | The package builds | 60 s wall and 279 MB to restore (4 s CPU) | Saving took 300 s wall at load 70 and must be redone whenever recipes or `conan.lock` change |
| Shared `LUDUS_CONAN_HOME` | The package builds and downloads | 144 KB | One 673 MB home; `./init.sh` serializes its Conan steps |

The shared home costs nothing extra for the first checkout: its 437 s of
init CPU falls within the checkout-local range. A second init started while
the first held the lock printed the waiting message after 29 s. It waited
226 s, then installed every package from the cache in 9 s, with 12 s of CPU
for the whole init.

### Compiler cache across checkouts

A clean development build compiles 392 cacheable C and C++ translation
units. The four Objective-C++ files have no ccache launcher. Three later
checkouts at different paths reused 380 of them:
`/private/tmp/ludus-wtcost-d`, `/private/tmp/ludus-wtcost/nested/e` (two
directories deeper), and a worktree under `/Users/.../.claude/worktrees/` (no
symlink in its path). Their clean builds used 97–110 s of CPU, about a fifth of
a checkout-local build, and took 79–195 s at load 70–109. The 12 misses are
test and sample translation units whose definitions name an absolute checkout
path: scene goldens, text and game-host fixtures, and the smoke app's font.
Six more such units hit in ccache's preprocessed mode, because they do not use
the definition.

Filling an empty cache added no measurable CPU at moderate load: 472 s at load
24–40. A second fill at a sustained load near 100 used 964 s, 255 s of it
system time. At that load even CPU time inflates, so that run says more about
the host than about ccache.

Before the launcher handled symlinked checkout paths, each checkout under
`/private/tmp` hit only 1 of 392. CMake spelled its paths `/tmp/...`, and
ccache relativized them from the resolved working directory, through `/` and
the checkout's own directory name. Listing both spellings in `base_dir` and
setting `PWD` to the build directory fixed this. The `/Users` checkout above
then reused objects compiled under `/private/tmp`.

Sharing leaves incremental builds unchanged. After a warm build, touching
`core.h` dirtied 381 Ninja steps, as in a checkout-local tree, even though the
depfiles now list relative paths. A reused object records its source as
`../../../modules/...` and names the build directory of the checkout that
compiled it first as `DW_AT_comp_dir`. A checkout-local object records the
absolute source path and its own build directory.
