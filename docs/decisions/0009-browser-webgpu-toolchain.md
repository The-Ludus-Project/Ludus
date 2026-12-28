# ADR 0009: Browser WebGPU toolchain and feasibility probe

## Status

Applied to W0 and the W1 FoundationBase browser target. Compiler and package
validation do not establish flag-free real-device
or itch.io compatibility. See the implementation plan and probe evidence.
The pin moved from Emscripten 4.0.23 to 7.0.5 in
[#3184](https://github.com/The-Ludus-Project/Ludus/issues/3184); see
[Emscripten 7.0.5 qualification](#emscripten-705-qualification).

## Context

Ludus currently builds a Linux/Wayland/Vulkan engine. Its FoundationBase runtime
explicitly requires Linux. Browser adapter/device creation is asynchronous and
cannot be implemented by changing the native compiler or packaging its output.

The user selected WebGPU for browser rendering. Before changing engine APIs,
we need a reproducible C API probe and a tested compiler/dependency pair.

## Decision

Use the toolchain pinned in `config/web_toolchain.json`: Emscripten 7.0.5,
SDK build revision `0c579737e35d4ae5609d3984dbda51ac113f7dff`, and its vendored
Emdawnwebgpu `v20261105.214757` remote port. An Emscripten release and the port
it vendors change together. Apply
`--use-port=emdawnwebgpu:cpp_bindings=false` at compilation and final linking.
Use the C API rather than Dawn's less stable C++ wrapper.

The installed SDK reports LLVM `24.0.0git`, revision
`57e4f60633e86b57c995d8415ee79b26f9f30c7c`; its libc++ reports `_LIBCPP_VERSION`
`230103`. These are the SDK's components, not the native reference toolchain,
which [ADR 0025](0025-llvm-toolchain-pin.md) pins together with the repository's
clang-format and clang-tidy. A future SDK upgrade is a separate change requiring
probe, analysis, and runtime evidence.

The W0 probe is a standalone CMake project in `tools/webgpu-probe`. It includes
only Ludus's numeric aliases and does not link FoundationBase or bypass the
Linux runtime guard. It uses C++23, no extensions, `-fno-exceptions`, the project
warning set, and warnings-as-errors. It validates the pinned language/toolchain
before requesting an adapter. The historical
standard-library format/conversion feature checks were retired with the build-time
cleanup; probe diagnostics use bounded, allocation-free decimal output.

Use one browser thread without pthreads, Asyncify, JSPI, or a requirement for
cross-origin isolation. Adapter/device callbacks use `AllowSpontaneous`; their
state lives for the module lifetime. Frame callbacks return to the browser for
presentation. The port's `wgpuSurfacePresent` is unsupported; do not call it.

Only the probe uses direct DOM status reporting without the engine logger.
Normal engine diagnostics still use FoundationLogging; W1/W2 must implement
browser infrastructure without coupling assertions to it.

## Consequences

- Native presets, dependencies, public APIs, and installed SDK stay unchanged
  in W0. W1 introduces browser engine targets only after the local feasibility
  gate is satisfied.
- W0 owns no gameplay, shader pipeline, responsive window, or resource-recovery
  API. The fixed-size clear demo retains startup GPU handles until page unload;
  per-frame handles are released. W4 must provide explicit cleanup/cancellation.
- WebGPU capability and adapter/device failures are visible in the shell;
  unsupported platforms have no WebGL fallback. Actual supported combinations
  are determined by execution evidence, not by browser branding.
- The remote port verifies its archive with the pinned SHA512. The script
  rejects a different SDK version or remote-port version/checksum. Emscripten
  uses MIT/UIUC licensing; Dawn/Emdawnwebgpu includes BSD and Emscripten notices.
  The package includes the licenses supplied by the pinned SDK/port and Ludus.
- The standalone probe is outside the engine scripts' source traversal, so it
  has an explicit formatting/tidy command using the repository settings and
  actual wasm/port include paths. Do not count native tidy as web coverage.
- Localhost and an iframe harness are preliminary checks. Actual HTTPS/itch.io
  embedding and real-device rendering remain separate acceptance gates.

## W1 extension

The same SDK now compiles the actual FoundationBase target through isolated
root browser presets. No native Conan libraries, Vulkan/Volk, Wayland, logger,
profiler, or diagnostic helper enter that graph. Other modules remain native
until their stages. Foundation macros explicitly identify Web/wasm32. Browser
ASSERT dialogs are unavailable, debugger attachment is Unknown, and enabled
ASSERT/REQUIRE/FATAL terminate; CHECK reports and returns. Native behavior and
policy version 2 are unchanged. Browser SDK variants append `-web-wasm32`.

Emergency records use a bounded console bridge that contains JavaScript errors
and returns delivery status. The JavaScript catch is inside EM_JS; C++ remains
exception-free. This promises no JavaScript allocation/latency bound or durable
console storage. An explicit wasm debug break is non-resumable. The common
control wire codec is shared, but browser control sockets are unsupported.

Development probe linking uses `-g0 -g2` for named wasm functions without retaining
DWARF, avoiding the SDK's limited post-link optimization warning. Full engine
logging/profiling and lifecycle work are separate stages. See the W1 evidence.

## Emscripten 7.0.5 qualification

[#3184](https://github.com/The-Ludus-Project/Ludus/issues/3184) replaced
Emscripten 4.0.23 and Emdawnwebgpu `v20251002.162335`. The newest candidate
passed its first checks, so the fallback candidates 6.0.13 and 5.0.7 were not built.

### Changes the newer SDK required

| Change in the SDK | Effect | Ludus change |
| --- | --- | --- |
| A Wasm Workers link no longer includes pthread stubs | The audio package failed to link `std::mutex` | `modules/audio/src/browser/worker_mutex.cpp` implements the mutex functions with the SDK's lock; see [audio lifetime](../development/audio-content-evidence.md#owner-and-guest-lifetime) |
| The runtime symbol `_wasmWorkersID` is gone | The audio host could not name its worker | `modules/audio/src/browser/host.js` keeps its own counter |
| MEMFS file `contents` must be a `Uint8Array` | Truncating a never-read file in an opened project folder threw | `apps/editor/browser/host_folder.js` stores an empty array instead of `null`; `tools/web-browser-tests/host_folder_fs.mjs` covers it |
| `open` applies the process umask to created files | The folder mount's copy of that call differed | `host_folder.js` applies it too |
| The compiler is Clang 24 | The Behavior admission profile accepted only Clang 22 | `config/behavior_profiles.json` lists 24, and 22 for the rollback |
| libc++ includes fewer headers indirectly, and `.emscripten` paths start with `$CFGDIR` | Qt 6.10.3 did not build. Neither it nor 6.11.3 found the compiler when an application configured | Qt 6.11.3 has the missing headers; one [change to a Qt CMake helper](../development/browser-editor.md#ludus-changes-to-qt) in `scripts/python/editor_web.py` |
| `em++` no longer passes the deprecated `EMSCRIPTEN` macro; `emscripten.h` defines it | Analysis passed a macro that the compiler does not | The analysis commands in `scripts/python/web_build.py` and `scripts/webgpu-probe` drop it |

### Qualification runs

These ran on Ubuntu 26.04 x86-64 with the new pin. The hosted
[browser workflow](https://github.com/The-Ludus-Project/Ludus/actions/runs/52176701551)
and [Editor workflow](https://github.com/The-Ludus-Project/Ludus/actions/runs/52179312107)
also passed on Ubuntu 24.04, including the packaged Chromium tests with the extracted
Release ZIP and the Editor's Chromium journeys.

| Check | Result |
| --- | --- |
| `./scripts/webgpu-probe build`, `check` and `package`, both configurations | Pass |
| `./scripts/test` on `web-emscripten-development` and `web-emscripten-release` | Pass, 50 of 50 on each |
| `./scripts/check web-emscripten-development --all` | Pass |
| `./scripts/check --analyzer` on both presets (advisory) | Unchanged: 21 development and 20 Release findings, the same with the headers of 4.0.23 |
| Installed raster, collision, rigid-body, animation and renderer SDK consumers | Build; the three Node programs run and pass |
| Behavior provider and visual sequence, run and check, both presets | Pass |
| Audio package in Chromium 159 and Firefox 159 | Pass |
| Every installed browser header compiled alone | Pass |
| `scripts/build-web-editor --bootstrap` with Qt 6.10.3, then 6.11.3 | Pass |
| Editor samples, viewport with World edits, and host-folder journeys in Chromium 140 with SwiftShader | Pass |

### Browser minimums

An Emscripten release sets the oldest browsers its generated JavaScript and
library code target. Ludus keeps the defaults of 7.0.5
([`settings.js`](https://github.com/emscripten-core/emscripten/blob/7.0.5/src/settings.js)).
They are lower bounds on syntax and Wasm features, not a statement that the
graphics backends work there.

| Browser | 7.0.5 default minimum | WebGPU path qualified on | WebGL 2 path qualified on |
| --- | --- | --- | --- |
| Chrome / Chromium | 93 | 140 (SwiftShader in CI, Intel UHD 620, Apple M5), 156 (Apple M5), 159 (Intel UHD 620) | 140 (SwiftShader in CI, Intel UHD 620), 156 (Apple M5), 159 (Intel UHD 620) |
| Firefox | 92 | None | None |
| Safari | 15.4 | None | None |
| Node.js (tests only) | 18.3 | Not applicable | Not applicable |

The physical-adapter rows come from the
[GPU coverage ledger](../development/gpu-coverage-ledger.md) and were recorded
with 4.0.23. The audio package has its own
[browser matrix](../development/audio-content-evidence.md#browser-qualification).

### musl `qsort` and CVE-2026-40200

[CVE-2026-40200](https://www.openwall.com/lists/musl/2026/04/10/3) is stack
corruption in the `qsort` of musl 0.7.10 through 1.2.6. The advisory puts the
32-bit threshold, which applies to wasm32, above about seven million elements,
and only for some element orders. Emscripten 6.0.4 backported the fix
([emscripten#27029](https://github.com/emscripten-core/emscripten/pull/27029)),
and the 7.0.5 source contains it, so payloads built with the pin are not affected.

Ludus code calls neither `qsort` nor `bsearch`. FreeType and HarfBuzz do, so a
payload that links them can contain musl's `qsort`. The browser Editor does: its link
map lists the function, and Qt bundles both libraries. So does a program that
opens fonts through `Ludus::Text` from the installed SDK. The browser modules,
smoke app, audio package and SDK consumers built in this repository do not: their
function names contain no `qsort`, although some keep the word in debug
information. An Editor or font payload built with 4.0.23 contains the affected
function. FreeType sorts font tables, glyph names and kerning pairs,
so a font would need millions of such records to reach the threshold.
Rebuild such a payload with the current pin.

### Upgrade an existing checkout

Rerun `./init.sh --cli web-emscripten-development --preset-only`, or
`python3 scripts/build-web-editor --bootstrap` for the Editor. An SDK manager
installs only the releases it was published with, so both commands first replace a
manager that does not list the pinned release, using the pinned and verified
archive. The web presets then configure from a fresh cache, because CMake keeps the
previous compiler's results. A manual setup needs the archive extracted again as in
the [probe guide](../development/tools/webgpu-probe.md#prepare-the-tools).

### Rollback

Restore these six values in `config/web_toolchain.json`, then
[prepare the SDK again](#upgrade-an-existing-checkout):

| Key | Previous value |
| --- | --- |
| `emscripten` | `4.0.23` |
| `emsdk_archive` | `https://github.com/emscripten-core/emsdk/archive/refs/tags/4.0.23.tar.gz` |
| `emsdk_archive_sha256` | `a91a4c1f42dbb0345faac093161e27d43e9b6964840d8c8d80976ab8d3eaf2d3` |
| `sdk_revision` | `aaa43392544d695232b70eda706d751f18980c2a` |
| `emdawnwebgpu` | `v20251002.162335` |
| `emdawnwebgpu_sha512` | `ed15672c2c495a77c764929e6979f4e155bf8b9c46dee5b0f234f3208a708bc2b846d89eef345b725d03454b56d549531f48fc84ff2afe7627d14115893b0fb0` |

Restore the matching port ZIP as well. Without it, setup downloads the ZIP from
Dawn's release and verifies it against the restored checksum.

```sh
git restore --source=7bc2a010c -- third_party/emdawnwebgpu/emdawnwebgpu_pkg-v20251002.162335.zip
```

The source changes above also work with 4.0.23. With only these values restored,
`./scripts/webgpu-probe build` and `check`, the host-folder checks, and the audio
package's build and browser tests in Chromium 159 and Firefox 159 passed.

## References

- [Pinned remote port and integrity checksum](https://github.com/emscripten-core/emscripten/blob/7.0.5/tools/ports/emdawnwebgpu.py)
- [Official browser C API integration](https://emscripten.org/docs/porting/multimedia_and_graphics/WebGPU-support.html)
- [Browser application lifetime and event loop](https://emscripten.org/docs/porting/emscripten-runtime-environment.html)
- [itch.io HTML5 packaging and embedding](https://itch.io/docs/creators/html5)
