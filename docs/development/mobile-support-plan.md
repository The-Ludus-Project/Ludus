# Mobile support implementation plan

Status: proposed implementation sequence, 2026-10-12. No mobile deployment is
qualified by this plan. The original baseline audit is `850e48e`; the M0 record
below rechecked it against `develop` at `b6c7a6d8c` on 2026-11-19. Recheck it
before each implementation slice. Maintain this page as the mobile milestone owner and use
the [platform porting checklist](platform-porting.md) for subsystem coverage and
evidence. Existing API comments and module designs remain contract owners.

## Goal and initial scope

Run one shared Ludus game on an iPhone 16 Pro, iPad Pro 11-inch (M4), and the
owner's Galaxy Z Flip5. The Android M0 inventory identified model SM-F731N.
See the [milestone tracker](#milestone-tracker) for the device evidence.

Start Apple and Android implementation together after the shared M0 contracts
are agreed. Apple uses an iOS/iPadOS UIKit host with Metal; Android starts with
an ARM64 GameActivity host and Vulkan. These are proposed integration choices,
not claims that the desktop backends already work on phones. Qualify real
devices first; Apple Simulator and Android emulator builds are separate profiles.
Mac Catalyst, other Android ABIs, the Flip cover display, stylus features, mobile
editor hosting and store distribution are outside the first deployment gate.

The desktop editor remains the authoring host. Mobile games statically link
game code initially; desktop shared-module live reload is not a mobile runtime
requirement. Include interpreted behavior and cooked content in later gates.

## Play on Device backlog

Designed in [#3608](https://github.com/The-Ludus-Project/Ludus/issues/3608).
The [Play on Device design](../architecture/playable-world-workflow.md#play-on-device)
defines how the Editor turns a live viewport into a standalone development
app. The first target is a physical iPad Pro M4 connected to a Mac.
The [mobile SDK consumer](#check-the-installed-mobile-sdk) and
[Mac route preview](#compare-the-route-with-a-native-editor-capture) exercise
parts of the toolchain. The [device player](../architecture/playable-world-workflow.md#run-a-demo-on-an-ipad)
runs an author's selected raster graph on the tablet.
Development installation can proceed independently of M6 store distribution.

| Work | First proof |
| --- | --- |
| [#3610 Cook the World and graph](https://github.com/The-Ludus-Project/Ludus/issues/3610) | A moved package retains the camera, applied World and target shaders with no source checkout. See [Prepare a device demo package](../architecture/playable-world-workflow.md#prepare-a-device-demo-package). |
| [#3611 Deploy to a selected iPad](https://github.com/The-Ludus-Project/Ludus/issues/3611) | Sign, install and launch the existing fixture on one chosen device. Test this in parallel with the cook. See [Deploy to a selected device](#deploy-to-a-selected-device). |
| [#3612 Run the graph on iPad Metal](https://github.com/The-Ludus-Project/Ludus/issues/3612) | Load the cooked package, draw with the authored shader and navigate using touch. See [Run a demo on an iPad](../architecture/playable-world-workflow.md#run-a-demo-on-an-ipad). |
| [#3613 Integrate the Editor action](https://github.com/The-Ludus-Project/Ludus/issues/3613) | Editor **Play → Play on Device...** and **Deploy Current View to Device** combine preparation, deployment and **Reinstall Previous Demo** with local `QSettings`; physical iPad offline journey pending. |
| [#3614 Qualify iPhone](https://github.com/The-Ludus-Project/Ludus/issues/3614) | Select the phone with both Apple devices attached. Check safe areas and touch at phone size. |
| [#3615 Add Android Vulkan](https://github.com/The-Ludus-Project/Ludus/issues/3615) | Cook for Vulkan, deploy a development APK to the chosen Galaxy and verify rotation and Activity recreation. Implemented; the physical Galaxy run is pending. See [Run a demo on an Android device](../architecture/playable-world-workflow.md#run-a-demo-on-an-android-device). |

### Take the demo offline

1. Start with documented setup and a redistributable World that differs from
   the project's Starting World. Use a camera away from the default view and
   a project shader with an unmistakable effect. Change an object without
   saving, apply the edit and wait for the viewport to show it.
2. Deploy to the selected iPad. Match the reported build, World and graph
   identities to the presented frame. Check the object, framing, lighting
   and effect at a fixed time. Record the reference view and comparison
   tolerance for the chosen effect before comparing pixels.
3. Unplug, quit the Editor, disable networking and relaunch from the Home
   Screen after terminating the app. Move the camera to reveal geometry
   outside the initial view. Rotate, suspend, resume and reset the view.
4. Reconnect, change only the shader and repeat. Verify the new effect with
   the same World and camera. Reject an unsupported pass before install and
   confirm the second demo still opens. Interrupt an install and exercise
   recovery after reconnecting.

Record the device, OS, graphics driver where available, package identity and
results for each run. Update the [GPU coverage ledger](gpu-coverage-ledger.md)
per backend and capability. Repeat on each target before claiming support.

### Deploy to a selected device

`./scripts/mobile-deploy` is the deployment job that the Editor's
**Play on Device** action and the command line share
(`scripts/python/mobile_deploy.py`). It deploys to one physical device: a built
`.app` to an iPhone or iPad, or the
[Android player's APK](../architecture/playable-world-workflow.md#run-a-demo-on-an-android-device). With `--demo` it deploys the
[device player with a prepared demo](../architecture/playable-world-workflow.md#run-a-demo-on-an-ipad).
The steps below use the [M1/M2 fixture](#build-and-run-the-m1-smoke-host).

Prepare Xcode with `./init.sh --with-ios`, sign in to your team in Xcode and
download a development profile that includes the device. Keep the profile
outside the repository. Use a bundle ID that no other build or tool installs
on the device: an install of another app under the same ID replaces the demo.
Then list the paired devices.

```bash
./scripts/mobile-deploy devices
```

Each line shows a handle such as `ipad-80703dd4` or `android-3f9a01c7`, the
model, its OS version and whether it is ready. A device that is unpaired,
unauthorized, disconnected or has Developer Mode off is listed with the action to
take on it. Simulators and emulators are never listed. If the tools of one
platform are missing, the job lists the other platform's devices and says what to
install.
A handle is a keyed digest of the device identifier. The key is created on
first use in `out/mobile-deploy/` and stays on this Mac, so a pasted report
does not identify the device.

```bash
cmake --preset ios-clang-development
cmake --build --preset ios-clang-development --target ludus_mobile
./scripts/mobile-deploy deploy out/build/ios-clang-development/apps/mobile/ludus_mobile.app \
    --device ipad-80703dd4 --profile "$profile"
```

`--device` is always required: the job never chooses a device, even when only
one is connected. It reports each stage separately.

1. **Tools and selection.** Check `xcrun`, `devicectl`, `codesign` and
   `security`, then resolve the handle and the device's readiness.
2. **Sign.** Validate the profile: development, unexpired, includes the
   selected device, and a matching certificate in the keychain. Copy the app
   into staging, set the profile's bundle ID, stamp `LudusDeploymentBuild`
   with the build identity and sign the copy. The build identity is a SHA-256
   digest of the app's files, excluding signatures, bundle ID and stamp. The
   source build is never modified. Pass `--bundle-id` only for a wildcard
   profile.
3. **Install.** Confirm the same device is still connected, paired and
   unlocked. Record whether the bundle ID was installed before. Then install.
4. **Launch.** Start the app with a new launch nonce, terminating a running
   instance.
5. **Process and first frame.** Read `Documents/ludus-m1.log` from the app's
   container (`--record` names another file). The fixture writes a
   `LudusDeploy` record with its process ID, stamped build and launch nonce.
   The job checks that this launch runs this build, then waits for a
   `first-present` record from the same process. A stale record from an
   earlier launch, a successful install or a running process does not count.
   With `--demo`, the frame must also name the deployed demo. If the player
   refuses the demo, the job reports the sentence that the device shows.
   `--save-frame <directory>` then copies the captured view's image for a
   [comparison](../architecture/playable-world-workflow.md#compare-a-demos-images).

A deployment whose first frame is verified is kept as the last verified
signed package in `out/mobile-deploy/verified/<bundle ID>/`. It replaces the
previous one only after verification. To install it again, for example after
a failed replacement, run:

```bash
./scripts/mobile-deploy reinstall --device ipad-80703dd4 --bundle-id "$bundle"
```

The job signs a copy of the kept package with its embedded profile, or with
`--profile` if that profile has expired, and verifies the same build identity
at the first frame.

| Exit | Status | Meaning and repair |
| --- | --- | --- |
| 0 | `passed` | The first frame of this launch and build was presented. |
| 1 | `failed` | A stage failed, for example no frame within `--frame-timeout`. |
| 2 | `usage` | No `--device` or no profile. The message lists the available handles. |
| 3 | `not-installed` | A required tool is missing. Run `./init.sh --with-ios`. |
| 4 | `blocked` | The device or signing needs an action: unlock, Trust, Developer Mode, a profile that includes the device, the keychain certificate, or approval of the macOS keychain prompt for `codesign`. |
| 5 | `unknown` | The install was interrupted by a timeout, disconnect or transfer failure. The installed app is unknown. Reconnect, then retry or reinstall. |
| 130 | `cancelled` | Ctrl-C or SIGTERM. Before install, the staged copy is discarded and the device is unchanged. During install, the device state is unknown. |

For an Android device the stages are the same. `adb`, `aapt2`, `zipalign` and
`apksigner` take the place of the Apple tools, and the device's refusal to replace
an app signed with another key is `blocked`. Its profile, bundle ID and keychain
steps do not apply.

The job never uninstalls an app, never switches to another device and never
uploads anything. Each run writes `out/mobile-deploy/last-report.json` and
prints the same sanitized stages (`--json` prints one JSON object per event for
the Editor). Its `deviceChanges` field states what changed on the device:
`beforeInstall` and `afterInstall` (`installed`, `absent` or `unknown`),
`install` (`none`, `installed`, `rejected` or `unknown`) and `launch`. Device
identifiers and names, bundle IDs, team IDs, signing identities, profile paths
and machine paths are removed from reports with the
[acceptance probes'](#acceptance-probes) sanitizer. Each report is checked
before it is written.

Physical check, 2026-12-15, iPad Pro 11-inch (M4) (`iPad16,3`), iPadOS 27.2.1
(24B156), Xcode 27.3, wired: the M1/M2 fixture deployed in 11 s and reported
install, process and first presented frame (`clear`) for its build and launch.
A 400 MB variant's install was interrupted by a 3 s timeout and by Ctrl-C.
Both runs reported the device state as unknown and uninstalled nothing.
`reinstall` then verified the kept build, and a later retry of the variant
passed. A corrupt profile, a profile for another bundle ID and missing
`xcrun` or `devicectl` stopped before the device was changed. In one run,
another tool installed a different app under the same bundle ID after the
launch; the job reported that the launch was replaced instead of readiness. A locked or
unpaired device and a cable disconnect during transfer are covered by the
scripted device in `scripts/python/test_play_device_deploy.py`; they are not
yet observed physically.

## Baseline blockers and reuse candidates

| Area | Observed baseline | Port action |
| --- | --- | --- |
| Target identity | Foundation recognizes Android/iOS; `config/behavior_profiles.json` marks both `pending-engine-backend` with compiler major 23 | Preserve detection; admit profiles only with build and runtime evidence |
| FoundationBase | Its CMake guard accepts Linux, Darwin, Windows or Emscripten with Clang (or MSVC on Windows) and rejects `CMAKE_SYSTEM_NAME` `iOS` and `Android` | Add explicit mobile assertion/emergency/debugger boundaries and compiler qualification |
| Platform | Cocoa is selected only for `Darwin`; `iOS` and `Android` fall through to the headless backend | Add explicit UIKit and Android selections; mobile shipping configuration must reject an accidental null backend |
| Metal | RHI's broad `APPLE` branch links AppKit and calls the Cocoa configuration helper | Separate macOS from iOS build selection and native view ownership; reuse portable Metal resource code only after audit |
| Vulkan | Presentation creates only Wayland surfaces and fails without `VK_EXT_swapchain_maintenance1`, which it needs for safe retirement | Add Android surface ownership and device feature negotiation; establish safe retirement before presenting |
| Dependencies | Conan requires volk on every OS except `Macos` (so an iOS graph would pull it) and has profiles only for Linux, macOS and Windows | Add iOS/Android Conan profiles and target-correct requirements; see the [dependency inventory](#dependency-inventory) |
| Filesystem | Native storage/persistence selection accepts Linux/Darwin; mobile selects unsupported implementations | Add bundle/APK asset sources and writable sandbox mounts, including background reads and persistence |
| Runtime/tooling | Packaging accepts Linux, macOS and web; native game host contains shared-module loading | Add static mobile host and separate mobile packaging/SDK profiles |
| Input/audio | Existing keyboard reduction and private audio integration offer reuse candidates | Add bounded touch vocabulary and verify mobile audio sessions, interruptions and routes |

Audit FoundationTime, memory, threading, logging/profiling, resources, scripting,
networking, renderer, text/localization and UI explicitly using the checklist.
A POSIX-looking API or an existing third-party backend is not acceptance evidence.

## Parallel implementation and merge order

Use one shared contract branch and separate Apple and Android branches/worktrees.
Merge shared contracts through reviewed PRs before both tracks consume them.
Assign each shared change one owner; coordinate edits to root CMake, presets,
Foundation headers, native descriptors and Input rather than making divergent
platform versions. Neither track waits for the other's backend completion.

| Phase | Shared work | Apple track | Android track | Exit gate |
| --- | --- | --- | --- | --- |
| M0: contracts and tools | Scope/profile matrix, dependency inventory, lifecycle and touch contracts | SDK/compiler probe, signing/device inventory | SDK/NDK/compiler probe, Galaxy capability inventory | Explicit profiles and blockers recorded; both minimal toolchain probes work |
| M1: runtime boot | Static game-host path, target-safe Foundation, diagnostics | UIKit scene host, tick scheduling, Foundation consumer | GameActivity/native loop, JNI boundary, Foundation consumer | Installed app boots and reports target facts on each device |
| M2: surface and rendering | Surface generation/retirement contract, shared clear/triangle fixture | UIKit view and Metal drawable integration | Android native window and Vulkan surface/swapchain | Clear/triangle survives surface and lifecycle transitions on all devices |
| M3: playable content | Touch reducer, mounts/save contract, small cooked scene | Bundle/sandbox adapters, touch/insets | APK assets/private storage adapters, touch/insets | Same packaged interactive scene and durable save work on all devices |
| M4: complete runtime | Audio, behavior/resources, text/UI, jobs and memory pressure | Audio session/route lifecycle and iPad resizing | Audio route lifecycle and fold/recreation tests | Required runtime subsystems pass interruption/failure journeys |
| M5: performance and qualification | Budgets, conformance, SDK/install/CI and setup repair | Device captures, sanitizer availability, Release build | Device captures, page-size compatibility, Release build | Reproducible supported profiles and reviewed acceptance evidence |
| M6: distribution | Release metadata, symbol retention, upgrade/uninstall policy | Signed archive/TestFlight/store workflow | APK/AAB signing and Play workflow | Separate distribution acceptance; publish only when explicitly authorized |

These phases describe dependency order rather than calendar estimates. A track
may reach M3 while the other fixes M2; shared readiness is the minimum completed
gate across required devices. Avoid treating a triangle as full engine support.

## M0: establish contracts before platform branches diverge

- [x] Record device and OS identities, available graphics capabilities and the
  compile targets exercised by the [acceptance probes](#acceptance-probes).
- [x] Pin the M0 toolchains and qualify C++23 support. The
  [toolchain policy](#toolchain-policy-proposal) applies the upstream LLVM 23
  rule ([ADR 0025](../decisions/0025-llvm-toolchain-pin.md)) to both tracks.
  Reference LLVM 23 format/tidy checks and existing native/browser gates remain.
- [x] Separate macOS host cookers/shader tools from target libraries; never run
  an ARM64 mobile executable as a build-time tool. Conan profiles, imported
  libraries, Objective-C++ flags and licenses are audited in the
  [dependency inventory](#dependency-inventory); SDK export closure is an M5 check.
- [x] Define bounded events for activation, suspension, memory pressure,
  drawable availability, resize/insets and surface generation. Specify callback
  thread, ordering, ownership, overflow and explicit failure behavior:
  [mobile application lifecycle and surfaces](../architecture/mobile-application-lifecycle.md).
- [x] Specify touch IDs, begin/move/end/cancel, coordinate units/conversion,
  multitouch capacity and focus cancellation in Input's owning contract. Keep
  UI safe areas and physical drawable pixels distinct:
  [touch input contract](../architecture/touch-input.md).
- [x] Agree frame scheduling, monotonic clock behavior and resume delta policy.
  Suspension must not produce a giant simulation step or busy render loop:
  [frame scheduling and time](../architecture/mobile-application-lifecycle.md#frame-scheduling-and-time).
- [x] Create independently selectable configure/build/test profiles for Apple
  devices and Android ARM64. Test execution needs a device runner and must never
  accidentally execute target binaries on the Mac. Simulator/emulator profiles
  are optional and independently named and qualified. The
  [target profiles](#target-profiles) define the presets that build the M0 probes.

Exit: both SDK probes compile and link, development signing and required-device
inventory are recorded, and the toolchain policy and contracts have owners.

## M0 record

Audited `develop` at `b6c7a6d8c` on 2026-11-19 for
[#1229](https://github.com/The-Ludus-Project/Ludus/issues/1229). The contracts
are frozen in their owners. The [milestone tracker](#milestone-tracker) records
the device, signing and toolchain results.

### Target profiles

| Profile | Target triple | SDK / sysroot | Compiler and linker | Test runner | Status |
| --- | --- | --- | --- | --- | --- |
| iOS device (required) | `arm64-apple-ios17.0` | Xcode `iphoneos` SDK | Upstream Clang 23 and Xcode `ld` | Physical device through `devicectl` | M0 compile, link, signing and inventory passed |
| iOS Simulator (optional) | `arm64-apple-ios17.0-simulator` | Xcode `iphonesimulator` SDK | Same as device | Simulator | M0 compile and link passed |
| Android device (required) | `aarch64-linux-android29` | NDK sysroot | Upstream Clang and LLD 23 | Physical device through `adb` | M0 compile, link, signing and USB test passed |
| Android emulator (optional) | `aarch64-linux-android29` | NDK sysroot | Same as device | ARM64 emulator image | [16 KiB API 36 fixture passed](https://github.com/The-Ludus-Project/Ludus/pull/3594) |

- **Preset names** follow `<platform>-clang-<flavor>`: `ios-clang-debug`,
  `ios-clang-development`, `ios-clang-release`, `ios-simulator-clang-development`,
  `android-clang-debug`, `android-clang-development`, `android-clang-release`
  and `android-emulator-clang-development`. Each has its own configure, build
  and test preset and its own build tree.
- **Minimum deployment targets for the probes.** Use iOS 17.0 and Android API
  29, which passed compile and link with the pinned toolchains. M1 checks the
  APIs required by each boot path, and M5 qualifies runtime support floors.
- **Host tools.** Shader compilers, cookers and packaging tools are built and
  run from a separate macOS host tree and reached through an explicit host-tools
  prefix. Target trees never build or run them.
- **Test execution.** Target test presets set `CMAKE_CROSSCOMPILING_EMULATOR`
  to a device runner. With no device selected, the runner exits with an explicit
  error. CTest never runs a target binary on the Mac. Portable reducer tests
  also run in the existing host presets.
- **Packaging.** Native code builds with Ninja through the Ludus presets. On
  Apple, the `.app` bundle is assembled and code-signed outside the Xcode
  generator. On Android, Gradle packages the prebuilt `.so` files and the Java
  shell as `jniLibs`, so AGP's NDK toolchain never compiles engine code.

### Toolchain policy {#toolchain-policy-proposal}

**Adopted policy (option A): one LLVM major.** Compile every target C, C++ and
Objective-C++ source with the pinned upstream Clang 23 against the vendor
sysroot: `-target` with `-isysroot` from Xcode for Apple, and `--target` with
`--sysroot` from the NDK for Android. Link Android with LLD 23 and Apple with
Xcode's `ld`, as macOS builds already do. Reasons:

- ADR 0025 pins one major for compilation, format, tidy and sanitizers.
  `config/behavior_profiles.json` already declares compiler major 23 for both
  `Android` and `iOS`.
- The Cocoa backend already requires the pinned upstream Clang for
  Objective-C++. A UIKit host would use the same flags (`-fobjc-arc`,
  `-fno-objc-exceptions`).
- Warning, exception (`-fno-exceptions`) and tidy behavior stay identical to
  the qualified desktop builds.

The M0 probes compiled warning-clean with upstream Clang 23.1.3 against the
NDK libc++ headers and the Xcode SDKs, including the ARC UIKit translation
unit. Upstream LLD and Xcode `ld` linked the respective outputs. Mobile vendor
sanitizer runtime availability remains an M5 check.

**Fallback (option B), per platform:** use the vendor compiler (AppleClang from
Xcode, or the NDK's Clang) for that platform only. This requires an ADR 0025
amendment that names the exact compiler version, a separate Behavior profile
compiler major, and its own C++23 qualification. Format and tidy stay on the
pinned LLVM 23 in either case. Choose option B only when option A fails a probe,
and record that failure.

The Apple M0 reference pin is Xcode **27.2 (27B52)** with the **27.2
(24B8118)** device and Simulator SDKs and `ld` **27106.1**. The Android M0
setup pins live in `config/android_toolchain.json`, including NDK
**29.0.14206865**. The Android compile API is separate from the installed
SDK platform. M1 pins AGP, Gradle and GameActivity in the same file.

### Dependency inventory

| Dependency | Pin owner | License | Role | iOS action | Android action |
| --- | --- | --- | --- | --- | --- |
| FreeType 2.14.3 | Conan (`conanfile.py`) | FreeType License (FTL) or GPLv2 | Target library (text) | Conan iOS profile, static | Conan Android profile, static |
| HarfBuzz 14.5.1 | Local recipe `third_party/harfbuzz` | MIT | Target library (text) | Same | Same |
| volk 1.4.357.0 | Conan | MIT | Vulkan loader for the target | **Exclude**: today only `Macos` is excluded | Keep; load `libvulkan.so` |
| Vulkan Memory Allocator 3.5.0 | `config/vulkan_memory_allocator.json` | MIT | Target library (Vulkan RHI) | Not used | Keep |
| miniaudio 0.11.26 | `third_party/miniaudio/SOURCE-LOCK.json` | MIT-0 | Target library (audio) | Core Audio backend; audio-session ownership in M4 | AAudio backend; route lifecycle in M4 |
| yyjson 0.10.0, stb_image 2.30, MikkTSpace, xxHash | `third_party/*` | MIT; MIT or public domain; zlib; BSD-2-Clause | Portable target code | Compile with target flags | Compile with target flags |
| Luau | `config/luau_toolchain.json` | MIT | Optional Behavior interpreter | Interpreter only; iOS allows no JIT, and none is used | Interpreter |
| ICU 78.3 | `config/icu_toolchain.json` | Unicode License v3 | Localization probe | Outside the mobile closure until localization selects it | Same |
| Catch2 3.4.0 | Conan (test only) | BSL-1.0 | Tests | Host tests; device test binaries in M5 | Same |
| Slang, DXC, SPIRV-Tools, SPIRV-Cross, WGSL validator | `config/shader_toolchain.json`, `config/spirv_cross_toolchain.json` | Various permissive | **Host tools only** | Cook Metal variants on the host | Cook SPIR-V variants on the host |
| Qt, tree-sitter, Crashpad, OIDN, D3D12 Agility | Editor/host configuration | Various | Editor or Windows only | Excluded | Excluded |
| GameActivity (Android Games SDK) | **New**: `config/android_toolchain.json` | Apache-2.0 | Target host shell | n/a | Pin the AAR and prefab version; M1 |
| Android Frame Pacing (Swappy) | Candidate only | Apache-2.0 | Optional pacing | n/a | Decide in M2; not adopted |

Licenses come from each pin owner's record or vendored license file. Recheck
them before an SDK export (M5) and a distribution (M6).

### Acceptance probes

The [#1229](https://github.com/The-Ludus-Project/Ludus/issues/1229) acceptance
needs these probes. Each one writes a sanitized record with no serial numbers,
signing identities, team IDs or machine paths. The record is linked from the
tracker below; raw output stays private.

- **Apple toolchain:** Xcode version and build, `iphoneos` and `iphonesimulator`
  SDK versions, and the pinned Clang version. Compile and link, warning-clean
  with `-fno-exceptions`, a C++23 FoundationBase-style TU and an ARC
  Objective-C++ TU for both device and simulator. Record the linker version and
  which libc++ headers and runtime were used.
- **Apple signing:** record whether a development identity and team are
  available, whether a current development profile covers the required Apple
  devices, and whether that profile can sign the probe app. Record yes/no
  results and public model identifiers. Keep the profile and signing identifiers
  local.
- **Android toolchain:** versions of command-line tools, platform, build-tools,
  NDK, AGP, Gradle and JDK. Compile and link the same C++23 TU plus a JNI TU with
  option A, and also with the NDK's Clang for comparison. Confirm 16 KB `LOAD`
  segment alignment with `llvm-readelf -l`.
- **Android signing:** whether a debug keystore exists. Release signing belongs
  to M6.
- **Devices:** marketing name, model identifier, OS version and build, and page
  size. For Android, the Vulkan API version and whether
  `VK_KHR_android_surface` and `VK_EXT_swapchain_maintenance1` are present, read
  from `adb shell cmd gpu vkjson` where the OS provides it, otherwise from the
  M1 probe app. On-device probes in M1 and M3 record Metal GPU family, the
  simultaneous-touch limit and whether
  `steady_clock` advances while the device sleeps.

### Open blockers

| Blocker | Owner | Next action |
| --- | --- | --- |
| FoundationBase rejects `iOS` and `Android` | Both tracks | Add explicit target runtime boundaries in M1 |
| Platform falls back to headless on `iOS` and `Android` | Both tracks | Add UIKit and Android selections that reject a silent null backend in M1 |
| RHI's `APPLE` branch links AppKit | Apple track | Separate macOS and iOS selection in M2 |
| Conan pulls volk on iOS and lacks mobile profiles | Shared | Add profiles and target-correct requirements for the M1 runtime |
| Vulkan retirement needs `VK_EXT_swapchain_maintenance1` | Android track | The Galaxy advertises the extension. Verify its feature bit and present-fence behavior in M2 |

## M1 and M2: boot and present independently

Apple: implement scene-aware UIKit lifecycle and a small Objective-C++ boundary.
Specify the active scene's view ownership and main-thread obligations, and use
an OS-driven frame callback. Audit Metal code for AppKit, desktop-only feature
assumptions, drawable availability, scale and shader library packaging. Keep GPU
device/resource ownership in RHI rather than Platform. Initially support one
game scene; document explicit handling of additional scene requests.

Android: integrate a pinned GameActivity dependency with a small Java/Kotlin
shell and private JNI/native adapter. Distinguish UI and native-loop threads;
retain/release native windows explicitly. Add `VK_KHR_android_surface` selection
and negotiate the actual Galaxy's features. If current presentation-retirement
extensions are unavailable, implement and validate an alternative retirement
contract or report a blocker; do not remove safety checks to get a frame.

Use Vulkan FIFO as the first Android presentation baseline. Request three
swapchain images when the surface limits and RHI capacity allow it. Record the
surface limits, requested and returned image counts, and selected present mode
when creating or recreating the swapchain. Run the lifecycle fixture with the
baseline and any supported fallback image count. Thanks to Samsung Galaxy
GameDev's [Vulkan Usage Recommendations](https://developer.samsung.com/galaxy-gamedev/resources/articles/usage.html),
“Swapchains,” for the FIFO baseline and image-count tradeoff.
Under FIFO a third image adds up to one refresh of queued input latency. Timothy
Lottes's [*Optimized Swapchain in Vulkan*](https://web.archive.org/web/20180203060107/https://timothylottes.github.io/20180202.html)
(“3-Deep FIFO Swapchain Is Bad For Input Latency”) shows why. Desktop backends
therefore keep two images. Before keeping three on Android, record presented-interval
and missed-refresh counts for both image counts on the Galaxy fixture.

Both: supply static game-host startup/shutdown, bounded ordinary diagnostics and
an independent assertion emergency path. Surface destruction does not imply
the game world is destroyed. Stop presentation when no usable drawable exists;
never access an old surface after its ownership ends. Application termination
may omit orderly teardown, so persistence must not depend on a final callback.

Exit: install from a clean target build and run boot plus clear/triangle on all
three devices. Exercise rotation, lock/unlock, Home/app switching, repeated
resume and surface replacement. Capture logs, device identities, shader package
identity and commit. Verify repeated teardown/recreation without stale handles.

### Build and run the M1 smoke host

The mobile presets build a static session with FoundationBase, FoundationTime
and a single native shell. UIKit runs its scene and display link on the main
thread. Android's GameActivity owns the Java UI and forwards commands to the
native loop. Both shells show **Ludus M1 · End session**. The button provides
an orderly shutdown even on systems that may kill a background process.

Start with the [M0 toolchains](#target-profiles). Build a healthy host and a
control in separate trees. In the following commands, set `preset` to
`ios-clang-development` or `android-clang-development`.

```bash
cmake --preset "$preset"
cmake --build --preset "$preset" --target ludus_mobile
cmake --preset "$preset" -B "out/build/$preset-control" -DLUDUS_MOBILE_WITHHOLD_READY=ON
cmake --build "out/build/$preset-control" --target ludus_mobile
```

The control takes the normal launcher and lifecycle path and withholds
Foundation readiness. It never starts simulation. The healthy host records
the build revision and target, a zero-elapsed baseline and the first advancing
fixed tick after each activation or surface replacement. The private M1
surface tracks the OS window lifetime. The healthy build also runs the M2
graphics fixture.

**iPhone and iPad.** For each build, sign a copy of
`apps/mobile/ludus_mobile.app` from the build directory and install it with
Xcode's device tools. Set `LUDUS_MOBILE_BUNDLE_ID` at configure time if your
development profile covers a different identifier. Use a profile covering the
device, and keep its path, signing identity and device identifier private.

```bash
python3 scripts/python/sign_mobile_smoke.py "$build/apps/mobile/ludus_mobile.app" \
    "$build/signed/LudusM1.app" --profile "$profile"
xcrun devicectl device install app --device "$device" "$build/signed/LudusM1.app"
```

To sign, install, launch and verify the first frame in one step without
handling the device identifier, use the
[deployment job](#deploy-to-a-selected-device).

**Galaxy Z Flip5.** The Android preset fetches the checksum-pinned GameActivity
AAR from Google Maven. For an offline native build, pass the matching local AAR
with `-DLUDUS_GAME_ACTIVITY_AAR=/path/to/games-activity.aar`. Use the Gradle
version in `config/android_toolchain.json`, the M0 JDK as `JAVA_HOME`, and its
SDK as `ANDROID_HOME`. Gradle packages the preset's ARM64 libraries and the
Java launcher. Save each APK before packaging the other build.

```bash
gradle -p apps/mobile/android -PnativeLibs="$build/apps/mobile/jniLibs" assembleDebug
adb -d install -r apps/mobile/android/build/outputs/apk/debug/*.apk
```

Use an absolute `build` path for the Gradle invocation. Install over an earlier
smoke app only when its application identifier and signing identity match.

### Record an M1 launcher journey

Run these steps twice on each physical device, once per build. Start from the OS
launcher with the previous smoke process stopped. Record the device's model, OS
version/build, the host's 12-character source revision and the time at each
step (including timezone, to the nearest second). A screen recording with a
known start time also supplies the observations. Allow several seconds between
steps so the first healthy tick can occur.

1. Tap **Ludus M1** in the launcher and observe the shell button.
2. Use the system Home gesture and observe the launcher.
3. Tap the icon again and observe the foreground shell.
4. Tap **End session** and observe shutdown. On Apple the button reads
   **Session ended**. On Android the Activity finishes.

Capture Android diagnostics with `adb -d logcat -d -s LudusM1:I`. On Apple,
copy the small app-owned trace after the run. The next cold launch replaces it.

```bash
xcrun devicectl device copy from --device "$device" --domain-type appDataContainer \
    --domain-identifier "$bundle_id" --source Documents/ludus-m1.log --destination "$log"
python3 scripts/python/mobile_boot_evidence.py "$observation" "$log"
```

The observation JSON has string fields `model` (`iPhone17,1`, `iPad16,3` or
`SM-F731N`), `osVersion`, `osBuild`, `revision` and `mode` (`healthy` or
`control`). Its `observed` object has ISO 8601 timestamps named `launch`,
`home`, `foreground` and `end`. Use the independent observation for those
times. The verifier allows five seconds of clock/observer skew, checks process
continuity and tick progression, and returns a nonzero status for an incomplete
journey. A passing control records the shell as observed and engine boot as
unverified. Attach the six sanitized JSON results to
[#1230](https://github.com/The-Ludus-Project/Ludus/issues/1230) before marking M1 passed.

Thanks to Ke Mao, Mark Harman and Yue Jia for their independent physical-device
observations in [Robotic Testing of Mobile Apps for Truly Black-Box Automation](https://www.infoq.com/articles/mobile-robotic-testing-automation/)
and to Tsung-Hsiang Chang, Tom Yeh and Robert C. Miller for their use of
observable GUI evidence in [Sikuli](https://dspace.mit.edu/entities/publication/604a3f79-451d-4186-a94e-d12690ffe40a).

### Run the M2 presentation fixture

Build and package the healthy mobile host as above. The first submitted image
of each drawable generation clears to blue. Subsequent frames draw a gold
triangle. Use a separate configure directory with
`-DLUDUS_MOBILE_CLEAR_ONLY=ON` to observe clear frames independently. On Android,
also build the healthy fixture with `-DLUDUS_MOBILE_FIFO_TWO_IMAGES=ON` for the
requested two-image control. The surface's reported limits can force either
request to a different count. Keep each resulting app or APK identified by its
configuration and source revision. Pass
`-PsmokeApplicationId=org.ludus.mobile.smoke.m2` to Gradle to install alongside
an earlier smoke APK signed with a different key.

On each physical target, observe the visible fixture on cold launch, rotate or
resize it while foregrounded, press Home and resume, and repeat after lock and
unlock. On the Galaxy, capture a Home/resume or fold/unfold journey that actually
replaces the native window in the same process. Record retained-window resumes
as controls. End the session and check the retirement of every detached lease.

The Apple application writes `LudusM2` records to the same bounded diagnostic
file as the host events. Android writes them to logcat under the `LudusM2` tag.
Keep both the M1 host and M2 graphics records in event order. The graphics
records carry the process ID, host instance, source revision, and window and
swapchain generations. The table describes their four numeric fields.

| Event | First | Second | Third | Fourth |
| --- | --- | --- | --- | --- |
| Android `driver` | Driver version | Vulkan API version | Vendor ID | Device ID |
| Android `retirement-capability` | Extension advertised | Feature bit | — | — |
| Android `swapchain` | Minimum images | Maximum images, zero for unbounded | Requested images | Returned images |
| `geometry` | Width in pixels | Height in pixels | Android surface [`currentTransform`](../architecture/mobile-application-lifecycle.md#surfaces-and-generations) | Android desired image count |

Check `retirement-enabled` for the enabled Android path, `command` for
GameActivity delivery, `retire-begin` for the old generation and pending work,
and `lease-released` for completion-gated destruction. `first-present` identifies
the first clear and triangle for each generation or activation. On Android it
records successful Vulkan submission to the presentation engine. On Apple it
records Metal command-buffer completion. Use a screenshot or device observation
to confirm visible output. Record the model, OS/build and app/APK identity with
the trace.

The native host test exercises early and late retirement with synthetic
window identities and checks the advertised-extension, false-feature control.
For physical replay, transcribe the captured GameActivity command and completion
order into the host test, then move the previous generation’s completion past
the first presentation of the new generation. In both runs the new generation
must stay active and the old lease must be released exactly once. Retain the
physical trace with the qualification evidence in
[#1231](https://github.com/The-Ludus-Project/Ludus/issues/1231).

## M3: make the same game playable

The M3 fixture uses the same cooked orthographic route on UIKit/Metal and
GameActivity/Vulkan. Hold the left arrow to advance the player to the highlighted
pad. Lift and pause, or keep holding movement while you tap the right control.
The right control collects on an inside release and adds one score marker. The
middle control explicitly saves the score and turns green once the file and
parent directory have synced. Focus loss and a change to bounds, scale, insets
or surface identity cancel captured touches. A fresh touch uses the new layout.

### Build the playable fixture

Configure one of the Development presets with `-DLUDUS_MOBILE_PLAYABLE=ON`.
The iOS build also needs Xcode's Metal toolchain component
(`xcodebuild -downloadComponent MetalToolchain`). Use the host's Python to cook
the authored fixture and the platform shader tools to cook the Metal library
or SPIR-V stages. A build with `LUDUS_MOBILE_PLAYABLE=OFF` runs the earlier
smoke and presentation fixture.

```bash
cmake --preset ios-clang-development -DLUDUS_MOBILE_PLAYABLE=ON
cmake --build --preset ios-clang-development --target ludus_mobile

cmake --preset android-clang-development -DLUDUS_MOBILE_PLAYABLE=ON
cmake --build --preset android-clang-development --target ludus_mobile
build="$PWD/out/build/android-clang-development"
gradle -p apps/mobile/android -PsmokeApplicationId=org.ludus.mobile.smoke.m3 \
    -PnativeLibs="$build/apps/mobile/jniLibs" -PplayAssets="$build/apps/mobile/assets" assembleDebug
```

Use the [development signing and installation procedure](#build-and-run-the-m1-smoke-host)
on iOS. Select a development profile for an isolated fixture bundle ID if you
need to keep an earlier fixture installed.

The asset mount uses a directory provider on iOS and a bounded immutable copy
of the APK entry through Android's asset API. Both adapters mount the cooked
pack under `Assets`. The app-private save root is Application Support on iOS
and internal files on Android. The cache mount uses the OS-provided cache
directory. The fixture writes only its fixed-size, versioned score record to the
save root. A missing save starts a new game. A malformed or incompatible save
is retained, and the save control shows an error. To start over, export that
record if needed and remove it using the test harness before relaunching.
Each explicit write uses the existing [atomic replacement](../architecture/filesystem.md#f5-persistence-and-cooked-file-hints)
with file and parent synchronization. Home and same-process resume retain
in-memory changes. A cold launch with no later write attempted restores the last
acknowledged score. A failure after replacement can leave the new record visible
even when synchronization failed. Background and teardown perform no implicit save for this fixture.

### Qualify on physical devices

Use the journeys on [#1232](https://github.com/The-Ludus-Project/Ludus/issues/1232)
and retain separate iPhone, iPad and Galaxy records. Start with two overlapping
contacts in both release orders, interruption before and after confirmation,
a safe-area or size change while holding a contact, and the one-contact route
with a pause. Then explicitly save score A, collect another marker, and
check that Home/resume in the same process keeps the higher score. In a separate
run stop the background process and relaunch to verify it restores A. Save a new
value after relaunch and verify a second cold launch restores that value.

Retrieve `Documents/ludus-m3.log` with the
[host fixture's file-copy procedure](#record-an-m1-launcher-journey) on Apple.
On Android, stream `adb -d logcat -s LudusM3:I` while testing. Record device, OS, content revision, display mode, scale and the
visible outcome with each run. Save the trace before a cold launch replaces it.
The `receipt` time is when the adapter hands the canonical record to Input.
The `touch` time is when the game processes it on the fixed 60 Hz update, or
at a lifecycle cancellation boundary. `capture` identifies the control and
finger/stylus kind. `collected` records the game outcome. `submitted` records
the first frame with a new gameplay or layout revision after a successful Metal
commit or Vulkan queue submission. A submission timestamp precedes any display
observation. Pair physical contact and visible response with display instrumentation
when reporting that interval. Keep native event timestamps as diagnostic data
from the OS clock. The Android receipt index is recorded independently of
the stable pointer ID.

The optional CMake settings exercise the study variants with the same packaged
route. Keep settings fixed within each comparison except for the variable under
study.

| Setting | Fixture change |
| --- | --- |
| `LUDUS_MOBILE_PLAY_DRAG=ON` | Start a contact on the route, drag the provisional marker into the pad, then lift there to collect. The trace records the first entry and the end or cancellation. |
| `LUDUS_MOBILE_PLAY_DELAY=ON` | Hold built images for 50 ms before offering them to presentation. Subtract the source frame's build timestamp in the `submitted` record's `contact` field from its submission time to measure the actual delay. Use the display mode of the ordinary drag run. |
| `LUDUS_MOBILE_PLAY_CONTACT_CUES=ON` | A blue marker follows a contact while it is down. A larger green marker follows an accepted collect. |
| `LUDUS_MOBILE_PLAY_LARGER_COLLECT=ON` | Increase the Collect hit region upward within the safe area. The icon and visible button bounds stay fixed. |
| `LUDUS_MOBILE_PLAY_SAVE_CHECKPOINT=ON` | Stop the test process immediately before publishing the temporary score file. The trace emits `pre-publication` before stopping. |

For the checkpoint variant, use an isolated development install. Save and
acknowledge A in the normal app, or continue the first checkpoint to produce A.
Start a second save and wait for the checkpoint trace. End the stopped process
with the device harness, relaunch from the OS UI and verify A. Repeat the run
with the harness continuing the stopped process. After it acknowledges B,
relaunch and verify B. Capture the process IDs and checkpoint records before
relaunch. On a debuggable Android package the harness can use
`adb shell run-as <package> kill -CONT <pid>` or `kill -KILL <pid>` for that app's
stopped process.

The [touch input contract](../architecture/touch-input.md) describes reducer
limits and the control ownership boundary. Use a repeatable trace and retain
the actual outcome before interpreting misses, grip or reach, timing
differences, or stylus behavior. The [filesystem recovery tests](../architecture/filesystem.md)
cover publication interruption at the shared storage boundary. The save/reload
journeys above are also required on the packaged builds.

Exit requires the same content revision to be interactive and to reload its
durable save on all named devices, including after resize or fold where
supported.

## M4: qualify the required runtime surface

### Run the packaged runtime

Build the [playable fixture](#build-the-playable-fixture) with
`LUDUS_MOBILE_PLAYABLE=ON`. Use the same pack and M3 log collection procedure.
The two hosts share the following runtime contracts.

- The schema 2 route accepts the static `route-v1` behavior. Its normalized
  distance per tick and collection threshold must both lie in (0, 1]. An
  unknown profile rejects the scene. The display link and GameActivity loop
  advance the route after input reduction with the session's fixed ticks.
  Resume establishes a fresh clock baseline. The sample requires no network,
  physics solver or script VM. `config/behavior_profiles.json` admits mobile
  Luau, and mobile SDKs configured with Behavior ship the provider
  ([S6 mobile qualification](../architecture/behavior-s6.md#mobile-device-qualification)).
- A startup job validates the packaged English literal catalog and binds every
  instruction before `route-ready`. The owner waits for completion before
  publishing the bindings. UIKit and Android display the current instruction
  above the route. The sample takes no text input. IME, additional languages
  and ICU formatting are outside this fixture.
- UIKit owns a [playback session](https://developer.apple.com/documentation/avfaudio/avaudiosession/category-swift.struct/playback)
  that [mixes with other apps](https://developer.apple.com/documentation/avfaudio/avaudiosession/categoryoptions-swift.struct/mixwithothers).
  While the game is active, the chime follows media volume even in Silent Mode.
  UIKit deactivates the session when the game becomes inactive. Android requests game audio focus.
  The host services Ludus Audio once per active frame, including zero-tick
  frames. A successful collect requests one short WAV clip from the pack.
  Losing focus stops playback. Output changes rebuild the device and clip
  only while permitted. A device error leaves touch, rendering and saves
  usable. If the device disconnects during startup, the active host allows
  one frame before retrying once. Losing focus cancels the retry. Memory
  pressure defers it to the next permitted collect. If the retry fails,
  reconnect the output or foreground the app to try again.
- The next frame consumes the strongest pending [memory pressure](../architecture/mobile-application-lifecycle.md#memory-pressure).
  It drops delayed frame history, retains the live scene, catalog and score,
  then releases the audio device and decoded clip. The next permitted collect
  can reload the clip from the retained mount. A failed save displays a retry
  instruction. An unreadable save stays protected against replacement.

### Verify on each physical profile

1. Confirm `route-ready`, `audio-ready`, `first-present` and advancing ticks.
   Follow the captions to move, collect and save. Check one audible chime per
   `audio-collect`. The event records command admission only. On Apple devices
   set media volume to a comfortable, audible level. Collect once with Silent
   Mode on and once with it off. Expect one chime each time. With music playing
   in another app, verify it continues through launch and collection.
2. Interrupt playback, background and resume. Verify silence during loss,
   `audio-stopped`, a new baseline, and no duplicate action or deferred sound.
   Connect and remove headphones during play and while inactive. Check
   `audio-route`, device recovery and a fresh collect on the intended output.
3. Deliver a memory warning with unsaved progress. Look for `memory-trim`
   (value 1 for warning, 2 for critical), then verify unchanged controls,
   score and a fresh chime. On a low-storage test profile verify a failed
   save leaves the previous durable score readable and retry after freeing space.
4. Record model, OS build, fixture revision, output routes and observed results
   with the trace. Exercise the device-specific transitions below. Host tests
   use offline audio and cannot establish audible output or device qualification.

Audit each checklist row; classify unavailable features as unsupported with
explicit behavior rather than omitting them. Verify audio start/stop, silence on
interruption, route changes and resume with the existing private audio dependency
before choosing a replacement. Establish audio-session ownership on Apple.
Test script/behavior profile admission, resource lifetime, jobs, timers,
localization/text/UI and the sample's required networking path. Confirm memory
pressure and low-storage failure degrade gracefully. Virtual keyboard/IME is a
required feature only if the sample accepts text; otherwise mark it deferred.

Device journeys include iPhone safe areas/rotation, iPad window resizing under
the installed OS, and Galaxy fold/unfold, configuration changes and Activity
recreation. Distinguish live surface recovery from cold process restart and save
recovery. Record cover-display, Pencil, controller and multi-scene limitations
explicitly; none is implied by core touch support.

Exit: required module contracts, platform-independent reducer tests, and actual
device interruption/failure journeys pass with evidence attached to their rows.

### Check Android Activity recreation

Android can preserve a focused window across Activity recreation. The new
GameActivity still needs focus before its native loop can tick. Run the
instrumentation check on an unlocked device with the playable pack and a
fresh or readable save. This restarts the fixture process. Save any progress
you want to keep first.

```bash
build="$PWD/out/build/android-clang-development"
package=org.ludus.mobile.smoke.m4
gradle -p apps/mobile/android -PsmokeApplicationId="$package" \
    -PnativeLibs="$build/apps/mobile/jniLibs" -PplayAssets="$build/apps/mobile/assets" \
    assembleDebug assembleDebugAndroidTest
adb -d install -r apps/mobile/android/build/outputs/apk/debug/*.apk
adb -d install -r apps/mobile/android/build/outputs/apk/androidTest/debug/*.apk
adb -d shell am instrument -w "$package.test/org.ludus.mobile.RecreationCheck"
```

Expect `INSTRUMENTATION_CODE: -1`. The check waits for the native instruction
in both the original and replacement Activity. If it times out, inspect
`LudusM2` for `INIT_WINDOW`, `GAINED_FOCUS` and a new `first-present`. A Java
resume alone does not establish recovery. Also verify that a physical fold
and unfold preserve live progress if the process survives.

## M5 and M6: qualification and distribution

### Reproduce the Release checks

Use the managed CMake and Ninja on PATH. Select the same Gradle, JDK and
Android SDK as the [playable build](#build-the-playable-fixture). Run
`python3 scripts/ci/mobile_release.py` to build the playable Android Release
app, install and consume the static SDK and check the signed test APK. The
[Mobile Release workflow](https://github.com/The-Ludus-Project/Ludus/actions/workflows/mobile-release.yml) runs this plan.
The workflow also builds the [Android device player](../architecture/playable-world-workflow.md#run-a-demo-on-an-android-device)
(`python3 scripts/ci/android_player.py`) and keeps its APK as an artifact.
The Release app's temporary development key is for device testing only. Keep the installed
fixture and its save data separate from distribution builds.

Download the complete `mobile-release` artifact from one run. Compare the same
bytes offline without rebuilding or signing them again.

```bash
python3 scripts/ci/mobile_release.py --replay out/mobile-release
./scripts/check-mobile-apk --apk out/mobile-release/LudusMobileSmoke-release.apk --abi arm64-v8a
```

Replay compares the success report and the failure reasons and repairs for a
wrong ABI and a wrong GameActivity pin. Keep the adjacent provenance JSON. The
producer uses `--build out/build/android-clang-release` with the Gradle
`recordGameActivity` task's resolved AAR digest and version, the native
prefab archive, link map and SDK manifest. The APK retains the linked game
library bytes for comparison. DEX class definitions establish managed inclusion.
The native library's dynamic table and the APK inventory distinguish the NDK
runtime from Android system libraries. Both ELF LOAD alignment and ZIP alignment
must pass. Confirm the installed base APK digest before device capture. Check
`getconf PAGE_SIZE` separately on a 16 KiB target.

### Stage signed releases (M6)

Use a clean checkout and the [playable build prerequisites](#build-the-playable-fixture).
Select `ios-clang-release` on a Mac or `android-clang-release` on a Mac or Linux.
For Android use the pinned Gradle and put the JDK's `bin` on PATH. Configure
and build again whenever the revision changes. Keep the producing checkout
until symbol extraction finishes.

```bash
cmake --preset "$preset" -DLUDUS_MOBILE_PLAYABLE=ON -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build --preset "$preset" --target ludus_mobile
```

Choose a new private output directory for each release. Keep `release.json`,
packages and symbols together. The record contains the source revision,
application ID, version, build, SHA-256 digests and a checked entry-point
source location. Retain them for crash analysis for as long as that build
is in use. Keep profiles, archives, signing identities, passwords and device
identifiers out of version control and public logs. Neither command uploads.

#### Archive the iOS app

Use the bundle identifier authorized by the selected profile. The signing
certificate and private key must be installed in the local Keychain.

```bash
python3 scripts/python/mobile_distribution.py ios --identifier "$bundle_id" \
    --channel development --profile "$profile" --version 1.0.1 --number 101 \
    --output out/ios-101
app=out/ios-101/Ludus.xcarchive/Products/Applications/ludus_mobile.app
xcrun devicectl device install app --device "$device" "$app"
xcrun devicectl device process launch --device "$device" "$bundle_id"
```

The command signs a copy, verifies its signature, matches the arm64 UUID to
the archive dSYM, resolves `main` with `atos` and packages the app in
`Ludus.ipa`. Use `--channel ad-hoc` with a distribution profile covering the
test devices. For TestFlight and App Store validation use `--channel app-store`,
an explicit App Store distribution profile and `--icons path/to/Assets.xcassets`
containing the approved AppIcon set. A development profile cannot qualify
either distribution channel.

On each physical device, choose an unused test ID and check absence with
`xcrun devicectl device info apps --device "$device" --bundle-id "$bundle_id"`.
Install the first build and check its version and build number with the same
command. Play, collect and save, then [copy the trace](#qualify-on-physical-devices)
before relaunching. Keep the same ID and team, increment the version and build
and install over the old app. Check the installed version and verify a cold
launch loads the acknowledged score. With development access also compare
`Library/Application Support/mobile-play.save` byte for byte. Preserve any
needed data first. Uninstall only the disposable fixture with
`xcrun devicectl device uninstall app --device "$device" "$bundle_id"`, confirm
absence and verify a fresh install starts a new game.

#### Sign the Android APK and app bundle

For the rehearsal, use two disposable PKCS12 keystores with the same alias
and a password supplied privately through `LUDUS_KEYSTORE_PASSWORD`. Use the
same password for the key and its store. The following example creates both
outside the release directories. Use a fresh private directory and test
identities only.

```bash
umask 077
keys=$(mktemp -d)
export LUDUS_KEYSTORE_PASSWORD=$(openssl rand -hex 24)
for signer in original unrelated; do
    keytool -genkeypair -keystore "$keys/$signer.p12" -alias fixture -keyalg RSA \
        -storepass:env LUDUS_KEYSTORE_PASSWORD -dname "CN=Ludus M6 $signer"
done
stage_fixture() {
    python3 scripts/python/mobile_distribution.py android \
        --identifier org.ludus.mobile.smoke.m6 --alias fixture --keystore "$keys/$1.p12" \
        --version "$2" --number "$3" --output "out/$1-$3"
}
stage_fixture original 1.0.1 101
stage_fixture unrelated 1.0.2 102
stage_fixture original 1.0.2 102
unset LUDUS_KEYSTORE_PASSWORD
```

The pinned plugin reads the bundle's base manifest. The packager verifies the
APK signature, version, target SDK, alignment and GameActivity closure and
checks the AAB signature against the chosen key. It compares both packaged
libraries to the pinned NDK's strip output, matches the AAB debug files to
`native-debug-symbols.zip` and resolves `android_main` with the matching ELF
build ID. The Mobile Release job runs this path with a one-use key and discards
the signed outputs. M5 replay continues to use its own artifact.

#### Rehearse a rejected Android upgrade

Use the inventoried Galaxy with USB debugging authorized. The checker requires
an explicit ADB serial, refuses an existing fixture and **uninstalls the test
package and its data on success**. Keep the device unlocked. At the prompt,
hold the left arrow to the pad, collect once and tap Save. Allow the checker
to relaunch without further input.

```bash
python3 scripts/python/mobile_upgrade.py --device "$serial" --output out/upgrade.json \
    out/original-101/Ludus.apk out/unrelated-102/Ludus.apk out/original-102/Ludus.apk
```

Both updates must have the same payload. The unrelated key has no rotation
lineage. Only `INSTALL_FAILED_UPDATE_INCOMPATIBLE` counts as the expected
[signer rejection](https://developer.android.com/google/play/app-updates).
After each attempt the checker verifies the installed version and base APK
digest and checks a cold process reads the saved score. Retain the JSON with
the three release records, including both fixture certificate fingerprints.
Inspect failures before removing an installation. Discard the disposable keys
after testing. An emulator run exercises the procedure separately.

#### Record store decisions separately

Before each submission recheck [Apple's minimum requirements](https://developer.apple.com/support/upcoming-requirements/),
[Google Play's target SDK](https://developer.android.com/google/play/requirements/target-sdk)
and [16 KB page compatibility](https://developer.android.com/guide/practices/page-sizes).
The December 2026 check covers Xcode and iOS SDK 26 or later, deployment
target 17 and Android target API 36. Review icons, privacy declarations,
required-reason APIs, licenses, content rating and export compliance for the
actual app. Keep disposable IDs and keys out of store submissions.

Only with explicit authorization, validate the distribution archive in
Xcode Organizer and submit to App Store Connect for TestFlight processing
and review. For Play, stage a separate AAB with the registered upload key,
check the Play App Signing certificate and test the Play-delivered update
on an internal track. Record the store, track, application ID, version,
build, submitted digest, decision date, console evidence link and accepted
or rejected result on [#1235](https://github.com/The-Ludus-Project/Ludus/issues/1235).
Record beta processing and store review separately. Keep store acceptance
pending until each store explicitly accepts that build. Publication requires
separate approval.

### Check the installed mobile SDK

Build the full preset and install to a separate prefix for each target and
flavor. The mobile SDK contains the selected static modules. The native app
adapters and the private graphics fixture stay in the source tree. The consumer
uses no offline shaders. Setup tracks the NDK shader compiler or the Xcode
Metal tools so moving or replacing them invalidates the setup stamp.

```bash
preset=android-clang-release
cmake --preset "$preset" -DLUDUS_MOBILE_PLAYABLE=ON
cmake --build --preset "$preset"
cmake --install "out/build/$preset"
./scripts/mobile-sdk "$preset" --repair
./scripts/mobile-sdk "$preset"
LUDUS_MOBILE_DEVICE="$device" ./scripts/mobile-sdk "$preset" --device
```

Repeat for Debug, Development and Release on Android and iOS. Explicit repair
stages the consumer in `out/mobile-consumer`. Pass `--sdk` for a moved install
and `--source` for a separate copy of the consumer. Setup shares the CLI and
Editor preset owner and CMake checks. It preserves custom presets and unrelated
IDE settings. A plain check reads the setup without configuring or downloading.
Repair refreshes the selected cache and builds. Only `--device` runs CTest.
Physical iOS requires a signed app. Use the simulator preset for bare executables.
This fixture does not enable mobile export for arbitrary Editor projects.

### Record the sustained workload

For Android, cold-launch the qualification package with
`adb -d shell am start -W -n org.ludus.mobile.smoke.m5.ci/org.ludus.mobile.SmokeActivity --ez ludusMeasure true`.
Add `--ez ludusTwoImages true` for the second FIFO request. For a separate
cadence trial use `--ez ludusDisplayPacing true` with measurement enabled.
The control polls for up to 16 ms after frame work. The trial requests a
single native Choreographer wake per active frame. Check for `pacing` with
`detail=display`. A missing callback source or a 100 ms display timeout
returns to polling and emits `poll` or `timeout-poll`. Keep the Vulkan FIFO,
presentation fences, content and display settings fixed across trials. Record
`LudusM2` events for one process. In `cpu`, the four values are submission ID,
draw-list preparation, command recording including pool and fence resets, and
queue submission. In `work`, they are submission ID, pre-record processing
including acquisition and fence polling, emitted draws, and monotonic submission
time. Preparation and pre-record processing accumulate across polling attempts.
The latter includes geometry and setup work and excludes the looper sleep.
The `gpu` record pairs submission ID with elapsed time from top to bottom of
the graphics command buffer after its fence completes. Durations are nanoseconds.
No timestamp support yields missing samples. Measure actual presentation with
SurfaceFlinger on the matching SurfaceView, retaining the refresh period and
deduplicating overlapping snapshots by actual presentation timestamp.

On Apple, launch the signed app with `-LudusQualify YES` and optionally
`-LudusHalfExtent YES` to halve drawable dimensions and input scale together.
Pull `Documents/ludus-m3.log` before relaunch. Compact `M5` rows contain event,
surface generation, drawable generation and four integers. The first two
`display` values are submission ID and actual presentation timestamp. For
`gpu` they are submission ID and GPU elapsed time, followed by draw count.
Zero GPU time indicates a missing measurement. The simulator lacks Metal
presentation timestamps and reports `display-unavailable`. Collect display
intervals on a physical device. The `cpu` values give frame
start, host update and draw duration, thermal state and simulation ticks.
All times are nanoseconds. Keep the active app visible for the run.

Once a second, the Apple fixture also records native screen bounds, brightness
in thousandths and Low Power Mode in the `screen` event. The `memory` event
records resident bytes, peak resident bytes, physical footprint and current
Metal allocation. The last two are sampled and can overlap. Do not sum them
or infer transient traffic or energy. For a bounded diagnostic run, pass
`-LudusQualifySeconds 30` to end the session after 30 seconds. Keep short
diagnostics separate from sustained evidence.

Use one uninterrupted surface per report. For Android, prefix each row of
the three SurfaceFlinger columns with its refresh period in nanoseconds.
Keep all samples, including long gaps when polling loses history. Compare
the submission count during capture with the number of observed presentations
before attributing those gaps to rendering.

```bash
python3 scripts/python/mobile_timing.py events.txt --display display.txt --fps 30
python3 scripts/python/mobile_timing.py ludus-m3.log --fps 30
```

### Compare the route with a native Editor capture

On an Apple silicon Mac with the Metal tools and Qt installed, configure the
native Editor with tests and the opt-in route preview. The test calls the same
preview entry point as the Editor. It checks the loaded score, draw count,
known track color, missing pack and refusal to overwrite a capture.

```bash
build=out/build/macos-clang-development
cmake --preset macos-clang-development -DLUDUS_USE_INIT_OPTIONS=OFF \
  -DLUDUS_BUILD_EDITOR=ON -DLUDUS_BUILD_TESTS=ON -DLUDUS_EDITOR_MOBILE_PREVIEW=ON
cmake --build --preset macos-clang-development --target ludus_mobile_preview_check
"$build/apps/editor/ludus_mobile_preview_check" out/editor-route.png
```

With the same configuration, build `ludus_editor` and pass
`--preview-mobile-route "$build/apps/mobile/assets"` to the Editor executable
for the scrollable image. Append a new PNG path to capture it instead.
Use the build tree containing the compiled Metal library. The preview opens
the supplied pack using an isolated temporary save at score 2. It uses the
same route geometry, draw encoder and Metal shader as the iPad at 2420 × 1668,
scale 2. Check the PNG title and pack SHA-256 metadata before comparing.
The reference covers the initial route, including the player outline and arrow.
It omits device insets and the UIKit caption. Check legibility on the tablet.
Only the mobile app supplies frame timing evidence.

### Check the packaged driver on cold launch

Use an independent Release build for this diagnostic. It waits for readback
before normal presentation. Exclude its startup and memory figures from timing
runs. Build the native `luslc` target and use the host Slang and SPIRV-Cross
tools from shader setup. The Android example assumes the macOS development
host tree.

```bash
preset=android-clang-release
cmake --preset "$preset" -DLUDUS_MOBILE_PLAYABLE=ON -DLUDUS_MOBILE_DRIVER_CHECKS=ON \
  -DLUDUS_LUSLC="$PWD/out/build/macos-clang-development/tools/luslc/luslc" \
  -DLUDUS_SLANG_COMPILER="$PWD/out/shader-tools/slang/bin/slangc"
cmake --build --preset "$preset" --target ludus_mobile
```

For `ios-clang-release`, also pass
`-DLUDUS_SPIRV_CROSS="$PWD/out/shader-tools/spirv-cross/bin/spirv-cross"`.
Use the [playable packaging instructions](#build-the-playable-fixture) with
the Release outputs. Record the installed package digest. Collect one process
log per cold launch, preserving the driver, OS build and device identity.
Run `python3 scripts/python/mobile_driver.py cold-1.log cold-2.log cold-3.log`.
Repeat with `-DLUDUS_MOBILE_DRIVER_CHECKS=OFF` before timing the game.

The host compiler stages the original and variant material callbacks from
the renderer pixel suite with a minimal material binding. Each draws a
full-screen triangle to a 4 × 4 RGBA8 target. The third case writes 16
unsigned words with wrapping arithmetic and bounded shifts. Each device
compares all 64 bytes of each result to host-generated values. A mismatch
retains all words in row-major order, with index, actual and expected word
in the first three fields of `driver-word`. A pass requires all three matches
and the first playable presentation. Preserve incomplete logs and check
platform crash reports before attributing a missing result to a driver crash.
These checks cover the private fixture pipelines. General-purpose renderer
and Luau profiles still require their own runtime evidence.

### Evaluate a device profile

Choose measurable frame-time, peak-memory, startup and package-size budgets at
M0/M3; record resolution, scene, refresh setting and build flavor. At M5 run
repeatable sustained workloads (initial protocol: at least 20 minutes per
device), reporting p50/p95/p99 frame times, memory growth, thermal conditions and
audio/input interruptions. The protocol is an acceptance proposal, not a claim
these powerful devices represent low-end phones. Do not mandate desktop compute,
ray or optional RHI features on the mobile minimum profile.

For the Galaxy run, measure actual display intervals from the game's surface
using [SurfaceFlinger timing](https://developer.android.com/games/optimize/vitals/slow-session)
or supported [Vulkan presentation timing](https://developer.android.com/games/develop/vulkan/frame-pacing-extensions).
Record CPU/GPU work timings alongside the display intervals. On the same package,
scene replay and refresh setting, compare two- and three-image FIFO requests
when both are supported and yield different actual image counts. Report
frame-interval tails, missed target intervals and memory cost. If the comparison
is unavailable, record why. Where available, use Samsung's
[GPUWatch](https://developer.samsung.com/galaxy-gamedev/gpuwatch.html) in a
separate diagnostic run so the overlay is absent from the budget measurements.

In the sustained Galaxy Release run, record emitted draw commands and CPU
times for renderer preparation, Vulkan command recording, and queue submission.
Report acquire and wait time separately, alongside GPU elapsed time and actual
display intervals. If command recording contributes to a repeatable budget
miss, compare the serial baseline with an equivalent indexed-instanced variant
where the scene has compatible repeated opaque geometry. Hold the camera
replay, resolution, visible geometry, and material settings fixed. Verify
matching output and compare draw counts, CPU and GPU timing tails, and missed
display intervals. Record missing timing coverage and any instrumentation cost.
If recording remains a bottleneck, use the trace to scope the
[serial versus worker recording comparison](../architecture/rhi-gdi.md#schedule-comparison-for-r15).
Thanks to Max Röhrbein-Kling and Johannes Kuhlmann for isolating CPU draw
emission in [*Bringing Galaxy on Fire 3 to Vulkan: Stats & Summary*, “Some Numbers”](https://www.gamedeveloper.com/programming/bringing-galaxy-on-fire-3-to-vulkan-stats-summary).

Record [Android thermal status or headroom](https://developer.android.com/games/optimize/adpf/thermal)
where available, including the initial state and changes during the run. Mark
unavailable telemetry explicitly and retain a fixed-quality run. Revisit
[Android Frame Pacing](https://developer.android.com/games/sdk/frame-pacing)
if display intervals miss the budget while frame work fits it. Consider app-owned
quality or frame-rate adaptation if repeatable thermal throttling causes the
packaged scene to miss the sustained budget. Compare any candidate against the
baseline in the standalone Release app.

Qualify shader output per GPU driver, not only per device model. The host cooks
the shaders, but each phone's driver compiles them again when it creates
pipelines. A driver update can therefore break a cooked shader that worked
before, even on the same GPU. In the packaged Release app on each admitted
device, draw the
[equivalent LUSL raster shaders](https://github.com/The-Ludus-Project/Ludus/issues/1634)
and run one integer compute case with defined wrapping and shifts. Compare every
output byte with the expected bytes computed on the host. Repeat the run across
cold launches, because one shader can crash on some runs and draw a wrong image
on others. Classify each run as matching, wrong output, compile or pipeline
failure, or crash or device loss. Retain mismatching images. Record the model,
OS build, GPU, and the Vulkan driver version from the M2 `driver` record, or the
OS build on Apple devices. When a device's driver version changes, run the check
again before keeping that device's profile admitted. If one driver fails a
shader that the other devices draw correctly, record the device, driver version,
shader and outcome before considering a workaround for that driver. Thanks to
Alastair F. Donaldson for showing such driver-update regressions on Adreno 530 and 540
phones in [*Google and Qualcomm: Pixel-Perfect?*](https://medium.com/@afd_icl/google-and-qualcomm-pixel-perfect-e8ecefaf5968)
(GraphicsFuzz, January 2018). The method comes from Donaldson, Evrard, Lascu
and Thomson, [*Automated Testing of Graphics Shader Compilers*](https://doi.org/10.1145/3133917)
(OOPSLA 2017).

Build warning-clean target libraries and an installed-SDK consumer in Debug,
Development and Release. Run reference format/tidy, portable unit tests and
available target sanitizer tests. Document exact sanitizer/tool limitations;
simulator or desktop tests do not replace physical-device acceptance. CI should
build target artifacts and portable tests; an explicit device-run result remains
required where unattended device testing is unavailable.

Use the selected CMake to list configure/build/test presets. Verify SDK/compiler,
Ninja, host shader tools and IDE preset mode through the shared CLI/Editor setup
workflow. Loading/checking is read-only; explicit repair preserves custom
presets/settings, regenerates owned ignored settings and refreshes stale caches.
Test fresh clone, missing presets, moved SDK/toolchain and repeated repair, then
perform a real configure/build/device test before reporting repaired setup.

Android qualification includes native library and APK alignment, dependencies,
and 16 KB page-size runtime evidence in an appropriate emulator or device;
the Galaxy alone may not offer that configuration. Pin compatible NDK/build
tools after testing. Store-policy requirements are rechecked when M6 begins.
Apple device signing and distribution use separate configurations; keep private
keys, provisioning material and developer identities out of public docs.

M5 admits only named, evidenced runtime profiles and updates the existing
capability/status pages, behavior admission and package validation in the same
implementation change. M6 adds signed distribution, clean install/upgrade,
symbolication and store compliance; development installation is not distribution
acceptance. Deferred features remain visible after a platform is admitted.

## Running the M0 probes

### Prepare the Apple tools

On the Mac, `./init.sh --with-ios` prepares Xcode, the iOS SDKs and device
tools, then runs the Apple toolchain probe against the selected Xcode and Clang.
The probe tests the selected Xcode and SDKs at the iOS 17.0 deployment target.
The [toolchain policy](#toolchain-policy-proposal) records the M0 reference
versions. See
[One-command onboarding](building.md#one-command-onboarding) for setup options
and failure reporting. To repeat the check independently, run
`./scripts/mobile-probe apple-toolchain`. Run
`./scripts/mobile-probe apple-signing` after configuring local development signing
in Xcode. The signing probe can report `canSignProbeApp: unknown` for an
app-specific development profile. Check that the signed bundle embeds a current
development profile that allows both devices and that `codesign --verify --strict`
passes on the bundle.

### Prepare the Android tools

On macOS or Linux x64, run `./init.sh`, select **Install Android SDK and NDK**
under **Targets**, then choose **Initialize**. The setup window displays Google's
SDK agreement for review before installation. From a terminal, use
`./init.sh --cli --with-android` alongside native setup, or install just the
Android tools on an initialized checkout:

```bash
./init.sh --cli --android-only
```

For unattended setup after reviewing the pinned agreement, pass
`--accept-android-sdk-license`. Setup prepares the pinned command-line tools,
SDK platform, build-tools, NDK and Java under `out/host-tools`. Platform-tools
(including ADB) must meet the minimum in `config/android_toolchain.json`.

Setup checks the checkout first. For each missing or incompatible SDK package,
it looks in `ANDROID_HOME`, `ANDROID_SDK_ROOT`, and Android Studio's default
SDK paths (`~/Library/Android/sdk` on macOS, `~/Android/Sdk` on Linux). It
copies compatible packages into the checkout and downloads the rest. The source
SDK stays intact and subsequent Android Studio updates are independent. Local
copies still need disk space, especially the NDK. The pinned JDK and this
checkout's SDK license acceptance are handled by Ludus setup.

The mobile presets and probes prefer the checkout-local tools. If no managed
tools are available, they can use the SDK from `ANDROID_HOME` or
`ANDROID_SDK_ROOT`. A preset requires the pinned NDK revision, even with a
`LUDUS_ANDROID_NDK` CMake override. To compare an alternate NDK explicitly, run
`./scripts/mobile-probe android-toolchain --ndk <path>`.

On the phone, enable USB debugging in Developer options, connect it by USB
while unlocked and approve the Mac's debugging key. If ADB still shows no
device after reconnecting, check whether Samsung Auto Blocker is preventing USB
debugging. See [Android device setup](https://developer.android.com/studio/run/device)
and [Samsung Auto Blocker](https://www.samsung.com/ca/support/mobile-devices/protect-your-samsung-galaxy-with-auto-blocker/).

### Collect the evidence

Run the M0 probes after both toolchains are ready.

```bash
./scripts/mobile-probe all
```

Run one probe with `apple-toolchain`, `apple-signing`, `android-toolchain`,
`android-signing` or `devices` instead of `all`. Each writes
`out/mobile-probes/<probe>.json` (ignored by Git). The record keeps versions,
statuses and yes/no answers only. Serial numbers, signing identity names, team IDs,
device identifiers and machine paths never reach it: values are collected from a
fixed list of fields, rewritten, and the probe refuses to write a record that
still holds a private token. Review a record before linking it from the tracker.

- **Exit status.** `0` passed, `1` failed (a compile, link or alignment check
  failed; the record names the step), `3` not-installed (Xcode, an SDK, the NDK,
  `adb` or the pinned Clang is missing, with what to install), `4` blocked (the
  tools work, but signing material or a connected device is missing).
- **Compiler.** The probes use the pinned upstream Clang (`out/host-tools`, then
  Homebrew `llvm@23`, or `--clang` / `LUDUS_MOBILE_CLANG`) and reject another
  major. They compile `tools/mobile-probe/probe_cxx23.cpp` (it includes the real
  Band 0 headers), `probe_objcxx_arc.mm` (ARC, UIKit required) and
  `probe_jni.cpp` with the engine warning set, `-Werror` and `-fno-exceptions`.
  Apple builds use `-target` with the device and simulator SDKs and link with
  Xcode's `ld`. Android builds use the NDK sysroot and its libc++ headers with the
  pinned Clang (option A) and again with the NDK's own Clang for comparison,
  linking with 16 KB `max-page-size` and reading the `LOAD` alignment with
  `llvm-readelf -l`.
- **Compile targets.** `--ios-minimum` (default 17.0) and `--android-api`
  (default 29) override the compile target for a probe run. Each record says
  whether the value was a default.
- **Devices.** Connect the iPhone 16 Pro and 11-inch iPad Pro (M4) by USB,
  unlock them, and accept the trust prompt. Run `./scripts/mobile-probe devices`.
  The probe reads Apple devices with `devicectl` and Android devices with
  `adb`, and labels them `apple-1`, `android-1` and so on. The inventory can
  capture the Apple devices before Android is ready. For on-device app testing
  in M1, also [enable Developer Mode](https://developer.apple.com/documentation/xcode/enabling-developer-mode-on-a-device)
  and use the local development signing setup.

The mobile presets build the probes while FoundationBase still rejects iOS and
Android. List them with the selected CMake:

```bash
cmake --list-presets=configure
cmake --list-presets=build
cmake --list-presets=test
```

Configure with `cmake --preset ios-clang-development`, or one of the other names
in Target profiles. Toolchain files live in
`config/cmake/ios.cmake` and `config/cmake/android.cmake`. Without the SDK or NDK,
configure stops with a message that names what to install. Target test presets run
binaries only through `scripts/mobile-device-runner`
(`CMAKE_CROSSCOMPILING_EMULATOR`), which exits with an error until
`LUDUS_MOBILE_DEVICE` selects a device: an `adb` serial for Android devices or
emulators, a booted simulator UDID for `ios-simulator-clang-development`. Android
device presets refuse an emulator and the reverse. A bare executable cannot run on
an iPhone or iPad. For a physical Apple target, use the [signed smoke app](#build-and-run-the-m1-smoke-host). See the milestone tracker for toolchain and device evidence.

## Milestone tracker

Update a cell when its gate is met; link the implementation PR and evidence.
Use `not started`, `in progress`, `blocked: reason`, or `passed: evidence`.
Device/tool versions and logs belong in evidence, not speculative completion dates.

| Gate | Shared | iPhone 16 Pro | iPad Pro M4 | Galaxy Flip |
| --- | --- | --- | --- | --- |
| M0 | passed: [upstream LLVM 23 toolchain policy](#toolchain-policy-proposal), [#1229](https://github.com/The-Ludus-Project/Ludus/issues/1229) | passed: [inventory and provisioning](#apple-m0-evidence) | passed: [inventory and provisioning](#apple-m0-evidence) | passed: [Android M0 evidence](#android-m0-evidence) |
| M1 | Passed · [implementation PR](https://github.com/The-Ludus-Project/Ludus/pull/2658), [all six records](https://github.com/The-Ludus-Project/Ludus/issues/1230#issuecomment-7357673599) | Passed · [healthy](https://github.com/The-Ludus-Project/Ludus/issues/1230#issuecomment-7357608663) and [control](https://github.com/The-Ludus-Project/Ludus/issues/1230#issuecomment-7357673599) | Passed · [healthy](https://github.com/The-Ludus-Project/Ludus/issues/1230#issuecomment-7357445190) and [control](https://github.com/The-Ludus-Project/Ludus/issues/1230#issuecomment-7357367019) | Passed · [healthy and control](https://github.com/The-Ludus-Project/Ludus/issues/1230#issuecomment-7329223485) |
| M2 | not started | not started | not started | not started |
| M3 | In progress · [playable fixture](#m3-make-the-same-game-playable) | Physical qualification pending | Physical qualification pending | Physical qualification pending |
| M4 | [Packaged runtime](#run-the-packaged-runtime) in progress | Physical qualification pending | Startup observed, interruption and route checks pending | Physical qualification pending |
| M5 | [SDK and Release checks](#reproduce-the-release-checks) | Sustained route measured | Two drawable sizes measured | Polling missed the bound, [display pacing comparison](https://github.com/The-Ludus-Project/Ludus/issues/1234) |
| M6 | In progress · [Signed packages and symbols](#stage-signed-releases-m6), [implementation](https://github.com/The-Ludus-Project/Ludus/pull/3628), store decisions pending | [Development-signed Release](https://github.com/The-Ludus-Project/Ludus/issues/1235#issuecomment-7782221201) upgrade with an existing save, uninstall and clean install passed | [Development-signed Release](https://github.com/The-Ludus-Project/Ludus/issues/1235#issuecomment-7759627010) upgrade, uninstall and clean install passed | [Physical signer rejection, upgrade and save preservation](https://github.com/The-Ludus-Project/Ludus/issues/1235#issuecomment-7780727694) passed, API 36 emulator passed |

The [M5 physical runs](https://github.com/The-Ludus-Project/Ludus/pull/3594)
cover the static route on these specific OS and device combinations. The
[qualification record](https://github.com/The-Ludus-Project/Ludus/issues/1234)
tracks package identities and the display pacing and shader checks. This
evidence does not establish minimum OS support or general runtime admission.

### Apple M0 evidence

On 2026-12-01, upstream Clang 23.1.3 compiled the C++23 Foundation and ARC
Objective-C++ UIKit probes for both ARM64 iOS and ARM64 Simulator at the
deployment target of iOS 17.0. Xcode 27.2 (27B52) supplied both
27.2 SDKs (24B8118), `ld` 27106.1 and the libc++ link stubs. Compilation used
the upstream toolchain's libc++ headers. Both Development presets configured
and built the probes with CMake 3.29.6 and Ninja.

Xcode reported the physical iPhone 16 Pro (`iPhone17,1`) and 11-inch iPad Pro
(M4, `iPad16,3`), both on 27.2.1 (24B156). The maintainer launched the temporary
Xcode signing app on both devices and observed it exit. The embedded development
profile was current and covered both devices. The same profile and its authorized
Apple Development identity signed the upstream-Clang Ludus probe, which passed
`codesign --verify --strict`. Apple page size, Metal GPU family and booting the
Ludus game host are M1 checks. The live macOS administrator prompt from
[#2197](https://github.com/The-Ludus-Project/Ludus/pull/2197) is a separate setup
verification.

### Android M0 evidence

On 2026-11-22, the Apple silicon host used SDK command-line tools 21.0,
platform-tools 37.0.3, SDK Platform 36, Build Tools 36.0.0, NDK 29.0.14206865 and
Temurin 21.0.13.1. `./scripts/mobile-probe android-toolchain` passed at the
deployment API 29. Upstream Clang and LLD 23.1.3 compiled and linked
the C++23 and JNI probes against the NDK sysroot. The NDK's Clang passed the
comparison too. Both builds produced ELF libraries whose `LOAD` segments were
aligned to 16 KiB. The Android signing probe passed using a local debug keystore.

The physical Galaxy Z Flip5 (SM-F731N) reported Android 17 (API 37), arm64-v8a,
4 KiB memory pages and Adreno 740 with Vulkan 1.3.128. Its inventory advertised
`VK_KHR_android_surface` and `VK_EXT_swapchain_maintenance1`. The
`android-clang-development` preset built with upstream Clang 23, and CTest
passed `ludus_mobile_probe_runner` on the phone over USB. The 16 KiB runtime
check and the GameActivity/Vulkan presentation path remain later acceptance
gates.

## Subsystem port ledger

Initial coverage from the baseline audit. Track ownership by workstream until a
contributor takes a row; implementation PRs and runtime evidence are pending for
every row. Status applies to the proposed mobile profiles only. Expand a cell
with a blocker, PR and evidence link as work progresses, using the checklist's
record format. `reuse candidate` still requires target compilation and testing.

| Subsystem | Workstream owner | Apple status | Android status | Next action / gate |
| --- | --- | --- | --- | --- |
| Target identity | Shared | reuse candidate | reuse candidate | Real SDK/ABI probes, M0 |
| Toolchain/dependencies | Shared with both tracks | M0 toolchain passed | M0 toolchain passed | Apply the [toolchain policy](#toolchain-policy-proposal) to the M1 target dependency profiles |
| FoundationBase runtime | Both platform tracks | needs port | needs port | Replace rejection with explicit target runtime, M1 |
| Memory/containers | Shared | unreviewed | unreviewed | Alignment/allocation/atomics tests, M1/M4 |
| Time/threading | Shared | unreviewed | unreviewed | Suspend/resume policy in the [lifecycle contract](../architecture/mobile-application-lifecycle.md#frame-scheduling-and-time); target clock/jobs, M1/M4 |
| Logging/profiling | Both platform tracks | unreviewed | unreviewed | Device sinks and emergency diagnostics, M1 |
| Filesystem | Shared contract, both adapters | needs port | needs port | Bundle/package mounts and durable saves, M3 |
| Platform/host | Both platform tracks | needs port | needs port | Implement the [lifecycle contract](../architecture/mobile-application-lifecycle.md) in UIKit/GameActivity, M1/M2 |
| Input | Shared reducer, both adapters | needs port | needs port | Implement the [touch contract](../architecture/touch-input.md), M3 |
| RHI | Both platform tracks | needs port | needs port | Remove AppKit coupling/add Android surface, M2 |
| Renderer/graph | Shared | reuse candidate | reuse candidate | Mobile variants and same scene, M3/M5 |
| Text/localization/UI | Shared with both tracks | unreviewed | unreviewed | Scale/insets and target dependencies, M3/M4 |
| Content/resources | Shared | unreviewed | unreviewed | Cook/load closure and pressure handling, M3/M4 |
| Runtime/game host | Shared with both tracks | needs port | needs port | Static host/deployment path, M1/M3 |
| Behavior/scripting | Shared | SDK, player and sanitizers on device | SDK, player and sanitizers on device | Qualified in [S6](../architecture/behavior-s6.md#mobile-device-qualification) |
| Gameplay/physics | Shared | unreviewed | unreviewed | Scoped fixtures and resume ticks, M4 |
| Audio | Both platform tracks | unreviewed | unreviewed | Existing dependency/session/route probes, M4 |
| Networking | Shared with both tracks | unreviewed | unreviewed | Define required sample scope, reconnect tests, M4 |
| SDK/projects/editor tools | Shared | needs port | needs port | Target presets, export and setup repair, M5 |
| Packaging/distribution | Both platform tracks | needs port | needs port | Development bundle/APK, M1; distribution, M6 |
| CI/documentation | Shared | needs port | needs port | Cross builds, device evidence and support matrix, M5 |

First implementation slices: M0 contracts/toolchain qualification, M1 Apple
boot and M1 Android boot. Each platform's M2 rendering slice depends on its own
M1 plus the shared surface contract. M3 depends on its own M2 and shared input,
storage and content work. This permits simultaneous progress with small PRs.

## Sources and related contracts

Thanks to Apple, [Managing your app's life cycle](https://developer.apple.com/documentation/uikit/managing-your-app-s-life-cycle),
for the scene/application lifecycle distinction informing the proposed UIKit
host. Thanks to Google, [GameActivity](https://developer.android.com/games/agdk/game-activity),
for the native loop, input and framework integration model, and
[Support 16 KB page sizes](https://developer.android.com/guide/practices/page-sizes),
for native binary/package and page-size validation requirements. These sources
inform the plan; no upstream implementation code was copied. Implementation
slices must preserve attribution beside code informed by these sources.

Existing owners: [target detection](../architecture/platform-detection.md),
[macOS Platform](../architecture/macos-platform.md),
[RHI contracts](../architecture/rhi-gdi.md),
[filesystem](../architecture/filesystem.md),
[audio](../architecture/audio-authoring.md),
[project setup](project-sdk-workflow.md), and
[packaging](game-packaging-publishing.md).
