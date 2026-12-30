# Create your first project

This walkthrough uses the desktop editor and the bundled native templates.
Prepare and launch Ludus using [Install and launch](install.md).
The [glossary](../learn/glossary.md) explains words such as World, entity and Play.

## 1. Choose a name and location

Select **New Project** on Welcome or from the **File** menu.

- **Name** becomes the new project folder's name.
- **Location** is its parent folder. Use **Browse** to select another location.
- **New folder** previews the full destination before creation.
- **Template** is **Minimal**, a small native program, or **First Person**, the
  same program plus a room you can walk through with **Play** on macOS.

Choose a destination that does not already exist. A new project never overwrites
an existing folder. Normally, leave **Advanced engine selection** collapsed.

**Platforms** lists the native platforms the game targets. This computer's
platform is ticked; tick others to build them too. Every platform's build
profiles are generated either way.

Tick **Add a GitHub Actions build and test workflow** if the project will live in
its own GitHub repository. The workflow builds and tests each ticked platform. The
dialog explains a platform that GitHub-hosted runners cannot build, such as
**macOS (Intel)**, before you create the project. See
[continuous integration](../../development/project-sdk-workflow.md#continuous-integration-github-actions)
for the repository variables the workflow needs. To change platforms later,
open **Project Settings** and choose **Change platforms…** beside **Target
platforms**. See
[Choose target platforms](../../development/project-sdk-workflow.md#choose-target-platforms).

## 2. Create and verify

Choose **Create Project**. Ludus selects a native Development engine, prepares
missing editor-associated tools/SDK inputs when necessary, and verifies the
generated project's configure, build and test setup. First-time preparation can
download dependencies. Follow **Output** for progress; **Stop** cancels owned work.

Creation uses a staging folder. Before publication, failure or cancellation keeps
the current project and discards the stage. A successful project opens in the
workspace. Generated build artifacts are discarded when the stage moves, so the
next Configure establishes a build tree at the final location.

## 3. Build and run

Review **Project settings**, then choose **Launch** (**Build → Build and
Launch**). The selected executable runs in its own window. For scene placement and viewport navigation,
open a World with the [World authoring walkthrough](../../development/editor-workspace.md#try-a-3d-authoring-workflow).

In a **First Person** project, choose **Play** first. See
[Start a first-person project](../../architecture/playable-world-workflow.md#start-a-first-person-project)
for the controls and the route through the room.

## 4. Close and reopen

Use **File → Close Project**. Save or discard pending project
settings/audio changes, or cancel to continue editing. Stop active owned work
before closing. Welcome shows the project in recent history; the File menu also
keeps **Recent Projects** available while working.

## 5. Learn to change a rendered scene

Creating a minimal project teaches setup and the build/run workflow. Continue
with [Your first rendered scene: Cornell box](../../examples/cornell-box.md) for
hands-on engine use: run an existing sample, separate materials from lighting,
change a wall color, move a block, dim the light and inspect the frame lifecycle.
Each edit has an expected result. Open that sample as a separate project rather
than replacing the minimal project's files.

## Equivalent CLI creation

On Linux or macOS, install the CLI in a dedicated virtual environment from your
engine checkout. On Windows, follow [Windows MSVC project setup](../../development/project-sdk-workflow.md#windows-msvc-projects).

```bash
python3 -m venv out/ludus-cli-venv
out/ludus-cli-venv/bin/python -m pip install ./scripts/python
out/ludus-cli-venv/bin/ludus project create "$HOME/Ludus Projects/My Game" \
    --name "My Game" --tools "$PWD"
```

`--tools` selects the trusted, prepared Ludus checkout and enables verified
creation. This flow shares the editor's engine discovery. A metadata-only create
without `--tools` is a different operation and does not prove build readiness.

## Where the engine comes from

Creation checks, in order: an explicit SDK override, absolute `LUDUS_SDK_PREFIX`,
the tooling checkout's current Development install, an engine already published
from this checkout's revision, then automatic preparation of that checkout. An
invalid explicit/environment override fails clearly.

Unless you name an SDK, the project does not point into the tooling checkout.
The engine is published into the shared SDK store (macOS
`~/Library/Application Support/Ludus`, Linux `~/.local/share/ludus`) and the
project records that store entry. Deleting or cleaning the checkout, or
rebuilding its engine, leaves the project's engine unchanged. Identical engines
share one entry; a newer revision becomes a new entry, so existing projects keep
theirs. An SDK you name with `--sdk` or `LUDUS_SDK_PREFIX` is used where it is.
Game projects keep machine-specific paths in ignored local settings.

If a project's engine folder disappears, **Check Setup** says so and
**Project → Repair Project Setup → Automatic** selects this editor's engine
(`ludus project repair <project> --tools <Ludus checkout>` from a terminal).
**Check Setup** also warns when the selected engine is a build output inside a
Ludus checkout; `ludus project engine <project> --to-store` keeps that engine by
copying it into the store.

Read [project setup](../../development/project-sdk-workflow.md) for release locks, custom SDKs,
repair and compatibility checks. See the
[shared creation backend](https://github.com/The-Ludus-Project/Ludus/blob/main/scripts/python/ludus_tools/creation_engine.py)
and [editor guide](../../development/editor-workspace.md).
