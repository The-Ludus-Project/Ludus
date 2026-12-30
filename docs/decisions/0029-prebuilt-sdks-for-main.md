# ADR 0029: Publish prebuilt SDKs for promoted main commits

## Status

Proposed for [#2952](https://github.com/The-Ludus-Project/Ludus/issues/2952). It
takes effect for batches after the change reaches `main`, because batches run
`main`'s workflow definitions.

## Context

`ludus project ci init` generates a GitHub Actions workflow that pins a Ludus
commit in `config/ludus-tools-revision.txt`. Without repository variables
naming an SDK archive, every run built the whole SDK from that commit, which
took most of the job's hour. Ludus published no SDK archives, so projects
borrowed archives from elsewhere. Sample built its own with a snapshot workflow.

An installed SDK accepts only the exact compiler version that built it
(`compiler_version` is an ABI field of the SDK manifest). Hosted runners install
LLVM from Homebrew or apt.llvm.org, and both move to each new patch release. After a
runner image moved Homebrew's LLVM from 23.1.6 to 23.1.7, Sample CI failed with
`compiler_version: expected '23.1.7', got '23.1.6'`. Neither source keeps
older patch releases installable.

## Decision

### Publication

When promotion advances `main`, the batch coordinator dispatches
`.github/workflows/sdk-publish.yml` for the promoted commit. The workflow runs
`main`'s definition and builds outside the batch run, so the batch concurrency
group is never held for SDK builds. A maintainer can dispatch it on `main` for
any commit in `main`'s history. A commit outside that history is refused.

- **Variants:** `linux-x64` and `macos-arm64`, each in Development and Release.
  These are the hosted platforms and flavors that generated CI and release
  workflows use. Debug SDKs are not published; projects that select a debug
  preset build the SDK from source.
- **World player:** the macOS Release SDK includes the first-person player, so a
  project can package a World with a downloaded SDK. This adds the shader worker
  and its Slang libraries to that archive. The publisher rejects a macOS Release
  SDK without the player.
- **Release:** tag `sdk-<40-character commit>`, marked as a prerelease and
  never as the latest release.
- **Assets:** `ludus-sdk-<platform>-<flavor>.tar.gz` for each variant, plus
  `ludus-sdk-release.json`.
- **Manifest:** schema `ludus.sdk-release/1`. It records the commit, the
  building run, each archive's identity fields and SHA-256, and the compiler
  archive of each platform.
- **Immutability:** the release is created as a draft, the archives are
  uploaded, the manifest goes last, and only then is the release published.
  A published release therefore holds every archive its manifest names. A
  published release is never replaced. A leftover draft is invisible to
  consumers, so a retry deletes it and starts again.
- **Privilege:** build jobs have read-only permissions. Only the final job, which
  runs the trusted checkout, has `contents: write`.
- **Variant lists:** `scripts/python/sdk_release.py` and
  `ludus_tools.published_sdk` own the platform and flavor lists, so the
  workflow names none of them.

### Compiler

Published SDKs are built with the official llvm-project release archive
(`LLVM-<version>-{Linux-X64,macOS-ARM64}.tar.zst`). `config/sdk_toolchain.json`
pins that archive by URL, size and SHA-256. The publisher puts the archive's
bin directory first on `PATH`, ahead of links named `clang-<major>`, so
init.sh and the build use exactly that compiler. The publisher also checks that
the installed SDK reports that compiler version. The manifest records the
archive.

Generated CI downloads the same archive and verifies its size and SHA-256. It
caches the compressed archive and unpacks it before init.sh. The project's
build therefore uses the published SDK's compiler, whatever LLVM the runner
image or package sources carry. The pin selects a patch that LLVM publishes for
every published platform: macOS archives are absent for some patches, such as
23.1.6 and 23.1.7.

### Consumption

Generated CI chooses the SDK source in this order and reports the choice and
the reason:

1. Repository variables that name an archive.
2. The published archive for the pinned commit, platform and flavor.
3. A build from source.

A missing release, an unreachable release or a missing variant selects the
source build. A manifest that names another commit, an unofficial compiler, an
inconsistent compiler version, or an invalid name, size or digest fails the
job.

Existing workflows are never overwritten. `ludus project ci init --refresh`
replaces a workflow only when it is unmodified generator output. It checks a
hash marker in the file, or recognizes the unmarked output of Ludus
`c1247c053`.

## Consequences

- A project that pins a promoted commit installs a 15–65 MB SDK archive and a
  0.9–1.2 GB compiler archive, which is cached after the first run. Its
  workflow no longer builds the SDK, which was most of an hour.
- A project that pins a develop-only commit, or a commit whose publication was
  skipped, still builds from source, and the log says why. Concurrent requests
  keep only the newest pending publication, so a quickly superseded promotion
  may have no SDKs; dispatch the workflow to publish it.
- Each promotion adds about 0.2 GB of release assets and two to four hours of
  hosted runner time (one Linux job and one macOS job), outside the batch.
  Nothing is pruned. If storage becomes a concern, delete old `sdk-*` releases:
  their projects fall back to source builds.
- Batch CI still validates with Homebrew and apt LLVM. A published SDK is built
  with the pinned official archive and checked by `install-sdk`'s consumer
  build. It is not rerun through the batch suites.
- Bumping `config/sdk_toolchain.json` changes the compiler of later published
  SDKs only. Existing releases keep the compiler their manifest names.
- The first publishable commit is the one that adds this decision. Official
  llvm-project `clang-tidy` prints its version on the second line of
  `--version`, and earlier init.sh read only the first line, so it rejected the
  official archive. Earlier commits, including `c1247c053`, cannot be published
  and keep building from source. Projects adopt published SDKs by pinning a
  later promoted commit.
