# Ludus game projects and shared engine SDKs

Game projects own their application code and link a selected Ludus SDK.
Several projects can share an installation without building the engine in
each game. The CLI and Editor share project operations.

Use the [project guide](../development/project-sdk-workflow.md) for commands
and the [evidence ledger](../development/project-sdk-workflow-evidence.md)
for validation scope. The original delivery plan is in
[`requirements.md`](../../.kiro/specs/project-sdk-workflow/requirements.md),
[`design.md`](../../.kiro/specs/project-sdk-workflow/design.md) and
[`tasks.md`](../../.kiro/specs/project-sdk-workflow/tasks.md), with the
[Kiro prompts](project-sdk-workflow-kiro-handoff.md) for that work.
The [proposed recovery contracts](#proposed-recovery-contracts) below
identify remaining gaps.

## What exists today

The installed Python CLI creates version-2 projects, installs SDK archives,
manages a shared store and configures, builds and runs games without Qt.
The [native Editor](../development/editor-workspace.md#create-initialize-repair-and-update-projects)
also creates projects and offers engine selection, Check Setup and Repair
Project Setup. Preparing an engine from source or verifying setup with
`--tools` requires a trusted checkout. Ordinary game builds against an
installed SDK need the consumer toolchain and no engine checkout.

The installed CMake package exports `Ludus::` targets and generated policy
headers. `tests/sdk_consumer` and generated games exercise the external
`find_package(Ludus CONFIG REQUIRED)` boundary. Relocation evidence applies
to the tested platform and components. The [Ludus-Sandbox conversion](../development/project-sdk-workflow.md#ludus-sandbox-conversion-follow-up)
is separate work in that repository.

## The application relationship

| Owner | Responsibility |
| --- | --- |
| Runtime SDK | Public engine API, libraries, policy headers, link dependencies |
| Host tools | SDK store, project templates, build/run orchestration |
| Optional Editor | Project management, setup, content authoring and preview |
| Game | Source, assets, CMake targets, launch settings, engine requirement |

A game never depends on Qt or Editor internals. Build definitions remain ordinary
CMake. Portable project intent lives in a versioned descriptor. A resolved lock
identifies exact engine packages. Local machine paths live in ignored settings.
SDK installation and engine version changes are explicit operations.

## Engine development and game development

Configure, Build and Run resolve the requested profile using the command's
`--sdk` first, then the saved local override, then the exact locked release
in the store. They never fetch or build the engine. A missing release with
no override requires explicit setup. A local override leaves the lock intact.

An engine developer can rebuild a mutable install in place or publish a
snapshot in the [shared store](../development/project-sdk-workflow.md#install-an-sdk).
`project create` with `--tools` and no explicit engine or prefix can prepare and
publish the checkout's engine. An explicit `--sdk` selects the named prefix.
`project engine --to-store` copies a selected install into the store.

Ordinary Run launches a separate game executable. [Live reload](project-live-reload.md)
defines its own host and module boundary.

## New Project and headless use

Creation stages the project before publishing to an absent destination.
Generated game files become user-owned. Later template versions leave the
game's source alone. Open and Check Setup inspect local settings without
installing an engine. Explicit repair merges tool-owned presets, checks
the compiler, build and shader tools and IDE selection, then runs configure,
build and tests. A verified setup is specific to its profile.

CLI and Editor operations share cooperative build-tree locks. Direct CMake
invocations fall outside those locks. Run uses the CMake File API to locate
the executable after a successful build.

The CLI must work without Qt or a display. A windowed game's runtime still needs
its documented display/GPU environment. Headless tooling and headless runtime
are separate capabilities.

## Platform and release boundaries {#delivery-order-and-limits}

Linux x64 and macOS use upstream Clang 23 and single-config Ninja with
Debug, Development and Release SDKs. [Windows MSVC projects](../development/project-sdk-workflow.md#windows-msvc-projects)
also distinguish Profile from Development even when both use
`RelWithDebInfo`. [Browser releases](../development/editor-game-releases.md)
use a separate web toolchain. [Native packaging](../development/game-packaging-publishing.md)
defines the payload, target-specific requirements and verification for each
supported release workflow.

## macOS native project tooling

The installed CLI and shared setup backend accept macOS version-2 native profiles
for Debug, Development and Release. Target selection distinguishes
`arm64-apple-darwin` from `x86_64-apple-darwin`. Incompatible architecture, flavor,
engine version, components or libc++ runtime identity fail before configuration.
Ordinary operations probe the compiler selected in the owned local preset.
Explicit SDK preparation also bundles static
FreeType/HarfBuzz dependencies, so a relocated SDK can link Text without Conan.

Setup records managed sysroot/libc++ paths and their resolved destinations,
architecture and manifest deployment baseline in ignored settings. Read-only
inspection compares those inputs and existing caches. Explicit repair refreshes
owned presets and runs real configure/build/tests. Browser profiles exclude macOS
architecture, sysroot, deployment and libc++ flags. The [native Editor](../development/editor-workspace-evidence.md#native-macos-port)
supports macOS. The [CLI acceptance record](../development/project-sdk-workflow-evidence.md#macos-project-tooling-acceptance)
covers Apple silicon. Intel identity has fixture coverage and native Intel
acceptance remains pending.

## Proposed recovery contracts

The fixture observations below used `scripts/python/test_ludus_tools.py`
at `afaf9a20e`. The other risks come from review of
`scripts/python/ludus_tools/`. The proposed decisions still need verification
with the installed CLI and, where indicated, the Editor.

### One store and profile per operation

Track reference protection in [#4253](https://github.com/The-Ludus-Project/Ludus/issues/4253) and automatic selection in [#4255](https://github.com/The-Ludus-Project/Ludus/issues/4255).

**Original failures.** Creation could publish an engine to the requested store
but record project references in the default store. Separately, CLI repair
without `--sdk` resolved the missing prefix that Check Setup had just flagged.

CLI `repair` and `update` without `--sdk` now call the Editor's
`select_repair_sdk` with the requested profile and effective store.
A project using a locked release keeps resolving its digest on later runs.
Only an explicit choice or a local engine selection creates an override.
The [acceptance record](../development/project-sdk-workflow-evidence.md#automatic-cli-repair-after-an-engine-moves-4255)
covers recovery after a checkout moves.

**Decision.** Resolve the store once using `--store`, then
`LUDUS_SDK_STORE`, then `XDG_DATA_HOME` or the platform default.
Pass it and the effective profile through engine diagnosis, selection,
staged verification, final project registration and recheck. Register the
published project path for every selected store entry.

Open and Check Setup stay read-only. Explicit repair and update in either
client may prepare a replacement for a missing folder or stale engine
managed by the tooling. Preserve a valid external selection,
other profiles and the release lock. Report an incompatible external install
and require an explicit replacement.

**Acceptance.** Give the environment and `--store` different roots. Create
and repair a non-default profile. Without `--force`, verify that remove
refuses and both prune modes retain the selected snapshot until its last
selection clears. For a project pointing into a checkout, move the checkout,
follow the reported repair command, then check, configure, build and test.
Repeat in the Editor and with a valid external override.

### Recoverable archive repair

For [#4254](https://github.com/The-Ludus-Project/Ludus/issues/4254), the
archive installer treats `.ludus-corrupt` as a diagnostic. Ordinary installs
keep returning `SdkCorrupt` until an explicit
[archive repair](../development/project-sdk-workflow.md#repair-an-sdk-archive)
succeeds. Store lookup excludes marked entries even if the manifest parses.

After validating the archive and manifest, the installer takes the entry
lock, stages the replacement beside the destination and checks cancellation
one last time. It renames the old directory to `<entry>.previous`, then
renames `<entry>.staging` to the published path. The second rename commits
the repair. The path, archive digest and project reference records stay
the same. The installer finishes this switch or rolls it back before
releasing the lock.

Store listing and project SDK resolution use the same lock. After an
interruption, the next lookup or install restores `.previous` if the
published path is absent. If both exist, the published copy wins. Recovery
discards abandoned staging and never offers either temporary path as an SDK.
A rollback that fails leaves the previous directory available for another
attempt. This protocol covers process interruption on a local filesystem
with working advisory locks and same-volume renames. It cannot guarantee
durability across power loss.

### Match configured, built and packaged SDK inputs

Track configured build identity in [#4256](https://github.com/The-Ludus-Project/Ludus/issues/4256) and World Release in [#4257](https://github.com/The-Ludus-Project/Ludus/issues/4257).

For native project builds, the CLI, Editor and live Play compare the resolved
install with the build tree. A version 2 stamp in
`.cmake/.ludus-sdk-stamp.json` records the canonical SDK prefix, variant
and a digest of the relative names and contents of these installed inputs.

- `share/Ludus/LudusSdkManifest.json`
- All files under `include/`, including generated policy headers
- CMake files and static archives (`.cmake`, `.a`, `.lib`) under `lib/`,
  including bundled package exports

A repaired preset supplies its compiler, build tool and dependency search
paths. The selected SDK replaces the first search root and sets
`Ludus_DIR` for both Ninja and Visual Studio. A missing or stale cache,
a changed SDK or a legacy stamp triggers one fresh configure and a clean
build. A configure-only command leaves the clean step pending. This also
rebuilds objects when an edited header retains its original timestamp.
An unchanged CLI build reuses the configured tree, including for a locked
store install. Each project keeps its own build outputs.

The tools check the CMake cache and SDK again after building. Run holds
the tree lock through artifact selection and checks again before launch.
If a check fails, finish the SDK installation and retry the build. Never
update the install concurrently with a build. The checks observe changes
at operation boundaries and cannot detect a temporary edit restored between
checks. External dependency contents and host tool binaries are outside
the SDK digest. Run project repair after moving tools or changing those
dependencies.

The [macOS World package](../development/game-packaging-publishing.md#package-a-built-in-raster-world-on-macos)
carries the selected Release SDK through player, render script and graph
preparation. The graph cook reads shader helpers and recipes from that SDK
and host tools from the Release preset. The project default still governs
Build & Preview. See [World graph package identities](playable-world-workflow.md#play-a-world-with-its-bound-render-graph).

**Decision.** Carry one resolved SDK through each operation. Compare its
canonical prefix, profile, toolchain, public headers, exported CMake inputs
and libraries with the configured tree. Reconfigure stale trees and verify
the package CMake actually selected before accepting a stamp. Preserve
ownership through artifact selection and check for changes before launch.
Use the Release selection for SDK-owned graph helpers throughout the cook.
Validate separate host tools explicitly, record their identities alongside
the SDK in package provenance and recheck inputs before publication.

**Acceptance.** Move an identical SDK and remove the old prefix, switch
SDKs after Ninja repair, and edit only a public header. Verify the CMake
cache and the resulting executable in each case. Change inputs during
build and require Run to refuse launch. Package a bound World with Release
B in an explicit store while Development A differs, then with A absent.
Verify that the cook used B's helpers and that B's player runs after
relocating the package. A change during cook must stop publication and
leave the previous package usable.
