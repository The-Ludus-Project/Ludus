# S6: Behavior safety and platform qualification

**S6 is in progress.** This slice implements shared target admission, a production
provider safety suite, and recorded native/Node/Chromium evidence. It does not
complete the six-platform milestone. Windows x86_64 builds with MSVC and runs the
provider suite in CI. iOS and Android arm64 ship the provider in their SDKs. The
suite, a relocated-SDK consumer with the debugger, the extracted player, and
sanitized runs have passed on a physical iPad and a physical Android phone
([recorded below](#mobile-device-qualification)). Physical browsers cover WebKit,
Chromium and Gecko. Windows arm64 needs an engine backend and arm64 Windows
hardware, and physical Windows x86_64 and Linux hardware runs are pending.
[S4](behavior-s4.md) defines the installed contract/cooker, and [S5](behavior-s5.md)
defines the Editor and GameHost workflow. S7 remains representative project,
performance, designer and release acceptance.

## Admission and evidence

`config/behavior_profiles.json` is the shared interpreter admission policy. The
producer and installed `LudusConfig.cmake` evaluate the same helper before engine
or SDK dependencies are loaded. Installed consumers must match the producer's
system and architecture. The exported target also asserts the compiler's actual
architecture in the public header. `LUDUS_SKIP_TOOLCHAIN_CHECK` cannot bypass this
Behavior gate. Qualification admission permits a build; it does not establish
that it has run on a device.

| Target | Admission | Required execution evidence |
| --- | --- | --- |
| Linux x86_64 / arm64, Clang 23 | Qualification builds | Native production-provider suite, ASan/UBSan, relocated SDK and extracted player; CI currently exercises x86_64 |
| macOS x86_64 / arm64, upstream Clang 23 | Qualification builds, one architecture per SDK | Native production-provider suite, ASan/UBSan, relocated SDK and extracted Mach-O player; macOS CI records its actual CPU |
| Web wasm32, pinned Emscripten 7.0.5 (LLVM 24), or its rollback 4.0.23 (LLVM 22) | Qualification builds | Development/Release Node and headless Chromium execution of the same hashed Wasm; physical Safari 26.6 (WebKit) and Edge 159 (Chromium) on an Apple M5 Mac, Safari 27.2 on an iPad Pro (M4), and Chrome 159, Samsung Internet 31 and Firefox 162 (Gecko) on a Galaxy Z Flip5, [recorded below](#recorded-physical-browser-runs) with Emscripten 4.0.23; iPhone not run |
| Windows x86_64, MSVC 19.44 (toolset 14.44) | Qualification builds | MSVC Ninja lane: production-provider suite, allocation sweeps, allocator contract, acceptance consumer and paired cooker on the Windows host. Installed SDK/player, debugger acceptance and physical hardware pending; MSVC has no ASan/UBSan profile here |
| Windows arm64 | Rejected: engine backend pending | Native engine profile, SDK/player and device execution pending |
| Android arm64 (API 29+), upstream Clang 23 over NDK r29 | Qualification builds | Production-provider suite, allocation sweeps, allocator contract, HWASan/UBSan, relocated SDK consumer with the debugger and extracted player on a [physical device](#mobile-device-qualification) |
| iOS arm64 (17.0+), upstream Clang 23 over the Xcode SDK | Qualification builds | The same suite, ASan/UBSan, relocated SDK consumer with the debugger and extracted player in signed apps on a [physical iPad](#mobile-device-qualification), and on the Simulator |

A profile names a Clang major (`compiler_major`) or another compiler's ID and version
prefix (`compiler` and `compiler_version`); Windows x86_64 accepts only MSVC 19.44,
the D0 toolset. The Web profile lists two majors, for the pinned Emscripten and the
release its [previous lock values](../decisions/0009-browser-webgpu-toolchain.md#rollback)
restore. Other systems, compilers, compiler majors, architectures, 32-bit native targets,
wasm64, and macOS universal SDKs are rejected. The pinned Web SDK remains separate
from reference Clang 23. A policy update requires both implementation review and
new execution evidence; adding a name to this table is insufficient.

### Windows admission coverage

`ludus_behavior_profiles` models the Windows gate inputs as target architecture
(x86_64, arm64), compiler/toolset (MSVC 19.44, another MSVC toolset, Clang 23) and
pointer width (64, 32 bits). Kacker, Kuhn, Lei and Simos measure a suite against a
modeled input space ([*Measuring the Adequacy of a Test Suite With Respect to a
Modeled Test Space*](https://pure.fh-salzburg.ac.at/en/publications/measuring-the-adequacy-of-a-test-suite-with-respect-to-a-modeled-/),
IEEE Software 39(5), pp. 62–67). Kuhn, Wallace and Gallo found that small
combinations of conditions explained many failures in the systems they studied
([TSE 2004](https://csrc.nist.gov/pubs/journal/2004/06/software-fault-interactions-and-implications-for-s/final)).
The test applies pair coverage as an audit of this one small policy, beside explicit
outcome checks.

The earlier tests covered x86_64 with MSVC 19.44 (admitted), Clang 23 and MSVC 19.43,
and arm64 with Clang 23, all at 64 bits. Six feasible pairs were uncovered: arm64
with either MSVC toolset, and each toolset and x86_64 at 32 bits. Arm64 with 32-bit
pointers has no meaningful CMake representation: an ARM32 build reports processor
ARM, and no Windows ABI pairs the arm64 ISA with 32-bit pointers. Win32 generators
on an AMD64 host do report AMD64 with 4-byte pointers.

| Architecture | Toolset | Pointer bits | Expected outcome and diagnostic |
| --- | --- | --- | --- |
| x86_64 | MSVC 19.44 | 64 | Admitted as `Windows-x86_64` |
| x86_64 | Clang 23, MSVC 19.43 | 64 | Rejected: requires the declared MSVC 19.44 interpreter profile |
| arm64 | Clang 23, MSVC 19.44, MSVC 19.43 | 64 | Rejected: requires an engine backend and device qualification |
| x86_64 | MSVC 19.44, MSVC 19.43, Clang 23 | 32 | Rejected: native profiles require 64-bit pointers |

Each row runs every CMake spelling of its values (`AMD64`/`x86_64`, `ARM64`/`aarch64`,
full and short MSVC versions, and `19.440.0` for the version-prefix boundary). Each
rejection asserts the diagnostic of the rule that rejects it, so a rejection for
another reason fails the row. A further test fails when the policy admits another
Windows profile; revise the expected matrix with that admission. These are policy
results only. Installed-consumer and physical execution evidence stay separate.

## Execute the safety suite

Use a prepared pinned toolchain and opt-in paired Luau tools:

```bash
./scripts/script-provider bootstrap
./scripts/script-provider run --preset linux-clang-development
./scripts/script-provider check --preset linux-clang-development
./scripts/script-provider run --preset linux-clang-asan-ubsan
./scripts/script-provider run --preset web-emscripten-development
./scripts/script-provider run --preset web-emscripten-release
node tools/script-provider/browser.mjs out/build/web-emscripten-release/tools/script-provider
```

Browser execution requires the existing pinned Playwright installation under
`tools/web-browser-tests`; it does not download tools implicitly. macOS CI uses
`macos-clang-development` and `macos-clang-asan-ubsan`, with init's upstream Clang
shims and paired macOS SDK/libc++ headers. Host compiler/analyzer executables remain
separate processes that can use upstream exceptions; they never enter the player
link closure. Explicit bootstrap refreshes their CMake cache when paths change.

CTest's `ludus_behavior_safety` executes the public `LuauProvider`, not a mock or
private test bridge. The sixteen named scenarios cover:

- Exact frozen global inventory; read-only configuration, events and engine API.
- Fractional, NaN, infinite, negative, overflow and contract-range integers;
  forged entity values; boolean conversion; every entity identity dimension.
- Interrupt and stack-fault retirement, expired retained state facades, and a
  shared safepoint budget across debugger resumes.
- Bounded package-metadata truncation with active-package retention.
- Native service resource completion and recursive provider-call rejection.
- Every allocation point observed in representative load/invoke and debugger
  runs, and every candidate-load point while an active provider exists.
- Two live providers loaded from the same cooked package, interleaving one input
  trace with distinct initial state, budgets and service contexts.
- Both sides of one generated binding, `RequestDoorOpen`, checked against
  independently pinned contract values.
- One selected allocation denial during an invocation, with recovery by fresh load.

### Provider isolation

Grzegorz Czajkowski's [*Application Isolation in the Java Virtual
Machine*](https://doi.org/10.1145/353171.353195) (OOPSLA 2000) separates shared
immutable code from application-local mutable state. The
`two-providers-same-package-isolation` case uses that distinction as its oracle for
separate provider instances. Providers A and B and a B-only control load the same
`encounter.luau` package bytes. A starts at 45 interactions, with a 4 MiB heap and
1,024 safepoints. B and the control start at 0, with 8 MiB and 100,000 safepoints.
Each has its own instance identity and liveness service counter. The six-tick trace
sends event amounts 1, 2, 3, 1, 2, 3 to A and B in turn.

At tick 3, A reaches 51 interactions. The fixture stages its commands, then runs 4,096
loop iterations, and A stops with `Interrupted`. Its caller-held outcome remains the
tick-2 result: none of the staged effects publish. A closes, and its live bytes are
zero before and after `Close`. After every tick, B's state, commands, live bytes and
service calls match the control's, and B's calls never change A's counter. B keeps
completing after A closes. Every provider's live bytes return to zero at close.
`S6 ISOLATION` lines record each provider's status, published command count, live
bytes and service calls.

### Generated binding

Furr and Foster, [*Checking Type Safety of Foreign Function
Calls*](https://www.cs.tufts.edu/comp/150FP/archive/jeff-foster/safe-foreign-pldi.pdf)
(PLDI ’05, pp. 62–72, §§1–2), check consistency across the language boundary
because one source-language type system cannot establish the foreign-call contract.
The generated declaration and the Luau trampoline share one generator. The suite
therefore pins operation 200, `RequestDoorOpen`, from
`tools/script-provider/fixtures/contract.json` in its own constants. The pins are
phase 3, capability 1, and arguments `EntityRef` and `uint32` in [1, 10].

- **Before activation** (`generated-binding-declaration-matches-contract`): the
  generated `SCHEMA` operation matches the pins, and `Load` admits the cooked
  package. Strict `luau-analyze` already accepted the calls during the cook,
  including the negatives written with `:: any`.
- **At execution** (`generated-binding-execution-boundary`): `numeric.luau` with
  amount 10 stages Signal, then `RequestDoorOpen(Target, 1)`. Command 2 carries the
  exact entity and power. Amount 7 passes a table as the entity. The trampoline
  rejects it with `ScriptFault` and the "opaque EntityRef required" message. The
  liveness service is asked no more often than in the valid call, so admission never
  ran. Amount 9 passes power 11. Admission checks the entity, then rejects the power
  with `InvalidValue`, and the script's assertion faults. Neither negative
  publishes an effect.

`S6 BINDING` lines record each stage. The suite runs on every admitted native and
Wasm profile, and Node and Chromium execute the same hashed Wasm artifact.

A separate private allocator contract test forces shrink/equal-size/capacity reuse
under persistent failure, checks copied growth, exact physical freeing, header
charges and overflow rejection. Its private header is not installed.

The acceptance-only executable replaces FoundationMemory's fallible aligned
allocation boundary. Each sweep rejects the selected allocation and every later
allocation, then checks the explicit status, unchanged caller state/effects,
VM retirement or active-package retention, and successful closure. Counting and
injection are enabled only around serial provider operations. There are no public
SDK injection hooks. Provider metadata/native allocations outside this boundary
are not covered by these VM sweeps; this is not an exhaustive heap fault campaign.

`verify_safety.py` requires all scenarios, actual compiled target identity,
nonzero sweep counts, a successful exit, and exception-free compile commands for
Behavior, Scripting, Luau VM and Common. It writes `safety-evidence.json` beside the
executable (beside the `.app` bundle on iOS, outside its signature) with input/artifact/compile-command hashes and measured counts. Missing,
duplicated, unknown or contradictory evidence fails the gate. Counts are observed
per artifact rather than promised across compiler versions.

The browser runner verifies that downloaded JS/Wasm hashes match Node's evidence,
executes the same scenarios and counts in Chromium, and writes
`out/browser-qa/results/behavior-s6.json` with browser version and logs. CI publishes
native, sanitized and Wasm evidence. Synthetic CMake policy tests prove rejection
logic; they are never recorded as physical-device execution.

### Qualify a physical browser

Garousi, Felderer and Hacaloglu, [*What We Know about Software Test Maturity and
Test Process Improvement*](https://pureadmin.qub.ac.uk/ws/files/178889215/IEEE_SW_paper.pdf)
(IEEE Software 35(1)), use evidence from the current test process to find
improvements. Gelperin and Hetzel, [*The Growth of Software
Testing*](https://doi.org/10.1145/62959.62965) (1988), distinguish testing that finds
failures from testing that assesses evidence. A new browser profile must therefore
show that it observes a provider failure as well as the success cases.

The `selected-invoke-allocation-denial-recovers` case is that controlled failure.
It counts the allocations of one `allocation.luau` invocation and selects the middle
point. It then publishes a successful result and denies that allocation during the
next invocation. The run expects `AllocationFailure` with the published outcome
unchanged, then a fresh `Load` and a successful invocation. The `S6 INJECTION` line
records the point and each status.

Download the `behavior-s6-wasm` artifact of the CI run to qualify, and the
`browser-software-gpu-evidence` artifact holding its Chromium result. Run the
physical browser on the same network:

```bash
python3 tools/script-provider/physical_browser.py out/behavior-s6-wasm \
  --address <this host's LAN address> --launch ios-safari --device-id <devicectl id> \
  --browser "Safari <version>" --os "iPadOS <version> (<build>)" --device "<model>" \
  --sdk-artifact <CI run URL> --chromium-result out/browser-qa/results/behavior-s6.json \
  --output out/browser-qa/results/behavior-s6-<profile>.json
```

`--launch macos --application <name>` opens a browser on this Mac (Safari by
default), and `--launch none` prints the URL to open by hand. `--launch android
--device-id <adb serial> --address 127.0.0.1` forwards the port over USB with
`adb reverse` and opens the URL in `--application <package>` (Chrome by default). The server listens on
IPv4 and IPv6. A wired iOS device reaches this host over its CoreDevice tunnel even
when the Wi-Fi isolates clients. Pass this host's address on the `utun` interface
that shares the device's `tunnelIPAddress` prefix (from `xcrun devicectl list devices
--json-output`). The tool refuses changed JS/Wasm digests and a Chromium result for
another artifact. The page posts its exit status, user agent and log lines back.
The tool applies the native/Node inspection. Allocation counts and every isolation,
binding and injection outcome must equal the Node record of the same artifact. The
record names the browser, OS, device, CI artifact, scenario and result. A browser
that cannot reach the host, or a report missing the selected denial, fails.

### Recorded physical browser runs

All runs executed a local `web-emscripten-release` build of commit 7dc7bb655,
`ludus_behavior_safety.js` SHA-256 `34ae254b…0b7294` and `.wasm` SHA-256
`4de1d7a3…f9bbbf`, recorded on 2026-12-15. Node ran the same artifact first and
recorded 51 invoke, 38 debug and 35 replacement allocation points. Each browser
passed all sixteen cases with the same counts. Every isolation, binding and injection
outcome matched the Node record. In every browser the selected denial ran at point
8 of 16: `AllocationFailure` with the published outcome unchanged, then a
`Completed` fresh load.

| Browser | Engine | OS | Device | Result |
| --- | --- | --- | --- | --- |
| Safari 26.6 | WebKit | macOS 26.6 (25G72) | Mac17,3, Apple M5 | Passed |
| Microsoft Edge 159.0.4402.55 | Chromium | macOS 26.6 (25G72) | Mac17,3, Apple M5 | Passed |
| Safari 27.2 | WebKit | iPadOS 27.2.1 (24B156) | iPad Pro 11-inch (M4), iPad16,3 | Passed |
| Chrome 159.0.8154.58 | Chromium 159 | Android 17 (CP2A.260605.016) | Galaxy Z Flip5 SM-F731N, Snapdragon 8 Gen 2 | Passed |
| Samsung Internet 31.0.0.81 | Chromium 148 | Android 17 (CP2A.260605.016) | Galaxy Z Flip5 SM-F731N, Snapdragon 8 Gen 2 | Passed |
| Firefox 162.0.1 | Gecko 162 | Android 17 (CP2A.260605.016) | Galaxy Z Flip5 SM-F731N, Snapdragon 8 Gen 2 | Passed |

The iPad was wired to the host and loaded the page over its CoreDevice tunnel. Its
Safari sends the default desktop-class user agent (`Version/27.2`). The phone was
wired to the host and loaded the page through `adb reverse`. Chrome and Samsung
Internet report Chrome's reduced `Android 10; K` user agent; Firefox reports
`Android 17` and `Gecko/162.0`. Firefox was not installed on the Mac.

## Mobile device qualification

The same provider suite runs on iOS and Android through the mobile test runner.
CTest passes each test executable to `scripts/mobile-device-runner`, which runs it
on the device that `LUDUS_MOBILE_DEVICE` selects and returns its exit status. The
evidence records the actual execution as `ios-device`, `ios-simulator`,
`android-device` or `android-emulator`.

```bash
LUDUS_MOBILE_DEVICE=<adb serial> scripts/script-provider run --preset android-clang-development
LUDUS_MOBILE_DEVICE=<simulator UDID> scripts/script-provider run --preset ios-simulator-clang-development
LUDUS_MOBILE_DEVICE=<devicectl id> LUDUS_IOS_SIGNING_PROFILE=<path to .mobileprovision> \
  scripts/script-provider run --preset ios-clang-development
```

An Android run needs `ANDROID_HOME` with the NDK and Platform-Tools from
`./init.sh --cli --android-only`. An iOS device run signs a copy of each test app
with the development profile and installs it under that profile's bundle
identifier, replacing any app already installed with it. Keep the profile, signing
identity and device identifiers out of the repository.

The sanitized presets `android-clang-hwasan-ubsan`, `ios-clang-asan-ubsan` and
`ios-simulator-clang-asan-ubsan` run the same command. They link the NDK's or
Xcode's sanitizer runtime with the pinned Clang; see
[mobile sanitizer runtimes](../development/building.md#mobile-sanitizer-runtimes).

### Run the installed mobile SDK

A mobile SDK configured with `-DLUDUS_BUILD_BEHAVIOR=ON` installs the provider
archives, the paired host cooker tools and the profile, as a desktop SDK does.
`verify_mobile_consumer.py` then:

1. Copies the SDK and the independent consumer project to a new directory.
2. Cooks the consumer's own package with the SDK's host tools, builds it for the
   device and runs it there. The consumer loads, invokes and steps the debugger.
3. Installs only the `GameRelease` component. On iOS that is the app bundle.
4. Checks that the player links only system libraries, archives it, extracts it,
   and runs the extraction on the device.
5. Checks that a failed cook keeps the published package.

```bash
cmake --preset android-clang-development -DLUDUS_BUILD_BEHAVIOR=ON
cmake --build --preset android-clang-development
cmake --install out/build/android-clang-development
LUDUS_MOBILE_DEVICE=<adb serial> python3 tools/script-provider/verify_mobile_consumer.py android-clang-development
```

Use `ios-clang-development` with `LUDUS_IOS_SIGNING_PROFILE` for an iPad or
iPhone, or `ios-simulator-clang-development` for the Simulator.

### Recorded mobile runs

Each run passed `ludus_behavior_cook`, `_acceptance`, `_safety`, `_profiles`,
`_evidence` and `_allocator_contract` from this branch on 2026-12-16. Every
mobile run counted 56 invoke, 40 debug and 36 replacement allocation points, as the
macOS arm64 run on the host did. The selected denial ran at point 10 of 20.
Isolation and binding outcomes matched the native lines. The evidence lists 44
production translation units compiled without exceptions.

| Execution | OS | Device |
| --- | --- | --- |
| `ios-device` | iPadOS 27.2.1 (24B156) | iPad Pro 11-inch (M4), iPad16,3 |
| `ios-simulator` | iOS 27.2 Simulator | iPhone 17 on Mac17,3 (Apple M5) |
| `android-device` | Android 17 (CP2A.260605.016) | Galaxy Z Flip5 SM-F731N, Snapdragon 8 Gen 2, arm64-v8a |
| `native-process` | macOS 26.6 (25G72) | Mac17,3 (Apple M5), the desktop arm64 reference |

The same devices passed the sanitized presets and the installed SDK check:

| Check | iPad Pro (M4), iPadOS 27.2.1 | iOS 27.2 Simulator | Galaxy Z Flip5, Android 17 |
| --- | --- | --- | --- |
| Provider suite under sanitizers | ASan + UBSan, 6 of 6 | ASan + UBSan, 6 of 6 | HWASan + UBSan, 6 of 6 |
| Relocated SDK consumer, debugger and extracted player | Passed | Passed | Passed |

Sanitized runs counted the same allocation points and selected denial. The first
iPad consumer launch after the cable was attached exited before `devicectl` could
attach (`CoreDeviceError 10004`); an immediate rerun passed and is the record.

### Mobile ABI and allocator review

Both targets compile the interpreter with the pinned upstream Clang 23 (option A of
the [mobile plan](../development/mobile-support-plan.md)), without C++ exceptions,
and with `LUA_USE_LONGJMP`. The profile rejects AppleClang and the NDK's Clang.

| Boundary | iOS arm64 | Android arm64 |
| --- | --- | --- |
| Nonlocal jump | libSystem `setjmp`/`longjmp` on Apple arm64; no unwinding, so no destructors run in the jump region | bionic `setjmp`/`longjmp`, which checks the jump buffer's cookie and aborts on a corrupted buffer; no unwinding |
| VM allocation | FoundationMemory's nothrow aligned `operator new` from Apple libc++ | The same boundary from the NDK's static libc++ over bionic |
| Stack | Luau calls grow the VM's heap stack up to 20000 frames (`LUAI_MAXCALLS`); nested native calls stop at 200 (`LUAI_MAXCCALLS`). The runaway case faults there, not on the thread stack | The same limits |
| Execution | Interpreter only; no JIT or writable executable memory, as iOS requires | Interpreter only |
| Sanitizer runtime | Xcode's ASan runtime, without AppleClang's version-check symbol | The NDK's HWASan runtime, with `LD_HWASAN=1`; its ASan runtime fails pointer authentication on thread start |

The trivially destructible region rule and the service-callback rule above apply
unchanged. A new libc, NDK or SDK revision needs the same review before its
admission changes.

## Nonlocal-jump and resource audit

The interpreter uses Luau's longjmp recovery, with production translation units
compiled without C++ exceptions and no native code generation. Thanks to Roblox /
Luau for the exact pinned source reviewed here:
[revision 1eca9fda](https://github.com/luau-lang/luau/tree/1eca9fda3e4753a1592000f6cfdf659aaa778b7d).
The [S0 loader review](luau-s0.md) remains the source of the exact, fail-closed
`TempBuffer` lifetime patch. Its scratch owners, including `nilKeys`, live outside
`luaD_rawrunprotected`'s jump region; their destructors run after recovery. This
slice does not change that patch or admit other upstream revisions.

The production boundary was reviewed with these rules:

| Boundary | Ownership and recovery rule |
| --- | --- |
| Runtime protected dispatch and continuations | Context/identity/value locals across VM operations are trivially destructible; owning strings, records and provider objects live in the caller or runtime outside the protected region |
| Behavior service trampoline | Copied EntityRef/Value/Record/Services/CommandResult/Transaction representations have static assertions for trivial destruction; the service returns and destroys its own resources before any subsequent VM allocation/error |
| VM allocator | FoundationMemory domain accounting uses explicit failure; retained-capacity headers make shrink/equal-size/reuse infallible; physical accounting includes headers, retained capacity and old+new growth overlap; actual upstream allocation denial and configured quota denial both increment the denial counter |
| Bytecode load | Upstream `luau_load` can recover OOM internally and return a loader error; the runtime preserves its allocation-denial cause before `lua_error` translates the outer status, so it reports AllocationFailure rather than ScriptFault |
| Debug frames, locals and breakpoints | Borrowed VM information is copied into bounded native snapshots; no language callback, getter or formatter executes during inspection; native snapshot owners stay outside protected dispatch |
| Entity and state userdata | Payloads are copied POD identities/facades with no native owning destructor; generations and live facade validity are checked at use |
| Host service calls | Synchronous, bounded, noexcept; recursive Load/Invoke/Close/debug operations reject entry while the runtime is active; a service must not invoke raw VM APIs or escape its own native resources |

On Windows x64, MSVC's `longjmp` unwinds the jump region with the system unwinder.
Frames compiled without C++ exceptions (`/EHs-c-`, as all engine and VM code is) run
no destructors, which matches the rule above that locals in the region are trivially
destructible. A frame compiled with exceptions enabled could run destructors during
the jump. Service callbacks therefore keep the same rule even in test executables,
which enable exceptions only for Catch2.

ASan/UBSan and allocation sweeps supplement this lifetime audit. They cannot prove
the C++ rules for nonlocal jumps. Any new C callback, upstream update or userdata
owner requires another frame/resource review and meaningful failure tests.

The global environment is now an explicit copied allowlist instead of upstream
base globals followed by a denylist. It contains `assert`, `error`,
`getmetatable`, `ipairs`, `next`, `pairs`, `rawequal`, `rawget`, `rawlen`, `select`,
`tonumber`, `tostring`, `type`, `typeof`, `_VERSION`, `_G`, the frozen generated
engine API, the read-only [Debug table](behavior-s4.md#project-diagnostics),
and literal-catalog `require`. The global table and exposed values
are sandboxed/frozen. Upstream additions cannot silently grant another facility.
Protected calls, coroutines, raw writes, environment mutation, native-pointer
exposure, filesystem/network/process access and dynamic source compilation are
absent. A future library expansion is a capability and failure-path review.

## Remaining qualification limits

Packages are admitted only from the paired, owner-controlled source cooker.
Digest checks establish integrity and contract identity, not authenticity or a
safe arbitrary-bytecode verifier. Metadata rejection tests do not execute mutated
bytecode. This provider is not an untrusted plug-in or process-isolation boundary.

The heap cap covers each VM; candidate replacement can temporarily hold both old
and candidate heaps plus native metadata. Safepoints count interpreter interrupt
checks, not instructions or elapsed time. Native services are not preemptible and
must provide their own bounded work. Debug stops retain the same invocation budget.
These constraints must inform project budgets and S7 measurements.

The remaining qualification work is tracked separately:

| Gap | Issue |
| --- | --- |
| Windows arm64 engine backend and interpreter profile | [#3631](https://github.com/The-Ludus-Project/Ludus/issues/3631) |
| Physical Windows x86_64 and Linux hardware runs | [#3634](https://github.com/The-Ludus-Project/Ludus/issues/3634) |

Both need hardware this project does not have. Mobile SDK packaging (#3632), mobile
sanitizers (#3633) and Gecko (#3635) are recorded above.

Review allocator, resource and platform-specific ABI/toolchain paths on each new
target before changing admission. No six-platform completion claim is made by this slice.
