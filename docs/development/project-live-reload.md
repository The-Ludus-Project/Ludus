# Native gameplay live editing

Supported hosts are Linux x64 and macOS arm64/x64 with pinned Clang 23, and
Windows x64 with pinned MSVC. Use the matching Debug or Development SDK. CMake
resolves the module's actual artifact. Linux uses ELF, macOS uses thin Mach-O,
and Windows uses PE and detached PDBs. macOS requires the pinned compiler's
sibling `dsymutil`; automatic setup does not install a different LLVM toolchain.

The editor reads project metadata without loading game code or preparing a
build. It reports missing/stale CMake setup through the shared setup validator.
Install tools/SDKs and repair configuration explicitly before building. The
game's ordinary CMake project must expose selectable configure, build and test
presets. Machine-specific SDK paths belong in ignored local settings.

## Set up an external project

Use [the SDK workflow](project-sdk-workflow.md) to install a compatible SDK.
For an engine-development prefix, run:

```bash
ludus project engine ./MyGame --sdk /absolute/path/to/sdk --profile linux-clang-development
ludus project repair ./MyGame --tools /absolute/path/to/Ludus --sdk /absolute/path/to/sdk
ludus project check ./MyGame --tools /absolute/path/to/Ludus
```

The reference `examples/live-edit-game` is an external consumer. Its committed
lock is deliberately unresolved until a real SDK release is selected; it does
not contain a fabricated archive digest. A local override is explicit and does
not rewrite that lock. The example includes a real shipping smoke test.

The Editor's **Initialize / Repair / Update Setup** uses this same backend.
It preserves custom presets/settings, creates marked local presets, refreshes
stale caches and verifies an actual configure/build/test. Play builds select
the same owned CMake and presets. Repair/project creation are disabled while a
play session owns the workspace; stop and confirm cleanup first.

Use `ludus_add_game(NAME sample_game SOURCES src/game.cpp)` from the installed
SDK to build the gameplay MODULE, a Qt-free project host and a statically linked
shipping executable from one gameplay implementation. Add `ludus.play.json`:

```json
{
  "version": 1,
  "host_target": "sample_game_host",
  "module_target": "sample_game_module",
  "startup_document": "game.tuning.json",
  "watch_roots": ["src"]
}
```

Targets are resolved through CMake File API. The tooling never guesses a library
filename. The host creates its own Platform/Input/RHI session and native window;
the editor communicates with a separate bounded supervisor. Gameplay libraries
link only the small GameApi contract and receive explicit host services.

## macOS setup and symbols

Use `macos-clang-debug` or `macos-clang-development` in a version-2 project
and select the corresponding SDK through the shared project setup workflow.
The Editor enables Live Play, manual Build and Reload, and opt-in source
watching for those profiles. Release and browser profiles do not enable native
live play. Project loading remains read-only; initialize/repair explicitly.

Generation builds run the selected pinned compiler's `dsymutil --flat` for both
module and host before copying anything into the immutable store. The manifest
records both symbol files and their SHA-256 digests. A bounded static reader
requires each thin ARM64/x64 image to have exactly one nonzero `LC_UUID`, and
requires each detached `MH_DSYM` file's UUID, CPU and subtype to match its image,
with a nonempty `__DWARF,__debug_info` section. Universal images, missing,
truncated, mismatched or stale symbols reject before gameplay Query/Create.
A generation uses schema 3; existing schema-2 ELF generations remain readable.
The pinned host runs Query in a separately supervised process before publication
and activation. No native game code runs inside the editor.

Detached `.dwarf` files remain leased with active/candidate/previous generations.
For manual LLDB use `target symbols add /absolute/generation/game.dwarf` after
loading that module; integrated RAD/LLDB launch and automatic symbol refresh
remain separate tooling work. Darwin all-stop/SIGSTOP is detected through the
system process API, blocks reload and suspends heartbeat/query timeout budgets.
Continue the process before reloading. Per-thread non-stop debugging is outside
this acceptance profile. Release signing/notarization and hardened-runtime
library validation are outside this local development host.

## Windows DLLs and PDBs

The GameHost loader opens a generation with `LoadLibraryExW`. The module's
dependencies resolve from its own directory and the system directories, never from
the current directory or `PATH`, and a missing dependency fails the load without a
system dialog. Generation paths are UTF-8 and drive-absolute; relative,
drive-relative and UNC paths are refused. A gameplay DLL exports only the
`LudusGetGameApi` entry, which `LUDUS_GAME_API_EXPORT` marks `__declspec(dllexport)`
on Windows.

Windows locks a loaded DLL, so every generation must be a new file in its leased
directory, as on the other hosts. Closing the last reference unmaps the image and
releases the file. A reload that fails before commit leaves the previous
generation running with its state unchanged. The same holds when retirement is
uncertain: that generation stays pinned and gameplay stops until restart.

A generation's symbols are its detached PDB. `scripts/python/play_windows.py` reads
the DLL's single CodeView `RSDS` record and compares its GUID and age with the PDB's
info stream GUID and DBI stream age. By default the PDB is the `.pdb` beside the
DLL. A missing, foreign or stale PDB is rejected. The reader is bounded and never
loads the image.

A supervisor controls a Windows host over a connected loopback stream socket. That
is what Python's `socket.socketpair()` returns on Windows. Pass one end's handle as
`--control-fd`, and let the host inherit exactly that handle, for example through
`subprocess.STARTUPINFO(lpAttributeList={"handle_list": [...]})`. The host starts
Winsock, puts the socket in nonblocking mode and never closes it. The framing and
commands are the same as on Linux and macOS. Closing the supervisor's end, including
a reset, ends the session.

The Windows editor validates the host's and module's PDBs before publication.
When the host uses the Agility SDK, each generation carries the loader files
beside the executable in its `D3D12` directory. The supervisor inherits only
the required handles into a kill-on-close job. It confirms that the job is empty
before releasing its lease, and an inherited guard prevents collection while a
host still owns the generation.
Standalone runs (`--module`), in-process sessions and a supervisor that speaks the
protocol directly load, reload and retire DLLs. In the MSVC Ninja lane,
`ludus_game_host_loader_tests`, `ludus_game_host_reload_tests`,
`ludus_game_host_session_tests`, `ludus_game_host_windows_supervisor` and
`ludus_game_host_windows_symbols` cover:

- the single export
- path rules
- unmapping and file release
- failure injection at each reload stage
- work-lease draining
- uncertain retirement
- 150 distinct generations with bounded loaded modules and working set
- the session protocol over a loopback pair: startup, pause, step, reload,
  properties, duplicate and stale commands, and Stop
- a real host process over an inherited socket: Hello, Load, Status, a committed
  and a rejected reload, and Stop; a closed supervisor end that stops the host;
  and a killed host that ends the supervisor's stream
- matching and swapped PDBs

## Play and change code

Open the saved project, then choose **Live Play** on the toolbar (**Play →
Build and Start Live Play**). The build publishes
a new immutable generation containing the module, matching host, debug information (embedded ELF DWARF or
detached Mach-O DWARF) and verified manifest. It validates SDK identity, symbols, hashes
and declared source inputs before launching code.

**Build and Reload Code** builds while the current generation continues playing.
**Automatically Reload Source Changes** is opt-in. It debounces notifications
for 450 ms and retains one newest pending rebuild while a build is active. Stop
disables the watcher. Watch notifications are hints; publication and activation
still validate source inventories/digests. Watch roots must stay in the project;
the editor supports at most 4096 watched paths. The publisher separately bounds
declared inputs to 16384 files/64 MiB. Generated/external inputs are not a
hermetic dependency graph; declare the inputs the game actually consumes.

The host replaces code between frames through Validate, Quiesce, Snapshot,
Stage, Commit and Retire. An ordinary pre-commit error preserves the old instance
and its checkpoint. Explicit tagged checkpoint schemas define migrations;
unsupported changes require a restart. Paused state survives successful reload.
When writing a checkpoint, set `BodyDigest` with
`ComputeCheckpointDigest(ByteView)` from `ludus/runtime/game_api/checkpoint.h`.
Pass the exact serialized body bytes. The host verifies the 64-bit FNV-1a digest
before handing the body to the candidate module.

Modules must cooperate with retirement. Create/staging cannot start deferred
work. Acquire a work lease before publishing a code reference, join workers in
Quiesce, and release leases after the work has completed. Worker release alone
does not prove it has returned out of module code. Only the appended work-lease
services are thread-safe; check the service table's StructSize before reading
them. Failed quiescence or live references retain code, instance and service
storage until process exit; the host reports CleanupUnknown/RestartRequired.

## Edit values and configuration

The inspector receives copied typed values and descriptors. Edits carry the
module/schema generation and expected object revision. Rejected batches do not
partially mutate state. **Undo/Redo Session Edit** uses conditional revisions;
refresh after a conflict. Ordinary session edits do not write files.

**Apply to Tuning Document** explicitly copies a persistable value into the
independent tuning draft. Save, document Undo/Redo and Discard are explicit.
**Discard Tuning Draft** returns to the saved values as one document edit, so
**Undo Tuning Document Edit** restores the draft while the game is open. After the
game has stopped, Discard also closes the Play session and its document history.
Atomic saves detect disk conflicts. Stop preserves an unsaved tuning draft and
does not silently persist simulation state. A saved document is validated and
encoded into a bounded versioned payload for the next Create.

**Reload Frame-clear Configuration** accepts a project-relative JSON file:

```json
{ "version": 1, "kind": "frame_clear", "rgba": [0.1, 0.65, 0.25, 1.0] }
```

Tooling validates/imports it into an immutable 24-byte cooked artifact, with
distinct source and cooked digests. The host validates its format/digest/ranges
and swaps a copied configuration between frames through the public RHI
SetFrameTarget path. GPU commands retain no pointer into that CPU configuration;
there is no old GPU resource to destroy. Invalid imports preserve the previous
configuration. Texture/model/audio/shader importers are unsupported until their
public resource APIs exist. The ABI's reserved Uniform channels currently do not
render a shader effect.

## Hosted Update timing

At ordinary speed, native hosted Play and the static shipping player share one
loop that calls `Update` once per running iteration.
It passes `DeltaSeconds = 1/60` on advancing and paused render callbacks.
`ElapsedSeconds` is the simulation time at the start of the callback. It advances
by that fixed delta after each successful update with `Paused == 0`.
`FrameIndex` starts at zero and counts completed updates, including paused
render callbacks. A slow frame still advances one tick. A minimized or
occluded game window keeps ticking at the host's 10 Hz target. The host
resets pacing when visibility changes and runs no catch-up ticks on restore.

Editor Pause invokes render updates with `Paused == 1`. Step issues one
advancing update with `Paused == 0`, then the regular paused render update
can follow in the same iteration. The session stays paused. Step reads the
held snapshot already sampled for that iteration. A reset requested while
processing control commands takes effect at the next input sample. The Live
Play Session toolbar's **Fast-forward (4×)** batches up to four fixed updates per
running iteration and presents the last update's render result once. The
speed selection lasts for the Play session, including code reload.

A module with the `ScriptDebug` capability can return `ScriptPaused` to
suspend a partial tick. The loop retains the last successful render, keeps
pumping platform events, and suspends calls to `Update`. Editor Play can resume
via the debugger. The standalone shipping player retains the pause until
window close or its frame limit. A fatal update ends the run and retires the
instance.

A Step can stop at a script breakpoint while Editor Pause holds the session.
Its reply is then `Busy` instead of `Ok`, and `Status` reports `script_paused`.
`ScriptDebug` requests work until the script resumes. Other generation-scoped
commands except `AuthorizeDebugger` stay `Busy`, and Stop still ends the session.
When the debugger resumes the script, the host issues the advancing update that
the interrupted Step still owes. The tick counts once and the session stays
paused for the next Step or Resume. A suspended render-only update is finished
the same way without counting a tick. Without a suspended script, a paused session
rejects `ScriptDebug` as `InvalidRequest`.

A tick can also stop at a breakpoint while Play is running. If Pause or Reload
arrives with the debugger's continue, before the next loop update, the host first
issues the advancing update that counts the finished tick. It then quiesces the
module. If that update stops at another breakpoint, the command replies `Busy`
and Play stays running with the script suspended.

Browser samples share the 1/60-second frame input and completed-update
accounting. Visible, running animation callbacks each advance one tick.
The page schedules presentation and freezes updates while hidden or while
its Pause button is active. A resumed page starts from the same simulation
time. A supported script pause retains the previous clear color until
restart. These samples use page input and graphics lifecycle, with no native
control protocol.

`FrameInput` carries the current held action mask. The Platform input reset
suppresses keys held through a focus reset until they are released. See the
[hosted timing decision and trace](../architecture/frame-update.md#hosted-gamehost-time-model).

### Game API frame-loop fixture

The [game frame fixture](../../tests/sdk_consumer/game_frame/game.cpp) checks the
named ABI inputs at the real `Update` entry. It uses three successful callbacks
followed by either a script pause or a fatal result. The paused callback writes
a deliberately invalid clear color. The native presenter continues accepting the
retained frame and Chromium shows RGBA `32,128,191,255`. The native supervisor
also checks that frame and tick counts stay at three during the pause. The fatal
control stops and calls `Destroy` once. The native loader test rejects a truncated
table header before admission.

At baseline `2d8c07b7a`, the Editor Play supervisor retained the suspended
callback until Stop, and the static player returned `Internal`. After both
use `HostSession::RunLoop`, the static player retains the pause to its explicit
frame limit and exits successfully. A fatal callback still fails both runs,
with a single destruction in each case.

| Player | Target and compiler | Pointer bytes | `GameApiTable` bytes and Update offset | `FrameInput` bytes and ElapsedSeconds / HeldActions offsets | `RenderParams` bytes |
| --- | --- | ---: | --- | --- | ---: |
| Hosted Editor Play supervisor | Linux x86-64, Clang 23.1.4 | 8 | 176, 40 | 40, 16 / 32 | 32 |
| Native static player | Linux x86-64, Clang 23.1.4 | 8 | 176, 40 | 40, 16 / 32 | 32 |
| Browser sample player | Wasm32, Emscripten 4.0.23 / Clang 22.0.0 | 4 | 96, 28 | 40, 16 / 32 | 32 |

In a configured native build with tests enabled, build
`game_frame_fixture_host`, `game_frame_fixture_module`, and
`game_frame_fixture_shipping`, then run
`ctest --test-dir <build> -R '^ludus_game_frame_players$' -V`.
The [fixture CMake project](../../tests/sdk_consumer/game_frame/CMakeLists.txt)
also supports an installed SDK. Configure it with `CMAKE_BUILD_TYPE=Release`
and `CMAKE_PREFIX_PATH=<sdk>` to test the optimized native player.

In a browser build with probes enabled, build `game_frame_player`. Install the
pinned browser harness with `npm ci --prefix tools/web-browser-tests` and
`npm exec --prefix tools/web-browser-tests -- playwright install chromium`.
Then run
`node tests/sdk_consumer/game_frame/browser.mjs <build>/tests/sdk_consumer/game_frame`.
This fixture records browser canvas output using Chromium with SwiftShader.

## Recover and debug

Stop cancels build/query work and supervises owned descendants. A native crash
or hang affects the game process while documents remain in the editor. A hang
produces a diagnostic and awaits explicit Stop. A debugger-stopped process is
not killed for a missing heartbeat.

Refresh Session Details and Copy Job Details record session/generation, actual
native host PID, SDK identity, presentation counts, outstanding allocations/work,
exact host argv/cwd, phases and outcomes
without uploading data. Duplicate mutation requests reconcile retained outcomes;
old session/schema requests reject. Busy requires draining/acknowledging or
retrying from refreshed state. CleanupUnknown requires an explicit host restart.

The Timing panel, a tab beside Live Inspector, shows the host's own frame timing
while it is visible: its 60 Hz pacing target, the last 120 frame intervals and
wake lateness, pacing outcomes and accepted/discarded frame time. The values are
intervals and counts computed by the host; the editor does not compare its clock
with the game's. A committed reload drops the frame baseline, so its stall is
counted as a baseline rather than as a long frame; a rejected reload resumes the
old schedule and its stall appears as one long, rescheduled frame. See
[runtime timing telemetry](../architecture/high-resolution-time.md#runtime-timing-telemetry).

Debug symbols stay with leased generations. Separate GDB launch and attach
acceptance cases verify A/B source breakpoints and stepping in one inferior,
with A retained while its frame is stopped. The supervisor observes traced
stopped threads and rejects reload before or after candidate Query; Continue in
the debugger before requesting reload again. The editor disables live mutations
and reload while the stop is observed. Explicit Stop can still force process
cleanup. The attach harness respects Linux ptrace policy without changing
system settings. Editor-integrated debugger launch/attach, RAD and other OS
loaders require additional acceptance; use the existing executable/debugger
workflow or a manual restart where symbol refresh is limited. See the
[evidence ledger](project-live-reload-evidence.md) for actual verified scope.

## Consulted macOS references

Thanks to **Apple**, [XNU Mach-O loader declarations](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h),
for the UUID, image and section layouts used by the bounded independent reader.
Thanks to **LLVM**, [dsymutil command guide](https://llvm.org/docs/CommandGuide/dsymutil.html),
for the flat detached DWARF workflow. No implementation code is copied.
