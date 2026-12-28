# ADR 0003: C++ Standard Library and C Runtime Usage Policy

## Status

Accepted.

## Context

Ludus needs control over allocation, layout, error handling and portability.
The world demo's dependency on floating-point `std::from_chars` exposed a
library-availability problem on the pinned macOS toolchain: selecting C++23
language mode did not make that operation available. New runtime facilities
must therefore use Ludus-owned implementations unless this policy explicitly
permits a narrowly scoped standard-library or C-runtime operation.

This decision supersedes the earlier permission to introduce STL containers
while waiting for custom allocation. Existing uses remain migration debt;
changing this policy does not require an unrelated repository-wide rewrite.

Production code includes `modules/`, `apps/`, and `examples/`. Test-only code
may use standard-library facilities for fixtures and independent reference
checks, but must exercise the production implementation. Benchmark-only harnesses
may use standard-library/CRT facilities to collect, analyze and report measurements;
this exemption does not apply to the production code being measured or permit
substitute STL implementations of the measured operation. Third-party and
generated code are exempt; their dependencies must remain private and do not
establish permission for production call sites.

## Decision

### Banned in engine code (do not introduce)

| Facility | Why | Use instead |
| --- | --- | --- |
| `<iostream>`, `std::cout`, `std::cerr`, `std::endl` | Heavy global stream objects with static-init cost; encourages ad-hoc logging | `LUDUS_LOG_*` from `FoundationLogging`; the emergency path for pre-init/fatal |
| C++ exceptions (`throw` / `try` / `catch`) | Engine builds with `-fno-exceptions` | Status codes, `bool`, Ludus-owned results, out-parameters (see `AGENTS.md`) |
| `std::uint32_t`, `std::size_t`, raw `float`/`double`, etc. as spellings | Widths should be explicit and consistent | `uint32`, `usize`, `float32`, ... from `types.h` |
| `<format>` and `std::format`/`std::vformat`/format-to/argument-store calls (including repository-owned tests) | Large parsing and template-instantiation cost | Bounded Ludus formatter; check truncation/error status |
| `<sstream>` in engine code | Allocating, stream-formatting machinery | Format into a caller-owned buffer or use the owning Ludus formatter |
| `printf`-family for diagnostics (`std::printf`, `fprintf` to stdout/stderr) | Same reason as iostream; unstructured | `LUDUS_LOG_*` |

`<cstdio>` (`std::fwrite`/`std::fopen`/`std::snprintf`) remains allowed inside
the logging sinks and the emergency path, where a direct, allocation-free,
exception-free write to a file handle or `stderr` is exactly what is wanted.
Do not use it for general engine diagnostics.

RenderCallbacks may use standard streams only in the two entry points that
preview programs call. `src/worker.cpp` duplicates standard output with
`dup`/`dup2` (`_dup`/`_dup2` on Windows), so project text cannot enter the frame
stream, then transfers frames with `read`/`write` (`_read`/`_write`). On POSIX it
also arms `alarm`, which ends a worker whose host has gone.
`src/replay.cpp` prints one JSON report with `std::fwrite`/`std::fflush`.
`tests/worker_test.py` checks both programs. The runtime library, sessions and
callbacks use neither.

Assertions have a sanctioned independent emergency path in FoundationBase.
They must not call normal Logging: the logger can itself be failing or holding
locks. This path uses bounded buffers and private native OS byte output, not
stdio or printf. `<atomic>` is private to the failure runtime; `<cstdlib>` is
allowed privately for `abort`/immediate exit. Neither enters the assertion
header. Ordinary diagnostics still use `LUDUS_LOG_*`. Logging shares Base's final
emergency byte writer; assertion formatting is a separate opt-in layer with a
closed argument set and an implementation-only parser.

### Explicitly permitted operations

- `<string_view>` and `<span>` are existing compatibility interfaces. Maintain
  them where required by an existing API; new view APIs should be Ludus-owned.
- FoundationContainers' `Array`, `StaticArray`, `FixedArray`, `RingBuffer`,
  `SortedMap` and `StaticBitSet` convert to `BorrowedView` and no longer
  include `<span>` or convert to `std::span`. The opt-in
  `span_compatibility.hpp` (`MakeSpan`, `MakeBorrowedView`) is the only container
  header that includes `<span>`; include it only where code calls an existing
  `std::span` API. It is a migration adapter, not a precedent for new span APIs.
  See [container views](../architecture/container-systems.md#borrowed-contiguous-views).
- FoundationBase owns the non-owning `BorrowedView` in
  `ludus/foundation/base/borrowed_view.hpp`. The FoundationContainers header
  remains an installed forwarding include. Byte-order codecs and
  `DecodeMaterialProgram` accept byte views. Callers with an existing
  `std::span` use `MakeBorrowedView` at the call boundary. This keeps the range
  and its size together without making FoundationBase depend on containers.
- GraphicsRhi's raster, fullscreen shader and uniform inputs use
  FoundationBase's `BorrowedView`. The former R1 `std::span` compatibility
  exception is retired. Private legacy adapters may still construct spans from
  explicit pointer/count pairs. Shader resource names retain `std::string_view`.
  See the [portable raster contract](../development/fullscreen-rendering.md#portable-raster-r1)
  for storage lifetime and migration details.
- `<charconv>` / `std::to_chars` — only in the assertion formatter `.cpp`.
  Fixed-buffer integer/float conversion avoids a custom numerical algorithm;
  no public-header cost, no locale or exceptions. Allocation probes and binary
  measurements are required for each supported standard-library/toolchain change.
  This does not grant signal-safety or a general formatting-library exemption.
- `<cmath>` and `<limits>` — allowed **only** inside FoundationMath
  implementation files (`modules/foundation/math/src/*.cpp`) and its tests, for
  standard numeric facilities: `std::sqrt`/`std::sin`/`std::cos`/`std::atan2`,
  `std::isfinite`/`std::isnan`, `std::copysign`/`std::nextafter`/`std::expm1`,
  `std::numeric_limits`, etc. (ADR 0010). These are header-only, free-standing
  math functions: they allocate nothing, throw nothing (Math builds with
  `-fno-exceptions` like the rest of the engine), and keep no global state. They
  must **not** appear in a public math header — only `.cpp` files include
  `<cmath>`/`<limits>`, so no heavy facility or substantial template is added to
  the installed API or the build-time budget. This is not a general STL
  exemption and grants nothing beyond standard numeric functions; it does not
  authorise `<random>` distributions (FoundationMath ships its own PCG32), and
  the checked numerical path still forbids fast math and FMA contraction (it is
  compiled with `-ffp-contract=off`).
- `<climits>` and `<limits>` are also allowed **only** in FoundationBase's
  private `src/types.cpp` representation-contract translation unit (ADR 0015).
  Compile-time byte width, integer range, and IEEE binary32/64 verification
  must not add these includes to `types.h` or `core.h`.
- `<atomic>`, `<mutex>`, `<shared_mutex>` — concurrency primitives; correctness
  first. Revisit only when a custom job/threading system exists.
- `<source_location>` — used by logging to capture call sites.
- `<chrono>`, `<ctime>` — only within existing logging/time implementations;
  new engine callers use the owning Ludus API. `std::this_thread::sleep_for`
  and `std::thread` are likewise not for new code or tests; see the
  FoundationThreading backend entry below.
- POSIX `<time.h>` `nanosleep(2)` and `<errno.h>` `errno`/`EINTR` — only in
  Platform's native pacing wait (`modules/platform/src/frame_pacing.cpp`) on
  macOS and Linux. This is the operating-system wait primitive behind
  `GetSystemPacingClock()`; clock reads remain FoundationTime `Now()`, and no
  other `<time.h>` operation (calendar, `clock_gettime`, `time`) is approved.
  Browser builds have no wait. See the
  [native frame pacing contract](../architecture/high-resolution-time.md#native-frame-pacing).
- Darwin `<sys/event.h>` `kqueue(2)`/`kevent64(2)` with one `EVFILT_TIMER`
  (`EV_ADD | EV_ONESHOT`, `NOTE_NSECONDS | NOTE_CRITICAL`, and `EV_DELETE` after
  an unsuccessful wait) and `<unistd.h>` `close(2)` for that queue — only in the
  same macOS pacing wait. Each waiting thread lazily opens one kqueue and closes
  it at thread exit. `NOTE_CRITICAL` removes the kernel's timer-coalescing leeway,
  which a measured trial showed delays windowed wakes by about 1 ms; the wait stays
  relative and is recomputed from FoundationTime `Now()`. No other kqueue filter,
  absolute or Mach-time timer, or file-descriptor operation is approved. See the
  [wake leeway trial](../development/high-resolution-time-evidence.md#wake-leeway-trial).
- POSIX `nanosleep(2)`/`EINTR`, `<sched.h>` `sched_yield(2)` and `pthread_self`,
  and Win32 `Sleep`, `SwitchToThread` and `GetCurrentThreadId` — only in
  FoundationThreading's native backends (`modules/foundation/threading/src/native_*.cpp`)
  behind `Thread`, `SleepFor`, `YieldThread` and `GetCallingThreadId` in
  `<ludus/foundation/threading/thread.hpp>`. Engine code, tools and
  repository-owned tests use that header with FoundationTime's `Seconds`,
  `Milliseconds` and `Microseconds` instead of `<thread>` and `<chrono>`: on
  libstdc++ both headers pull `<format>` into every including translation
  unit (ADR 0005). The serial browser backend has no threads; `Start` reports
  Unavailable, sleeping returns at once and the thread identity is constant.
- `<type_traits>`, `<utility>`, `<concepts>` — compile-time utilities, zero
  runtime cost.
- `<cstdint>`, `<cstddef>` — allowed **only** inside `types.h`, which aliases
  them into the Ludus names. Do not include them elsewhere.
- `<cstdlib>` (`std::free`) at the editor's private tree-sitter boundary releases
  the changed-range array that the pinned C API returns from its default
  allocator. Ludus storage stays under its owning allocator. The same C
  runtime owns the allocation and release in native and WebAssembly builds.
- `<new>` (`std::nothrow`), `<cstring>` — low-level, exception-free helpers.

The private RenderDoc adapter (`graphics_capture_renderdoc.cpp`) has a narrow
native tooling boundary. On Linux, `dlopen` with `RTLD_NOLOAD`, `dlsym` and
`dlclose` access the attached runtime. On Windows, `GetModuleHandleW` and
`GetProcAddress` borrow the attached runtime. Linux uses `realpath` and Windows
uses `GetFullPathNameW` with bounded caller storage to resolve the destination.
`mkdir`/`rmdir` on Linux and `CreateDirectoryW`/`RemoveDirectoryW` on Windows
exclusively reserve and clean up request-owned capture bundles. Windows uses
`MultiByteToWideChar` and `WideCharToMultiByte` at the UTF-8 RenderDoc and UTF-16
Win32 boundary. RenderDoc writes the native `.rdc` and FoundationFilesystem
verifies it. This permission is limited to the private adapter.

### Ludus-owned runtime facilities

The private macOS `crash_capture_macos.mm` and Linux World demo
`crash_reporting.cpp` adapters share one third-party
ABI exception: `std::string`, `std::map<std::string, std::string>`,
`std::vector<std::string>` and `std::vector<crashpad::CrashReportDatabase::Report>`
are constructed only to call Crashpad's handler/database APIs.
`std::unique_ptr<crashpad::CrashReportDatabase>` consumes the ownership returned
by `CrashReportDatabase::Initialize`; it is not an engine ownership API. These
objects exist only during healthy startup or explicit report-preference queries,
never in a Ludus fault handler.

The bundled handler's entry point, `crash_handler_main.cpp`, has the same scoped
exception. It builds the `crashpad::UserStreamDataSources` vector of
`std::unique_ptr<crashpad::UserStreamDataSource>` that `HandlerMain` requires.
It iterates the `std::vector` results of `ProcessSnapshot::Modules()` and
`ModuleSnapshot::AnnotationObjects()`, and returns the `std::unique_ptr` stream
type of `UserStreamDataSource::ProduceStreamData`. The handler runs in its own
process, after Crashpad has suspended the crashed process. Its own data uses
Ludus types: paths are `StaticString` and evidence buffers are `StaticArray`.

These files and upstream Crashpad remain private
to the native macOS Editor and opt-in World demo packages on
[macOS](../examples/world-demo.md#standalone-macos-package) and
[Linux](../development/diagnostics.md#linux-release-world-demo-crash-reporting).
They share the handler and use platform-specific adapters. No engine module, public header, installed SDK or
browser target inherits this permission. C++ exceptions stay disabled. Crashpad
uses Mach exception ports; these OS exceptions are unrelated to C++ exceptions.
See [crash reporting](../development/diagnostics.md#macos-editor-crash-reporting)
for platform evidence and limitations.

New containers, owning strings, smart pointers and algorithms must use Ludus
implementations. This includes `std::vector`, `std::array`, maps/sets, queues,
`std::string`, `std::unique_ptr`/`std::shared_ptr`, standard sorting/searching
algorithms, `<algorithm>`, `<ranges>` and `<numeric>`. Existing Ludus container
and pointer APIs take precedence; implement a missing operation in its owning
module rather than adding an STL-backed alias or wrapper. Specify allocation,
capacity, ownership, failure and iterator/view invalidation where applicable.
Use concepts and type traits to express constraints without adopting runtime
STL machinery.

New numeric text parsing must also be Ludus-owned. Do not substitute
`std::from_chars`, `std::sto*`, locale-sensitive CRT conversion, or a third-party
number-conversion library. Decimal conversion needs a documented grammar,
bounded input, complete-consumption rules, rounding and overflow/underflow
behavior, and output preservation on failure. Tests must cover malformed input,
numeric boundaries and rounding cases on supported native and browser
toolchains. The existing assertion formatter's `std::to_chars` exception above
remains restricted to that implementation; it does not authorize new parsers.

Necessary existing standard-library and CRT uses may be maintained within
their current implementation boundaries, including facilities absent from the
new-code allowlist. Examples include Logging's `std::thread`,
`std::condition_variable` and `std::hash`, Editor's `std::function`, and existing
containers, conversion and filesystem calls. Standard formatting machinery is
retired rather than grandfathered. This compatibility
permission does not authorize adding those facilities to new APIs or subsystems.
Their replacement belongs in focused, validated changes that preserve existing
contracts; existing use is not precedent for new code.

### Process

The Emscripten session-file adapter reuses FoundationFilesystem's descriptor
read operations (`openat`, `fcntl` duplication, `fstat`/`fstatat`, `pread`,
`close`) and Content's bounded create/check/rename implementation. On this
single-owner MEMFS path, Content uses `write`, `fsync`, `close`, `unlinkat`, and
`renameat` (declared by Emscripten's `<stdio.h>`); no stdio diagnostics or native
writer lock are used. This permission is confined to these existing private
file boundaries. It provides volatile session publication, not durable browser
storage. The browser Content probe exercises publication, conflicts, retained
readers, output preservation, empty files and child-symlink rejection.

- Before adding an include or standard-library call, check the exact operation
  against this allowlist and inspect the equivalent Ludus module.
- Allowed headers do not grant blanket permission for everything they expose.
  For example, `<utility>` does not authorize a runtime collection abstraction,
  and `<cstring>` does not authorize locale-sensitive number parsing.
- A missing Ludus facility is implementation work, not an automatic exception.
  Keep replacements focused and cover their meaningful failure/boundary cases.
- A new exception requires an explicit change to this ADR for review: name the
  exact facility and private boundary, explain why it is needed, and supply
  availability and behavior evidence for supported native and browser tools.
- Re-check new includes, `std::` calls and dependency additions before committing.
  Existing uses and successful compilation on one host are not portability proof.

## Consequences

New engine and sample code grows the Ludus runtime instead of extending its STL
dependency. Concepts, traits and explicitly approved low-level primitives remain
available. Existing runtime-library usage is retired through focused migrations.

These restrictions are contributor policy; no new automatic STL gate is added
by this documentation change. Compiler exception enforcement and existing
static-analysis checks remain in place.

### Native shader-worker implementation boundary

The optional native shader tooling uses Slang's own COM interfaces and private
`Slang::ComPtr` helper for Slang-owned compiler objects, blobs and snapshots.
This is a third-party resource-lifetime adapter, not permission for STL smart
owners or a Ludus container substitute. Ludus-owned state and buffers continue
to use `UniquePtr`, `Array`, `StaticArray`, bounded strings and explicit statuses.
No Slang headers enter the installed client API.

The Linux/macOS `ShaderCompilerClient` implementation and headless worker use
POSIX Unix-stream sockets, `connect`/`bind`/`listen`/`accept`, `send`/`recv`,
`read`/`write` for framed protocol bytes, `poll`, `fcntl`, `setsockopt`, `close`,
`chmod`, `unlink`, and `errno`/`EINTR`/`EAGAIN` handling. The executable uses
`sigaction`/`sigemptyset` to stop and clean up its endpoint. Native writes here
are machine-protocol/version output, not ordinary engine diagnostics. The client
is nonblocking, messages and buffers are bounded, and disconnected sockets
suppress SIGPIPE. Browser builds return Unavailable without native IPC or Slang.
Availability, interruption, malformed/disconnected peers and cancellation are
covered by the native protocol tests. See the
[native shader-worker contract](../development/render-graph-authoring.md#native-shader-worker-and-live-development-builds).

The macOS first-person player registers its supervisor's stop signal with
`sigaction` and `sigemptyset`. The signal handler only stores a stop flag in a
`volatile sig_atomic_t`. The application's owner thread releases input and
retires its renderer and device on exit.

### Platform hosted-window channel boundary

Platform's hosted window and its editor endpoint
(`modules/platform/src/hosted_socket.cpp`, `hosted_endpoint_session.cpp`,
`hosted_window_endpoint.cpp` and `window_hosted.cpp`) use POSIX Unix-stream
sockets on macOS and Linux: `socket`, `bind`, `listen`, `accept`, `connect`,
`send`/`recv`, `poll`, `fcntl`, `setsockopt` (`SO_NOSIGPIPE`), `close`, and
`errno`/`EINTR`/`EAGAIN` handling. Peer credentials are read with `getpeereid`
on macOS and `getsockopt(SO_PEERCRED)` on Linux and compared with `geteuid`.
The endpoint creates its session directory with `mkdtemp` (mode 0700), restricts
the socket with `chmod`, and removes both with `unlink` and `rmdir`. The game
side reads the channel address and the editor's capture directory
(`LUDUS_HOSTED_CAPTURE_DIRECTORY`) with `getenv`. Every operation is nonblocking or
bounded by an explicit timeout, messages and buffers have fixed capacities, and
writes never raise SIGPIPE. Browser and Windows builds compile none of these
calls; the endpoint reports Unavailable there. Socket-pair and listening-socket
tests cover each event, refusal and channel loss. See
[the hosted window](../architecture/editor-gui-systems.md#the-hosted-window).

The hosted surface (P5) adds the following calls, under the same rules.

- **File descriptors** (`hosted_socket.cpp`).
  - `sendmsg` and `recvmsg` carry them as `SCM_RIGHTS` control messages
    (`CMSG_*` macros, `MSG_CMSG_CLOEXEC` on Linux, `fcntl(FD_CLOEXEC)` on macOS).
  - A receive accepts at most twelve descriptors. A surplus or a truncated
    control message closes every descriptor that call received.
- **Peer pid.** `getsockopt` reads the socket peer's pid: `LOCAL_PEERPID` on
  macOS, `SO_PEERCRED` on Linux.
- **Mach rendezvous** (`hosted_mach.cpp`, macOS only).
  - `bootstrap_check_in` registers a per-session name, and `bootstrap_look_up`
    finds it.
  - `mach_msg` sends and receives with a zero timeout and the
    `MACH_RCV_TRAILER_AUDIT` trailer. `audit_token_to_pid` and
    `audit_token_to_euid` from libbsm authenticate the sender.
  - `mach_port_set_attributes` bounds the queue to sixteen messages.
  - `mach_port_mod_refs`, `mach_port_deallocate` and `mach_msg_destroy` release
    rights. That includes the copies a timed-out send pseudo-receives.
- **Image handles** (`hosted_surface.cpp`). `HostedImageHandle` releases what
  it owns with `mach_port_deallocate` or `close`.
- **IOSurfaces** (RHI `hosted_metal.mm` and `hosted_consumer_metal.mm`).
  - Creation uses `IOSurfaceCreate`, `IOSurfaceAlignProperty` and
    CoreFoundation property dictionaries.
  - Sharing uses `IOSurfaceCreateMachPort` and `IOSurfaceLookupFromMachPort`.
    `IOSurfaceGet*` validates the shared surface before import.
  - Global surfaces and `IOSurfaceLookup` by ID are never used.

Linux and macOS builds compile these calls; browser builds compile none of
them. See [the hosted surface channel](../architecture/editor-gui-systems.md#hosted-surface-channel).
