# Independent Ludus game projects and shared SDKs — user guide

This guide covers installing the host tools, installing and overriding/refreshing
SDKs, project creation and migration, building with the CLI (and the Editor),
direct CMake use, recovery and the current compatibility limits. It documents the
workflow implemented by `.kiro/specs/project-sdk-workflow`.

On macOS, **New Project** and **Repair Project Setup** reuse the Apple SDK
prepared in that engine checkout whenever they prepare the editor's engine,
including automatic preparation of a missing or stale engine installation. An
unrelated `SDKROOT` inherited by the GUI does not replace it. If no prepared SDK
exists, init tests installed SDKs automatically. Running `./init.sh` yourself
continues to honor an explicit shell `SDKROOT` override.

> Native project tooling supports **Linux x64** and **macOS** with pinned
> upstream Clang 23, single-config Ninja, and Debug/Development/Release SDK
> identities. Ubuntu 24.04 is the Linux CI baseline. The installed macOS CLI
> has native Apple silicon acceptance. Intel identity and architecture selection
> have unit-test coverage, with native Intel acceptance pending.
> [Windows MSVC project setup](#windows-msvc-projects) covers four SDK flavors,
> the [runtime SDK](#windows-runtime-sdk), and
> [VS Code and Visual Studio](#vs-code-and-visual-studio-on-windows) workflows.
> See the guides for [World authoring](editor-workspace.md#world-renderer-and-camera-preview),
> [native live editing](project-live-reload.md) and [browser releases](editor-game-releases.md)
> for their setup and validation coverage.

## Prerequisites

**Host tools** (the `ludus` CLI): Python ≥ 3.10. No Qt, no engine checkout.

**Building a generated game** additionally needs the documented toolchain for a
Ludus SDK: CMake 3.29.6, Ninja 1.11.1, and upstream Clang 23. Linux uses LLD 23;
macOS uses the prepared Apple SDK and Clang 23 libc++ headers with the deployment
baseline recorded in the SDK manifest (currently macOS 14.0). For shaders, use
the pinned Slang compiler (`config/shader_toolchain.json`): macOS emits Metal
source; Linux and browser SPIR-V paths also require `spirv-val`. A
windowed game also needs its runtime display/GPU environment (Metal on macOS,
a Vulkan loader and driver on Linux); headless *tooling* does not imply a windowed game runs without a
compositor/GPU.

## Install the host tools

```bash
python3 -m venv out/ludus-cli-venv
out/ludus-cli-venv/bin/python -m pip install ./scripts/python
out/ludus-cli-venv/bin/ludus --help
```

Activate that venv, or use its `bin/ludus` path explicitly for the commands below.
The installed `ludus` launcher locates its own packaged modules; it does not need
a Ludus source checkout.

## Install an SDK

```bash
# From a local archive (checksum optional but recommended):
ludus sdk install --archive ludus-sdk-development.tar.gz --digest <sha256>

# From a publisher release catalog:
ludus sdk install --version 0.1.0 --target linux-x64 --flavor development \
    --catalog https-or-local-catalog.json

ludus sdk list
```

SDKs install into a shared user store (Linux default `~/.local/share/ludus`;
macOS default `~/Library/Application Support/Ludus`). `--store`,
`LUDUS_SDK_STORE`, and `XDG_DATA_HOME` retain explicit location precedence. Each SDK directory is immutable
and content-addressed, so several projects share one copy. Installation validates
archive bounds and containment, the payload digest and the manifest identity
before publishing the complete SDK by rename.

Engines that the tooling builds from its checkout for a project (New Project,
**Use this editor's engine**, automatic repair) enter the same store. The
installed tree is digested, copied to a staging folder, digested again and
renamed into place, so a rebuild that runs during the copy fails the publish
instead of producing a mixed SDK. Each entry records where it came from in
`.ludus-origin.json`. Publishing identical contents reuses the existing entry.

The store records which projects select each entry (`references/`).
`ludus sdk remove --digest <sha256>` refuses to delete an entry that a project's
`.ludus/local.json` still selects and names those projects; select another
engine for them first, or pass `--force`. Nothing removes store entries
automatically.

Each command resolves its store once, from `--store`, then `LUDUS_SDK_STORE`,
then the user data directory, and uses it for the whole operation. `ludus --store
<dir> project create` records the finished project in `<dir>`, and `check`,
`repair`, `update` and `engine` read and update the same records when you pass the
same `--store`. The Editor has no store option and uses `LUDUS_SDK_STORE` or the user
data directory.

When a store has no record for a project that uses one of its engines, **Check
Setup** (`ludus project check`) warns and names the command that records it.
Projects created with `--store` by earlier versions have this gap; `ludus --store
<dir> project repair` closes it as well. Creation and `project engine` print the
same warning when the store cannot be written: the project keeps its engine, but
prune cannot see it until the command succeeds.

### Repair an SDK archive

If installation reports `SdkCorrupt`, repeat the original install command
with `--repair` and the same store, archive and expected digest. For example,

```bash
ludus sdk install --archive ludus-sdk-development.tar.gz --digest <sha256> --repair
ludus sdk list
```

Ordinary retries leave a marked SDK untouched. A failed repair preserves
the previous copy, including any corruption marker. A successful repair
keeps the published path and existing project references. After an
interruption, `ludus sdk list` runs
[recovery](../architecture/project-sdk-workflow.md#recoverable-archive-repair)
under the entry lock. Leave the temporary directories in place for recovery.

Close builds and other programs using the SDK before repair. Replacing a
nonempty directory takes two renames across the supported platforms.
Ludus store readers wait for the switch, but a program opening files
directly can briefly see a missing path. Windows can refuse a rename
while files are open. Close the programs holding those files and retry.

### Remove store entries no project uses

Each new Editor engine revision publishes a new entry, and entries are never
modified, so the store grows as the Editor updates. `ludus sdk prune` lists the
entries that no project selects and the space they use, without changing
anything:

```bash
ludus sdk prune            # dry run: what would be removed and the bytes freed
ludus sdk prune --apply    # remove those entries
```

Prune keeps every entry whose project still selects it in `.ludus/local.json`
(the `references/` records) and every release SDK installed with
`ludus sdk install`: a project's committed lock selects a release by digest,
which the store cannot see. Each kept entry is listed with its reason.
`--force` removes those entries as well; projects that used them then need
**Repair Project Setup** or `ludus sdk install` again. A project recorded under
a path it no longer has (it was moved or renamed) does not count as a user, so
review the dry run first. Prune checks each entry's projects again right before
removing it, under the lock that project setup, repair and `project engine` hold
while they select an engine. An overlapping selection is therefore either kept,
or fails with `SdkNotFound` before the project changes; retry it to prepare the
engine again.

## Create a project

```bash
# Against a release (writes an exact engine requirement; the lock stays
# "unresolved" until a published release exists):
ludus project create ./MyGame --name "My Game" --template minimal --engine 0.1.0 \
    --components FoundationBase,GraphicsRhi

# Against a local SDK you built yourself (engine-developer flow). The local
# prefix is recorded ONLY in ignored .ludus/local.json; the committed lock stays
# release-oriented:
ludus project create ./MyGame --name "My Game" --template minimal --sdk /path/to/sdk-prefix
```

`--template first-person` adds a playable room and its saved Play start to the
minimal project. See
[Start a first-person project](../architecture/playable-world-workflow.md#start-a-first-person-project).

Creation is atomic and no-replace: it refuses an existing/symlink/nonempty
destination, stages the complete project, and publishes only to an absent
destination (a destination appearing mid-create is never overwritten). Generated
files are yours after creation; later template versions never overwrite your game
code. The generated `CMakeLists.txt`/`CMakePresets.json` are ordinary, editable
CMake — project metadata is not a second build language.

A native project records the platforms it targets in `ludus.platforms.json`.
Creation records this host's platform unless you pass `--platform` once per
platform. Presets for every supported platform are still generated. See
[Choose target platforms](#choose-target-platforms).

## macOS creation and setup

Prepare the trusted tooling checkout and install a complete SDK first:

```bash
./scripts/init macos-clang-development --preset-only --cli --no-system-install
./scripts/shader-probe bootstrap
./scripts/install-sdk macos-clang-development
out/host-tools/venv/bin/python -m pip install ./scripts/python
```

Create and verify a project against that SDK:

```bash
out/host-tools/venv/bin/ludus project create /path/to/MyGame --name "My Game" \
    --sdk "$PWD/out/install/macos-clang-development" --tools "$PWD"
out/host-tools/venv/bin/ludus project run /path/to/MyGame
```

`--tools` explicitly authorizes preparation/verification using that trusted
checkout. Without `--sdk`, creation selects the host's Development profile,
reuses only a current matching SDK, or explicitly prepares a separate ABI-keyed
install. It then publishes that engine into the [shared SDK store](#install-an-sdk)
and records the store entry, never `<checkout>/out/install`, in
`.ludus/local.json`. An engine already published from the checkout's revision
is reused even after `out/install` was removed. With `--sdk`, the named install
is recorded as given. Preparation bundles the dependency closure before staged game validation.
Bundled link interfaces select Apple system frameworks by name from the
consumer's SDK, preserving relocation without embedding the producer sysroot.
With `--sdk`, the project profile follows that SDK's native flavor; when combining
`--tools` with another flavor, also pass its full `--profile` name.

Minimal template version 4 includes macOS configure/build/test presets for
`macos-clang-debug`, `macos-clang-development`, and `macos-clang-release`.
macOS presets are selectable on Darwin. Each flavor requires its matching SDK;
a Development SDK is never used silently for Debug or Release. Repair verifies
the selected native flavor with real configure/build/test commands and writes
its selectable `ludus-local-<profile>` presets. Switching flavor requires its matching SDK and explicit repair:

```bash
ludus project repair /path/to/MyGame --tools /path/to/Ludus \
    --profile macos-clang-debug --sdk /path/to/debug-sdk
ludus project check /path/to/MyGame --tools /path/to/Ludus --profile macos-clang-debug
ludus project run /path/to/MyGame --profile macos-clang-debug
```

Each verified native profile retains its own ignored setup record and owned
presets. Repairing another flavor preserves those entries and the descriptor
keeps its original default profile.

Mac setup uses the matching architecture (`arm64` or `x86_64`), manifest deployment
baseline, prepared SDK sysroot, and Clang 23 libc++ headers. Machine paths live in
ignored user presets. Retargeted tool/SDK symlinks and stale macOS cache flags
require explicit repair. Native flags are excluded from browser presets. The
selected compiler's identity is checked before repair writes local settings and
before ordinary CLI operations; Apple Clang is not the reference compiler.

Existing version-2 projects keep their source, descriptors, and tracked presets.
To port a Linux project deliberately, select its macOS descriptor preset and
add the matching project-owned CMake preset (or hidden base), then run repair
with the macOS SDK. Repair does not rewrite tracked project intent. Legacy
version-1 projects still use the original Linux schema until explicit migration.

The [native Qt Editor](editor-workspace.md) supports macOS project workflows.
[macOS release packaging](game-packaging-publishing.md#macos-app-packages) creates
and verifies local ad-hoc signed game apps. Universal binaries, Developer ID
signing/notarization and native Intel acceptance remain separate follow-ups.

## Configure, build, run

```bash
ludus project configure ./MyGame --profile linux-clang-development
ludus project build     ./MyGame --profile linux-clang-development
ludus project run       ./MyGame --profile linux-clang-development   # ensures a fresh build first
```

Configure/build/run never download an SDK, refresh the lock or compile engine
sources. SDK resolution precedence is: `--sdk <prefix>` for this command → the
saved `.ludus/local.json` override → the exact locked release in the store. The
resolved identity, path and override status are printed. A failed or cancelled
build never launches an older binary. The CLI and Editor share a per-build-tree
cooperative lock, so a concurrent build of the same tree reports `Busy` rather
than corrupting it. Raw `cmake --preset …` works too (set `LUDUS_SDK_PREFIX`
yourself) but is outside the cooperative-lock guarantee.

## Continuous integration (GitHub Actions)

A project can carry a GitHub Actions workflow that builds and tests every push
to `main`, every pull request and every manual run. Add it while creating the
project, or later to an existing one:

```bash
# New project (in the Editor: tick "Add a GitHub Actions build and test workflow"):
ludus project create ./MyGame --name "My Game" --sdk /path/to/sdk-prefix \
    --ci github --tools-ref <40-character Ludus commit>

# New project that builds on Linux and Apple silicon:
ludus project create ./MyGame --name "My Game" --sdk /path/to/sdk-prefix \
    --ci github --tools-ref <40-character Ludus commit> \
    --platform linux-x64 --platform macos-arm64

# Existing project; builds the platforms in ludus.platforms.json, or without
# that file the project's preset family (macOS uses this host's architecture):
ludus project ci init ./MyGame --tools-ref <40-character Ludus commit>

# Existing project, one build job per listed platform (also recorded):
ludus project ci init ./MyGame --tools-ref <40-character Ludus commit> \
    --platform linux-x64 --platform macos-arm64
```

Setup writes `.github/workflows/ci.yml` and `config/ludus-tools-revision.txt`.
These files are yours: edit the triggers, branches and steps as the project grows.
Setup never overwrites an edited file; see
[adopt the current generated workflow](#adopt-the-current-generated-workflow)
to update an unedited one. An existing tools pin naming the same commit, for
example one written by `ludus project release init`, is reused. A pin naming a
different commit is a `Conflict`; to move it, see
[update a project to a new engine revision](#update-a-project-to-a-new-engine-revision).
The Editor pins the commit of its trusted
tooling checkout. CI checks out that exact commit from
`github.com/The-Ludus-Project/Ludus`, so the commit must be available there.

The workflow uses the project's selected native profile. For example, a project
whose descriptor selects `macos-clang-development` builds and runs CTest with a
Development SDK. If you request multiple platforms, each gets the corresponding
preset for the same build flavor. Include that selectable preset in the project
for each requested platform.

Each job chooses its SDK in this order. The **Choose the Ludus SDK source** step
logs the choice and the reason as a notice and in the job summary:

1. **Repository variables**: an archive named by the variables in the table
   below.
2. **Published SDK**: the SDK Ludus published for the pinned commit, platform
   and flavor. See [prebuilt SDKs for promoted main commits](#prebuilt-sdks-for-promoted-main-commits).
3. **Source build**: CI builds and installs the SDK for the job's profile from
   the pinned Ludus checkout. A log line such as `c1247c05 has no published Ludus
   SDK (not a promoted main commit, or its SDKs are not published yet); building
   the SDK from source` says why.

In every case, the normal project setup command configures, builds and tests the
game against the installed SDK. For a project that requires an exact SDK source
revision, use that commit as the tools pin. The SDK and game are built with the
same compiler.

Before building the SDK or game, generated CI checks the cooked scene assets for
saved `.world.json` files in the checkout. The check follows each World's imported
scene, mesh and material references through `assets/catalog.json`. It reports
missing catalog entries, missing cooked files, and mismatched artifact contents or
dependency revisions. Editor-only Worlds are checked alongside playable Worlds.
Projects that use only built-in primitives need no scene catalog for this check.

Version the catalog and referenced files under `assets/objects/` when they ship
with the project. The project template ignores the writer lock under `assets/`.
If the project intentionally generates these assets, run its cook before the
check in its workflow. Use the same asset preparation for local Editor users.

For an existing workflow, select a tooling pin that includes this command and
add the check after **Prepare pinned Ludus tooling**. CI setup preserves existing
workflow files. From the project directory, the same command checks local assets.

```bash
ludus project ci check-world-assets .
```

To reuse a prebuilt SDK, set both repository variables for the selected flavor.
The URL must be HTTPS and the SHA-256 must be lowercase hexadecimal.

| Build flavor | Archive variables |
| --- | --- |
| Debug | `LUDUS_DEBUG_SDK_URL`, `LUDUS_DEBUG_SDK_SHA256` |
| Development | `LUDUS_DEVELOPMENT_SDK_URL`, `LUDUS_DEVELOPMENT_SDK_SHA256` |
| Release | `LUDUS_RELEASE_SDK_URL`, `LUDUS_RELEASE_SDK_SHA256` |

The Release names are shared with the [release workflow](game-packaging-publishing.md).
If either variable is set, CI validates the pair and fails on incomplete or
invalid input. The archive must match the game's SDK requirements, runner and
profile, including the compiler version. For multi-platform CI, append the
platform suffix to both variables, for example
`LUDUS_DEVELOPMENT_SDK_URL_MACOS_ARM64` and
`LUDUS_DEVELOPMENT_SDK_SHA256_MACOS_ARM64`.

The workflow uses read-only repository permissions and no configured secrets.
It can download a release asset from the game repository itself using the
job's read-only token, including for private game repositories. Other archive
URLs must be publicly readable. Every download is limited to 4 GiB and verified
against its SHA-256 before installation.

### Prebuilt SDKs for promoted main commits

When a batch promotes a commit to `main`, Ludus publishes its SDKs as assets of the
release `sdk-<40-character commit>` on `github.com/The-Ludus-Project/Ludus`:
Development and Release for `linux-x64` and `macos-arm64`. Debug SDKs are not
published. [ADR 0029](../decisions/0029-prebuilt-sdks-for-main.md) records the
contract; [continuous integration](continuous-integration.md#publish-prebuilt-sdks-after-promotion)
describes the publishing workflow.

Both native publishers build the renderer with the pinned offline shader tools.
Older Linux archives, including `8c76e8cfb`, omit passes such as
[clear glass](../examples/reference-scene.md#try-clear-glass-in-the-world-viewport-and-sdk).
Published archives are immutable. To keep such a revision, build its SDK from
source with the shader tools enabled before compiling the consumer.

| Asset | Contents |
| --- | --- |
| `ludus-sdk-<platform>-<flavor>.tar.gz` | The installed SDK prefix, for `ludus sdk install --archive`. |
| `ludus-sdk-release.json` | Schema `ludus.sdk-release/1`: the commit, the SHA-256, size and SDK identity of every archive, and the LLVM archive that built each platform. |

The macOS Release SDK includes the built-in first-person player
(`PlayableWorldRaster`), so it can [package a Raster World](game-packaging-publishing.md#package-a-built-in-raster-world-on-macos).
It has no Behavior provider: a World that binds Luau still needs a Release SDK
built with `LUDUS_BUILD_BEHAVIOR=ON`. Releases published before this change have
no player. Publication stops if the player is missing.

Generated CI downloads the manifest for the pinned commit and selects the
archive for its platform and flavor. It verifies the archive's SHA-256 before
installation. A missing release or variant selects the source build. A manifest
for another commit, or one naming an unofficial compiler or an invalid digest,
fails the job.

An SDK accepts only the exact compiler version that built it. Runner images and
package sources move to each new LLVM patch release, so published SDKs are built
with an official llvm-project release archive pinned in `config/sdk_toolchain.json`.
CI installs the archive the manifest names before preparing the Ludus tooling:

- It downloads the archive (about 0.9 GB for macOS, 1.2 GB for Linux) and
  verifies its size and SHA-256.
- It caches the archive under the key `ludus-llvm-<SHA-256>` and checks it again
  on every run.
- It puts the archive first on `PATH`. On macOS it also sets `SDKROOT` and
  prepares the tooling with `--no-system-install`.

A later Homebrew or apt LLVM release therefore cannot break a project that uses a
published SDK.

The published Linux SDK is built with Wayland, so configuring a project against it
needs `wayland-client` through `pkg-config`. Generated CI installs `libwayland-dev`
and `pkg-config` before using that SDK. Install the same packages when you use a
published SDK on your own Ubuntu machine. If a CI log says `wayland-client` was
not found, [adopt the current generated workflow](#adopt-the-current-generated-workflow).

On macOS, Ludus links Apple's system libc++, so the libc++ headers must follow
the deployment target (macOS 14.0). Homebrew's headers do. The official archive's
headers do not: they call functions that only newer system libraries export, such
as `std::__1::__hash_memory` for `std::unordered_map` of pointers. With a macOS 15
SDK the link fails; with a newer SDK the binaries need that newer macOS. init.sh
therefore reads `__config_site` and, when vendor availability annotations are
off, points `out/host-tools/libcxx-include` at `out/host-tools/libcxx-availability`.
That directory links every header and replaces only `__config_site`, with the
annotations on. The SDK probe links an `unordered_map` of pointers to reject
headers that still assume a newer system library.

To use published SDKs, pin a commit that has been promoted to `main` and whose
release exists. A commit that exists only on `develop` builds from source until
it is promoted and published. Commits older than the publishing workflow have no
release: their init.sh cannot read the official LLVM's `clang-tidy` version. Repository variables still take precedence, for
example for an SDK built with project-specific options.

### Adopt the current generated workflow

Generated workflows carry a `# ludus-ci-generated sha256=` line. The hash covers
the rest of the file. `--refresh` replaces the workflow with the current
generator's output when the file is unedited:

```bash
ludus project ci init ./MyGame --tools-ref <the commit in config/ludus-tools-revision.txt> --refresh
```

`--refresh` builds the platforms recorded in `ludus.platforms.json` (see
[choose target platforms](#choose-target-platforms)); pass `--platform` only to
change them. It also recognizes the unmarked workflows that Ludus
`c1247c053` generated. It never changes the tools pin; `ludus project ci pin --refresh` moves the pin and
refreshes the workflow together (see [update a project to a new engine revision](#update-a-project-to-a-new-engine-revision)).
It never replaces an edited or unrecognized workflow; those cases are a `Conflict`. To adopt the new SDK selection in an edited
workflow, generate a workflow into a scratch project with the same options and
copy these steps into your workflow:

- **Choose the Ludus SDK source**
- **Install the published SDK's system packages** (Linux jobs only)
- **Restore the pinned LLVM archive**
- **Install the pinned LLVM**
- **Install the published … SDK**

Also add `LUDUS_INIT_OPTIONS` to **Prepare pinned Ludus tooling**, and the new `if:`
conditions to the archive and source-build steps.

### Update a project to a new engine revision

A project's local engine and its CI choose their Ludus revisions separately.
`.ludus/local.json` selects the engine for local builds, and
`config/ludus-tools-revision.txt` pins the revision that CI and the release
workflow build. When you move the project to a newer engine, move the CI pin as
well. Otherwise CI keeps building the old engine.

In the Editor, **Use this editor's engine** (see
[when the project's engine is older than the Editor](#when-the-projects-engine-is-older-than-the-editor))
selects this checkout's engine, and **Automatic** repair does the same for an
engine the tooling manages. When a repair moves the project to this checkout's
engine and the project has a CI pin or a generated workflow that builds another
revision, the Editor then asks **Move CI to This Engine?**. The dialog names
each file it changes. **Cancel** is the default and leaves CI unchanged. **Move CI pin** writes the pin and regenerates an unedited
generated workflow. It leaves an edited workflow unchanged, and the dialog says so.
The result explains whether CI will install published SDKs or build the SDK from
source.

Before you move, read what changed. The release `sdk-<commit>` lists the
edits existing projects need, then the pull requests merged since the
previous published SDK. If you skip releases, read each one in between. For
commits without a release, ask a Ludus checkout that contains both:

```bash
python3 scripts/python/sdk_release.py changes --since <current pin> --commit <new commit>
```

The edits come from `Project-Change:` lines that contributors write in their
commits, so an unrecorded change can still break a build. Build the project after
the move.

From the command line:

```bash
ludus project ci pin ./MyGame --tools-ref <40-character Ludus commit>            # move the pin only
ludus project ci pin ./MyGame --tools-ref <40-character Ludus commit> --refresh  # also adopt the current workflow
```

The command:

- **Checks publication.** It reads the release `sdk-<commit>` (see
  [prebuilt SDKs for promoted main commits](#prebuilt-sdks-for-promoted-main-commits))
  and reports which of the project's CI jobs install a published SDK.
- **Warns without refusing.** A commit with no release, for example one that
  exists only on `develop`, still becomes the pin. The warning says that CI builds
  the SDK from source until the commit is promoted and published. CI checks the
  commit out from `github.com/The-Ludus-Project/Ludus`, so it must be pushed
  there. A release the command cannot read, or one generated CI would reject, is
  also reported. `--offline` skips the check.
- **Writes the pin.** It writes `config/ludus-tools-revision.txt`, which the
  release workflow shares.
- **Moves revision checks with the pin.** A project CMake file
  (`CMakeLists.txt` or `cmake/*.cmake`) that spells the old pinned commit,
  for example in its own engine check, gets the new commit too. The dialog and
  the summary name each such file.
- **Refreshes only unedited workflows.** With `--refresh`, an unedited generated
  workflow is regenerated as `ludus project ci init --refresh` would. An edited
  workflow is a `Conflict` that changes nothing. The message tells you to rerun
  without `--refresh` and then
  [adopt the current generated workflow](#adopt-the-current-generated-workflow)
  by hand. Without `--refresh`, the summary says when an unedited workflow is
  older than the current generator.

A project with neither a pin nor a workflow has no CI to move; add CI with
`ludus project ci init`. Review the changed files, then commit and push them.
CI uses the new pin from the next run.

### Require the pinned engine

By default a project builds locally with whatever engine `.ludus/local.json`
selects, even when CI pins another revision. A project that must build only
with the engine its CI pins calls the SDK helper after `find_package`:

```cmake
find_package(Ludus CONFIG REQUIRED)
ludus_check_engine_pin()  # or ludus_check_engine_pin(PIN_FILE <file>)
```

`ludus_check_engine_pin()` reads `config/ludus-tools-revision.txt` (or
`PIN_FILE`, relative to the project) and stops configuration when the selected
engine was built from another commit. The message names both commits and both
repairs: move the pin to the selected engine, or select an engine built from
the pinned commit with `ludus project engine <project> --sdk <install>`. A
change to the pin file reconfigures the project. Prefer the helper to a check
that spells the commit in CMake: the helper follows the pin wherever it moves.

When a repair moves such a project to this editor's engine, configuring fails
until the pin moves too. The repair then reports that cause, and the Editor asks
**Move CI to This Engine?** even though verification failed. The dialog names
both commits and each file the move changes, including a CMake file that spells
the old commit. **Move CI pin and repair** moves the pin and runs Automatic
repair again; **Cancel** keeps the pin, and the project then builds only with
an engine built from it.

### Runners and repository placement

Linux jobs run on `ubuntu-24.04`. Apple silicon jobs run on `macos-15`, and
the SDK keeps its macOS 14.0 deployment floor. Setup refuses `macos-x64`
because hosted Intel macOS runners lack the required LLVM binaries.

GitHub runs workflows only from the repository root's `.github/workflows`.
Setup therefore refuses a project inside another Git work tree; add a workflow at
that repository's root yourself. A new project is never the root of an existing
work tree, so the Editor disables the option for such a location. A project
outside any repository is accepted; initialize Git there and push it to GitHub.
`ludus project ci init` reports whether `origin` is on github.com. It reads
`.git/config` and never runs Git or contacts the remote. GitHub Actions is the
only supported provider.

### Choose target platforms

The native target platforms are `linux-x64`, `macos-arm64` and `macos-x64`.
Generated CI uses the same names. Browser and Windows builds are set up
separately, through `ludus project repair --web-sdk`, `ludus project release init
--platform web` and the [Windows MSVC projects](#windows-msvc-projects) flow.

A project records its choice in `ludus.platforms.json` beside
`ludus.project.json`. Commit it with the project:

```json
{
  "version": 1,
  "platforms": [
    "linux-x64",
    "macos-arm64"
  ]
}
```

The file lists one or more platforms, once each and in the order above, and
has no other fields. The choice has its own file because readers of
`ludus.project.json` reject unknown fields. Generated CI runs the project's
pinned Ludus revision against the descriptor, and older Editors open it, so a
new descriptor field would break both. A project without the file predates it;
tooling treats the preset's platform as its choice.

In the Editor, the **New Project** dialog's **Platforms** row preselects this
host. To change the choice later, open **Project Settings**, find **Target
platforms** under **Build**, and choose **Change platforms…**. From the command
line:

```bash
ludus project platforms ./MyGame                       # show the choice
ludus project platforms ./MyGame --add linux-x64        # build Linux too
ludus project platforms ./MyGame --remove macos-arm64   # stop building it
```

A change rewrites `.github/workflows/ci.yml` only while that file is unedited
generator output, the same check `--refresh` uses
([adopt the current generated workflow](#adopt-the-current-generated-workflow)).
The rewrite is the current generator's output for the new platforms, so an older
unedited workflow also picks up the current steps; the result says so. Otherwise
Ludus leaves your edits alone and prints the jobs to add, as YAML to paste under
`jobs:`, and the jobs to delete. Both the Editor dialog and the command print
this. Without a workflow, only the record changes; `ludus project ci init` builds
it later.

Going from one platform to several renames the generated job to
`build-and-test-<platform>`. It also adds the platform suffix to the
[SDK archive variables](#continuous-integration-github-actions), for example
`LUDUS_DEVELOPMENT_SDK_URL_LINUX_X64`. The result lists the new and retired
names, so you can set the new ones on GitHub. `macos-x64` can be recorded, but a
generated workflow refuses it: hosted Intel macOS runners lack the required LLVM
binaries. The Editor explains this before you apply the change.

An invalid `ludus.platforms.json` is reported with its repair. Correct the file,
choose the platforms again in **Change platforms…** (which replaces it), or
delete it to fall back to the preset's platform. `ludus project release init`
does not read the record yet; pass its `--platform` as before.

## Windows MSVC projects

Use the x64 Visual Studio 2022 developer shell initialized with MSVC 14.44
and Windows SDK 10.0.26100.0. Install Python 3.10 or later and prepare the host
tools in the Ludus checkout. Run these PowerShell commands from that checkout.

```powershell
$tools = $PWD.Path
$env:PYTHONPATH = "$tools/scripts/python"
python -m venv out/host-tools/venv
$python = "$tools/out/host-tools/venv/Scripts/python.exe"
$pins = Get-Content config/tool_versions.json | ConvertFrom-Json
& $python -m pip install "cmake==$($pins.windows_msvc_probe.cmake)" "ninja==$($pins.managed.ninja)"

$project = 'C:/Projects/MyGame'
& $python -m ludus_tools project create $project --name MyGame --tools $tools --sdk 'C:/SDKs/Ludus/Debug'
& $python -m ludus_tools project check $project --tools $tools
& $python -m ludus_tools project repair $project --tools $tools --profile windows-msvc-profile --sdk 'C:/SDKs/Ludus/Profile'
& $python -m ludus_tools project check $project --tools $tools --profile windows-msvc-profile
```

The native editor accepts the same version-2 Windows profiles as the project
tooling. The Project profile control lists both Ninja and Visual Studio
configurations. A new Windows editor project starts with the Ninja Development
preset; hosted Play uses the Ninja Debug and Development presets.

The minimal template provides `windows-msvc-debug`,
`windows-msvc-development`, `windows-msvc-profile`, and
`windows-msvc-release` as configure, build, and test presets. Select a matching
[installed SDK](../architecture/windows-direct3d12.md) for each flavor.
Development and Profile both use CMake `RelWithDebInfo` and have separate
SDK selections and build trees. Create with `--tools` verifies the new
project before publication. Repair configures, builds and runs CTest with
the local preset. Use the resulting `ludus-local-windows-msvc-*` presets in
CMake Tools launched from the same developer environment.

For Visual Studio/MSBuild, use the corresponding
`windows-msvc-visual-studio-debug`, `windows-msvc-visual-studio-development`,
`windows-msvc-visual-studio-profile`, or `windows-msvc-visual-studio-release`
profile. Each profile generates a solution with the configuration accepted by
its installed SDK. Development and Profile use `RelWithDebInfo` in separate
solutions, each linked against its own SDK flavor. The CLI builds that
configuration and uses the CMake File API to launch its executable. For example:

```powershell
$profile = 'windows-msvc-visual-studio-profile'
& $python -m ludus_tools project repair $project --tools $tools --profile $profile --sdk 'C:/SDKs/Ludus/Profile'
& $python -m ludus_tools project run $project --profile $profile
```

Check reports missing or stale setup without writing files. After moving an SDK
or replacing the tooling, run repair with the new paths. Repair preserves
other flavors, custom presets, and unrelated IDE settings. For Win32 and
D3D12 applications, select the installed `Platform` and `GraphicsRhi`
components. Repair prepares Slang and DXC for projects using
`ludus_compile_shader`. The Windows workflow uses a local SDK prefix. The
Visual Studio solution installs the Foundation, Input, Platform, and RHI closure
in all four flavors. The runtime SDK below adds the renderer and content closure
with a Ninja producer and consumers for both generators. Editor hosting, dynamic GameHost loading, browser setup, and
release automation have separate acceptance requirements.

### Windows runtime SDK

The `windows-msvc-runtime-sdk` preset builds and installs the runtime closure
that the [Windows World player](../examples/world-demo.md#windows-direct3d-12)
uses: Renderer, GraphicsText and Text, Content and Resources, World, camera and
sequencer, UI, localization, audio processing, fluid, networking wire formats
and the static GameHost. Install it from the same developer shell after
preparing the RelWithDebInfo FreeType and HarfBuzz packages:

```powershell
$env:LUDUS_WINDOWS_DEPENDENCIES = "$tools/out/windows-msvc/runtime-sdk-dependencies"
conan export third_party/harfbuzz
conan install --requires=harfbuzz/14.5.1 --lockfile conan.lock --lockfile-partial `
  --profile:host config/conan/profiles/windows-msvc-probe-x86_64 `
  --profile:build config/conan/profiles/windows-msvc-probe-x86_64 `
  --settings:host build_type=RelWithDebInfo --settings:build build_type=Release --build=missing `
  -o 'freetype/*:shared=False' -o 'freetype/*:with_png=False' -o 'freetype/*:with_zlib=False' `
  -o 'freetype/*:with_brotli=False' -o 'freetype/*:with_bzip2=False' `
  -g CMakeDeps --output-folder $env:LUDUS_WINDOWS_DEPENDENCIES
python scripts/shader-probe bootstrap
./scripts/install-sdk.ps1 windows-msvc-runtime-sdk
```

The result in `out/install/windows-msvc-runtime-sdk` is a relocatable
Development SDK built as `RelWithDebInfo`. FreeType and HarfBuzz are bundled
under `lib/cmake/Ludus/dependencies`, and install rejects metadata that still
names the checkout or the Conan cache. `ludus_compile_renderer_shaders` compiles
the built-in renderer recipes to DXIL with the pinned Slang and DXC. Select the
prefix with `--sdk` for the `windows-msvc-development` or
`windows-msvc-visual-studio-development` profile, and list the modules you link
in `--components`.

Use a separate CMakeDeps folder for each dependency configuration and install
each flavor to its own prefix. Switch the Conan host `build_type` in the command
above to match the selected SDK preset. For Debug, pass
`config/conan/profiles/windows-msvc-debug-x86_64` as the host profile.
It supplies the pinned FreeType feature results to HarfBuzz because CMake's
Debug feature probe cannot resolve the nested Conan import.

| Flavor | SDK preset and install directory name | Conan host build type |
| --- | --- | --- |
| Debug | `windows-msvc-runtime-sdk-debug` | `Debug` |
| Development | `windows-msvc-runtime-sdk` | `RelWithDebInfo` |
| Profile | `windows-msvc-runtime-sdk-profile` | `RelWithDebInfo` |
| Release | `windows-msvc-runtime-sdk-release` | `Release` |

The Debug, Development and Profile SDKs embed MSVC debug information in the
engine objects, so linking a relocated archive does not require the producer's
compiler PDB. Use the matching `windows-msvc-<flavor>` or
`windows-msvc-visual-studio-<flavor>` project preset with the corresponding
prefix under `out/install`. The runtime SDK includes the scene cooker (`SceneCook`) and shader file delivery
(`ShaderDevelopment`). It omits the development diagnostic session, Unicode and
the OIDN denoiser. Behavior is an opt-in for the Development SDK journey.

To include the optional Luau Behavior provider and its paired cooking tools,
run these commands from the same x64 developer shell:

```powershell
python scripts/script-provider bootstrap
./scripts/install-sdk.ps1 windows-msvc-runtime-sdk --behavior
```

Configure the scripted game sample against this prefix to cook its assets and
build the static player, host and reloadable DLL:

```powershell
cmake -S examples/scripted-game -B out/scripted-game -G Ninja `
  -DCMAKE_CXX_COMPILER=cl.exe -DCMAKE_BUILD_TYPE=RelWithDebInfo `
  "-DCMAKE_PREFIX_PATH=$PWD/out/install/windows-msvc-runtime-sdk"
cmake --build out/scripted-game
ctest --test-dir out/scripted-game --output-on-failure
```

See [S5](../architecture/behavior-s5.md) for the debugger contract. The Windows SDK lane relocates the prefix before building the
sample, launches the static player, and exercises the module's script debugger
through the host's inherited socket. The Windows game helper places the static
player and its PDB under `shipping/` in the build directory. The development
DLL and its matching PDB stay beside the host executable.

### VS Code and Visual Studio on Windows

Start both IDEs from the x64 developer shell so they inherit MSVC 14.44 and
Windows SDK 10.0.26100.0. Repair the profiles you use first; it writes the
`ludus-local-windows-msvc-*` presets and generates each solution.

**VS Code.** Open the project folder and install the recommended CMake Tools
and C/C++ extensions. Repair sets `cmake.useCMakePresets` to `always` and,
unless you chose another provider, routes C/C++ navigation through CMake Tools,
so the language service uses each preset's code model and SDK headers. Select a
`ludus-local-windows-msvc-*` configure preset, then build and test from CMake
Tools. MSVC reports `file(line): error Cnnnn`, which CMake Tools shows in the
Problems panel. The tracked `.vscode/launch.json` configuration
**Ludus: Debug launch target (Windows)** debugs the selected launch target with
`cppvsdbg` in the project directory, so breakpoints, stepping and locals work
with F5. Its program comes from CMake Tools, so the file holds no machine paths.

**Visual Studio.** Open
`out/build/windows-msvc-visual-studio-<flavor>/<Project>.sln`. The game is the
startup project and starts in the project directory, so F5 builds and debugs it.
Each solution has the single configuration its SDK accepts.

**Install.** Run **CMake: Install**, build the solution's `INSTALL` project, or
use CMake directly. The game goes to `bin`, with the Agility runtime it loads in
`bin/D3D12`:

```powershell
cmake --install "$project/out/build/windows-msvc-debug" --prefix "$project/out/install/debug"
cmake --install "$project/out/build/windows-msvc-visual-studio-debug" --config Debug --prefix "$project/out/install/vs-debug"
```

To switch configurations, repair each profile once, then change the CMake Tools
preset or open the other solution. Each profile has its own build tree, so
switching does not invalidate the others.

Projects created from template version 7 contain the launch configuration,
startup project and install rules. Repair does not add them to older projects;
copy them from a newly created project if you want them.

The Windows workflow exercises these journeys with the relocated SDKs. It
creates a project with the shipped CLI and repairs the Debug and Development
profiles with Ninja and MSBuild. It then checks the code model's SDK include
directory and the solution's startup project. It sets a source-line breakpoint,
steps out and over, and reads locals with `cdb`, which uses the same debugger
engine as Visual Studio and `cppvsdbg`. It checks the reported location of a
compiler error, then installs and launches the game. Interactive IDE sessions
on a developer machine are not automated.

## Check and repair project setup

In the Editor choose **Project → Check Setup**. Eligible project opening also
performs this read-only check: missing/stale presets, tools and SDK inputs are
reported without downloading, configuring, building or rewriting the game.
A failed check shows a compact notice above all workspace tabs, including World.
It has a headline (for a project with no recorded setup: **Project setup is
incomplete.**), one sentence on what to do (**Repair the build settings to build
and run this project.**) and the actions **Repair project**, **Check again** and
**✕** (dismiss), always in that order on the right. The notice is tinted by
severity: information for a routine update, warning for an incomplete setup,
error for a problem repair cannot fix (it then offers **Open Project Settings**).
**Details** opens the technical explanation under the notice: the setup check's
own message, what repair does, and that building, launching and debugging need a
working setup while editing worlds and content does not. The notice's tooltip
holds the same text. Choose **Repair project** to review and confirm repair, or
keep editing and repair later. **Check again** reruns only the read-only check.
Save changed project settings before either action. The notice stays through
retries and failed/cancelled repairs until setup succeeds; closing or switching
projects retires the previous project's notice. **✕** dismisses the notice for
that problem only: a different problem shows it again.

The status bar keeps what the Editor is doing (**Ready**, **Building**) apart from
whether the project can build and run. The readiness item on its right says
**Setup needs repair**, **Setup is out of date** or **Setup ready**. Selecting it
brings a dismissed notice back with its details open, or, when setup is ready,
checks the setup again. **Project → Repair Project Setup…** remains available.

Save settings, then choose **Project → Repair Project Setup** and keep
**Automatic (recommended)** unless changing the engine deliberately.
Repair preserves custom presets and unrelated IDE settings, refreshes stale
owned CMake inputs, and verifies selectable configure/build/test presets plus an
actual configure/build/native test run. Browser repair requires a matching SDK.

Repair also prepares the rendering tools required by the project's saved render
graphs, including native ray tracing on macOS. It selects and verifies these
dependencies automatically; no executable paths or separate bootstrap commands
are needed. The same dependency rules drive graph builds and setup checks, so
**Setup ready** cannot overlook a missing ray-tracing translator. Missing tools
discovered by a graph build bring back the setup notice with **Repair project**.
Existing drawable viewport output is retained while setup needs attention.
Tool preparation runs through the background setup job and supports cancellation;
failure or cancellation before project verification keeps existing project settings.
Opening a project and **Check Setup** remain read-only. Native editor installation
prepares its Metal rendering dependencies up front; projects with only raster
graphs do not acquire unnecessary dependencies during repair.

The installed CLI exposes the same operations:

```bash
ludus project check /path/to/MyGame --tools /path/to/Ludus
ludus project repair /path/to/MyGame --tools /path/to/Ludus
ludus project repair /path/to/MyGame --tools /path/to/Ludus --sdk /path/to/sdk
```

Without `--sdk`, `repair` and `update` use the Editor's
[Automatic selection](#when-the-projects-engine-is-older-than-the-editor).
They may build the engine from the `--tools` checkout first. That build prints
progress to stderr and has no time limit. A project that uses a locked release
continues to follow the lock. An incompatible external install requires an
explicit replacement with `--sdk`.

`check` is read-only. When it detects a missing engine that automatic repair can
replace, copy the command after **Repair it with**. The command includes the
effective SDK store, even when it came from the environment. To repair another
profile, use the same profile for both commands. For example,

```bash
ludus --store /path/to/store project check /path/to/MyGame --tools /path/to/Ludus --profile linux-clang-debug
ludus --store /path/to/store project repair /path/to/MyGame --tools /path/to/Ludus --profile linux-clang-debug
```

Repair keeps saved browser settings across retries. If the browser SDK has
moved, select its new path with `--web-sdk` or clear browser setup explicitly
with `--no-web`. The profile is verified only after preset discovery,
configuration, build, tests and the final setup check all succeed.

### When the project's engine is older than the Editor

The Editor runs from its tooling checkout, but a game builds against the engine
install recorded in `.ludus/local.json`. Each install's
`share/Ludus/LudusSdkManifest.json` records the revision it was built from.
**Check Setup** compares that revision with the checkout's `HEAD`, even when
the rest of the check fails. When they differ, or when the selection is not an
install at all (for example a hand-edited path to `out/build/<profile>`), the
project panel names both revisions and shows **Use this editor's engine**. That
button builds and installs this checkout's engine, selects it, keeps saved
browser setup and verifies the project, all in one step.

**Use this editor's engine** publishes the engine it builds into the
[shared SDK store](#install-an-sdk) and selects the store entry. The entry the
project used before stays in the store, unchanged, for other projects. It
changes only the local engine. When the project's CI still builds another
revision, the Editor then offers to
[move the CI pin](#update-a-project-to-a-new-engine-revision) as well.

**Automatic** repair does the same for engines the tooling manages, and then
offers to move the CI pin in the same way: store entries it published, and
older selections below `<checkout>/out/install` (or a broken selection inside `<checkout>/out`). It also replaces a selection whose
folder no longer exists, for example after the checkout that held it was
deleted: Check Setup reports *Engine install folder does not exist* and names
this repair (`ludus project repair <project> --tools <checkout>`). To move the CI
pin separately, use
[`ludus project ci pin`](#update-a-project-to-a-new-engine-revision). Any other
install you chose is never replaced silently: Check Setup reports it and **Use
this editor's engine** is the explicit switch. In **Choose a different
installed engine…**, the dialog lists this checkout's matching installs, then
the [shared SDK store](#install-an-sdk) entries with the project's target,
flavor and engine version. Each store entry shows its origin (*prepared by an
editor* for `tooling-checkout`, *copied from a chosen install* for
`selected-install`, or *release SDK*), its source revision and its digest; the
tooltip shows its folder. The dialog rejects build folders, folders without a
manifest and other build flavors before repair runs.

Check Setup warns when the selected engine is a build output inside a Ludus
checkout (`<checkout>/out/install/<name>`): deleting the checkout or cleaning its
`out` folder removes the project's engine, and reinstalling there changes it.
Projects created before engines entered the store have such a selection. Keep
the same engine by copying it into the store and selecting the copy:

```bash
ludus project engine ./MyGame --to-store
```

Or switch to this editor's engine with **Use this editor's engine**.

Use the CLI instead of editing `.ludus/local.json` by hand:

```bash
ludus project engine ./MyGame --status --tools /path/to/Ludus   # current, stale, invalid or unknown
ludus project engine ./MyGame --list   --tools /path/to/Ludus   # installs and store entries, with revisions
ludus project engine ./MyGame --sdk /path/to/Ludus/out/install/<profile>-<id>
```

`--list` reports this checkout's installs and the compatible shared store
entries; `--json` gives each one's `source` (`checkout` or `store`), `origin`,
`revision` and whether it matches the checkout's revision (`current`).
`--sdk` validates the folder (an install, not a build tree, with the project's
target, flavor and engine version) before saving it. `--to-store` copies the
currently selected install into the shared store first and selects the copy.
Existing `local.json` files keep working; `--to-store` is the optional migration.

When tools or an SDK move, check and repair explicitly. Keep machine paths in
ignored `CMakeUserPresets.json` and `.ludus/local.json`; the committed engine
requirement/release lock describes portable intent. The IDE should use the
selected project-managed CMake in preset mode. A hidden base preset alone does
not prove a usable setup. See [platform compatibility](../wiki/guides/platform-targets.md)
and [Editor operations](editor-workspace.md#create-initialize-repair-and-update-projects).

## Engine override and refresh (engine developers)

```bash
# Point a project's build at a locally built SDK, without touching the lock:
ludus project engine ./MyGame --sdk /path/to/local/sdk --profile linux-clang-development

# After rebuilding/reinstalling that local SDK, just rebuild the game — the
# tooling detects the changed SDK inputs (not just the path) and reconfigures/
# relinks. Local engine install and game build must not run at the same time.
ludus project build ./MyGame --profile linux-clang-development

# Return to the locked release without editing committed files:
ludus project engine ./MyGame --clear-override --profile linux-clang-development
```

An install you name is used where it is, including one inside a checkout's
`out/install`, so rebuilding and reinstalling the engine there reaches the game
on its next build. Check Setup warns that such a selection depends on the
checkout; ignore the warning while you develop the engine, and run
`ludus project engine ./MyGame --to-store` to freeze the current engine.

The override is visible in build output and never rewrites the committed
descriptor/lock. The `engine` command changes the local SDK selection; it has no `--version`
option. Committed engine requirements and release locks remain explicit project
intent. The migration command below handles legacy version-1 project metadata.

## Migrate a version-1 project

Open the project in the desktop Editor. For an external CMake project, the
Editor offers **Update Project** after checking setup. **Cancel** is the
default and leaves the files unchanged. Reopen the project to see the offer again.
Engine workspaces with `provider: "ludus"` keep using their checkout.

![The Editor names both files and selects Cancel by default](images/project-update-confirmation.png)

**Update Project** writes version 2 to `ludus.project.json` and creates
`ludus.lock.json` for the Editor's engine version. It keeps the target, relative
paths, launch arguments and build flavor, selecting that flavor on this computer.
It leaves the project's CMake files alone. If the descriptor changed on disk,
reopen it. If a lock or migration backup already exists, review and back up the
files before moving the conflicting file aside.

Choose **Project → Repair Project Setup** to select the engine and verify a
build and tests. If the saved profile is missing, add a matching entry under
`configurePresets` in the source folder's `CMakePresets.json`. For example,
`macos-clang-development` needs Ninja and `CMAKE_BUILD_TYPE` set to
`RelWithDebInfo`. [Light Court](../../examples/light-court/CMakePresets.json)
shows the Linux and macOS profiles. Run repair again after saving.

To choose a different engine version from the terminal, run the following
command instead of accepting the Editor's offer. The command keeps the original
Linux profile. On another desktop, save the matching profile in Project Settings
before repairing.

```bash
ludus project migrate ./LegacyGame --engine 0.1.0
```

## Direct CMake (no Ludus CLI)

```bash
export LUDUS_SDK_PREFIX=/path/to/installed/sdk-prefix
cmake --preset linux-clang-development
cmake --build out/build/linux-clang-development --target my_game

# macOS, after explicit project repair, select its owned toolchain preset:
/path/to/Ludus/out/host-tools/venv/bin/cmake --preset ludus-local-macos-clang-development
/path/to/Ludus/out/host-tools/venv/bin/cmake --build --preset ludus-local-macos-clang-development
/path/to/Ludus/out/host-tools/venv/bin/ctest --preset ludus-local-macos-clang-development
```

The generated presets read `$env{LUDUS_SDK_PREFIX}`. `find_package(Ludus CONFIG
REQUIRED)` resolves the bundled dependency metadata relative to the SDK prefix and
performs the usual CMake version/variant compatibility checks.

## Qualify a project BRDF provider

A game can own a reflection model as material data: a
[closure program](../architecture/scene-source-format.md#closure-program) in a
scene source of its own, the **provider**. The engine's fixture is
`tests/scenes/materials/oren-nayar-provider.luscene.json`, whose
`project/oren-nayar` material is one qualitative
[Oren–Nayar lobe](../architecture/renderer-systems.md#project-oren-nayar-lobe-under-renderer-owned-lights)
with σ = 0.5 radians. Registration and cooking use the ordinary World path:

1. Add the provider scene to the project and import it into the World. The
   import registers its material in the project catalog
   (`assets/catalog.json`).
2. Select the slot to draw with it and choose the material by its project name
   under **Project BRDF** in the **Material** group, then **Assign Project
   BRDF**. The level stores a `project_brdf` binding with the material's
   resource ID; other slots keep their own materials.
3. Save the World. Play and the cooked-scene export cook the binding into the
   same LUSCN record as the provider's material. A standalone app loads that
   record and draws it through an installed graph template with unchanged
   source, beside the engine's built-in materials.

If the provider's catalog record is gone, for example because its cooked assets
were not checked in, the World names the project material, by its project name
and resource ID, and the slot. It tells you to import the provider scene again,
which restores the material under the same resource ID, or to choose **Use
Inherited Material** on the slot. The World keeps the last drawable view
visible until a repaired World prepares. See
[assign and edit a project BRDF](editor-workspace.md#assign-and-edit-a-project-brdf).

### Run the standalone qualification

The fixture is
[`tests/sdk_consumer/project_brdf_world`](https://github.com/The-Ludus-Project/Ludus/tree/develop/tests/sdk_consumer/project_brdf_world).
Its `verify.py` is the reproducible driver on macOS arm64 with Metal and a
Development SDK:

```bash
out/host-tools/venv/bin/python tests/sdk_consumer/project_brdf_world/verify.py \
    --tools "$PWD" \
    --sdk out/install/macos-clang-development \
    --editor out/build/macos-clang-development/apps/editor/ludus_editor_tests \
    --evidence out/project-brdf-world
```

Add `--plan` to print the ordered commands without running them. The driver
does the following:

1. It runs the hidden Editor test `[.sdk-project-brdf-export]`. The test
   imports `oren-nayar-two-light-boards.luscene.json`, two boards of the
   built-in Diffuse control, and the provider. It assigns `project/oren-nayar`
   to the **Project board** and adds two World directional lights, because
   scene sources cannot author lights. It saves the World, reopens it and
   exports its cooked `scene.luscn` with `ExportCookedWorldScene`. It also
   writes the capture view (`view.bin`) and the board pixels (`labels.bin`).
   For the first light, the second light and both together, it captures the
   reopened World three ways at 64 × 32 and 128 samples: the CPU oracle and
   the GPU reference, as raw linear `.luhdr` files with one scattering event
   and centred rays, and the World graph capture through the compute
   ray-tracing template, as `.lurgcap`. `expectations.json` holds each board's
   mean in every capture and in the analytic direct response.
2. It relocates the SDK with its bundled dependencies. It then builds the
   Qt-free `project_brdf_capture` app against it, which cooks the installed
   `compute_ray_tracing` template unchanged, and installs the app to a clean
   package.
3. It stages `scene.luscn` and `view.bin` beside the app. It checks that the
   app depends on no Qt, Homebrew or checkout path and that
   `--check-materials` finds the project material and the built-in control.
4. It launches `./bin/project_brdf_capture --lights <mask> sdk-<set>.lurgcap`
   from the package once per light set. Each board's mean must be within
   3% of the analytic response and of the Editor's CPU, GPU and graph
   captures, and both lights together must be the sum of each alone.
5. It records the commit, SDK identity, World, scene and graph SHA-256 in
   `provenance.json` and the comparisons in `comparison.json`. It also checks
   that a missing `view.bin` exits with code 4 and names the file.

The app links no Qt. It reads the cooked scene through `Ludus::Resources` and
renders through `Ludus::GraphicsRenderer`'s `RenderGraphCapture`, as the
Editor's World graph capture does. A cooked scene without the project
material makes `--check-materials` exit with code 5 and say how to assign and
export it again.

## Verify a saved World's linear radiance export on Vulkan

The Linux saved World baseline also runs the analytic radiance fixture in
`tests/sdk_consumer/analytic_radiance`. The Editor saves and reopens a World
with one Lambertian patch, a fixed camera, and a constant RGB environment.
The dark and double-radiance variants change only the environment scale. For
each variant the Editor exports the cooked World and camera. The relocated
SDK app replays that export from its package.

Both hosts select `ComputeRayTracing/output` from the same package cooked with
the compute ray-tracing template's `ComputeBvh` configuration. The LURGCAP files hold the float32 accumulation before tone mapping.
The paired Editor CPU oracle and GPU compute reference save scene-linear
LUHDR01 files with the same fixed seed, depth of one, and 128 samples per
pixel. Compute BVH uses Vulkan compute storage for traversal and does not
require inline ray queries. The logs report the selected adapter, driver and
inline-query capability, and identify adapters missing compute storage.

Interior pixels of the patch should average `reflectance × environment`
per channel, since the integral of the cosine over the incident hemisphere
cancels the Lambertian factor of 1/π. The authored linear reflectance
values are exactly representable by the cooked sRGB8 swatch. The comparison uses 192 interior
pixels per capture and a per-channel tolerance of six standard errors for
uniform-sphere sampling plus `1e-5` linear radiance. Unobstructed background
pixels should see the environment directly within `1e-5`. The double
variant puts the expected red channel above one, exercising HDR
preservation. Increasing the base expectation's red channel by 25% must
fail the same comparison.

Build and install the consumer in
`tests/sdk_consumer/project_brdf_world` against a relocated Vulkan SDK with
`-DLUDUS_PROJECT_BRDF_GRAPH_CONFIGURATION=ComputeBvh`. Run the driver from
the engine checkout.

```bash
out/host-tools/venv/bin/python tests/sdk_consumer/analytic_radiance/verify.py \
    --editor out/build/linux-clang-development/apps/editor/ludus_editor_tests \
    --package /path/to/staged-consumer \
    --driver /path/to/vulkan-icd.json \
    --evidence out/analytic-radiance
```

Use a fresh evidence directory for each run. The `analytic-radiance-vulkan`
CI artifact includes the raw captures, World and graph identities, adapter
logs and per-channel comparison results. An llvmpipe run is software Vulkan
evidence for this fixture.

## Recovery and failure modes

- Unresolved lock + no override → build stops with an actionable message (install
  the release or set a local override); it never falls back to building the engine.
- Flavor/toolchain/policy mismatch → rejected before configure with expected-vs-
  actual detail.
- Corrupt SDK in the store → explicit `ludus sdk install --repair`.
- Selected engine folder deleted (for example with its checkout) → Check Setup
  names the folder; automatic repair selects this editor's engine from the store,
  and `ludus project check` prints the complete command.
- A rebuild of the checkout's engine during publication → the publish fails and
  leaves the store unchanged; retry once the build or install has finished.
- Interrupted migration → discard `*.migrating` and retry.

## Compatibility limits

SDK identity is derived from the real build inputs (triple, compiler id/version,
C++ runtime ABI, flavor, variant, policy, features) — never inferred from a
version string. An SDK is used only when that identity is compatible with the
request. See [the architecture](../architecture/project-sdk-workflow.md) for the rationale
and [implementation evidence](project-sdk-workflow-evidence.md) for the recorded
validation scope.

## Ludus-Sandbox conversion (follow-up)

Ludus-Sandbox should become the reference independent application using this
interface (remove its mandatory nested engine build; pin an engine release). That
repository is **not present in this checkout** and has not been inspected, so its
conversion is a **separate** change requiring access to that repository and its
own evidence. The reference consumer validated here is the standalone project in
`tests/sdk_consumer` plus the generated minimal template; converting Sandbox is
tracked as external follow-up and is not claimed complete by this work.
