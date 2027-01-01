# S5: Editor authoring, behavior debugging and GameHost generations

S5 connects the optional installed Behavior provider to the actual Qt Editor and
project-owned GameHost modules. `examples/scripted-game` is an SDK-only project
with equivalent text and structured-sequence assets, an explicit contract, paired
cooking, an editor module, and a statically linked shipping player. Press Space
in its game window to invoke the sequence; the Editor's Interact button exercises
the same provider transaction. An accepted door command changes the clear color.
When the World loads, `behaviors/finish.luau` names a door and a material from
`assets/catalog.json` as [named references](behavior-s4.md#named-references). The
request adds blue to the clear color. The material is the light-court sample's
Copper fixture trim, and the catalog includes its MIT license record.

This milestone provides a bounded desktop workflow. Six-platform/device/browser
qualification remains S6; representative designer, scale, performance and release
qualification remains S7. C# and arbitrary visual graph vocabularies remain optional
future work. The browser Editor can read these widgets but cannot launch desktop
processes or acquire tools implicitly.

## Prepare and use

For a guided first run or a saved project you can resume, start with
[Open the door on the third press](#open-the-door-on-the-third-press).
Prepare the [Linux Editor prerequisites](../development/editor-workspace.md)
with `./init.sh --cli linux-clang-development --preset-only --with-editor --with-tests`.

Prepare the optional paired compiler/analyzer, then enable both the Editor and
Behavior component with the reference tools. Explicitly disabling saved init
options is useful when an existing initialization recorded the Editor as disabled:

```bash
./scripts/script-provider bootstrap
./scripts/script-provider cook
out/host-tools/venv/bin/cmake --preset linux-clang-development \
  -DLUDUS_USE_INIT_OPTIONS=OFF -DLUDUS_BUILD_EDITOR=ON \
  -DLUDUS_BUILD_BEHAVIOR=ON -DLUDUS_BUILD_BEHAVIOR_ACCEPTANCE=ON \
  -DLUDUS_WARNINGS_AS_ERRORS=ON
./scripts/build linux-clang-development
./scripts/install-sdk linux-clang-development
./scripts/ludus project repair examples/scripted-game --tools "$PWD" \
  --sdk "$PWD/out/install/linux-clang-development" --no-web
out/build/linux-clang-development/apps/editor/ludus_editor
```

Open the project's `ludus.project.json`, then its Scripts tab. Loading only reads
bounded project metadata and assets. A missing or stale SDK/tool/preset setup is
reported by the existing read-only project setup check. Use explicit Setup/Repair
before cooking or playing. Machine paths remain in ignored local settings and
`CMakeUserPresets.json`; no paths belong in the committed project presets.

`ludus.scripts.json` names one cook target and project-relative contract/package
manifests. Its closed version-one schema is shared with the Python adapter.
The package chooses `source` or `graph` for each stable asset. Both use the same
installed paired cooker and `ludus_cook_behaviors` CMake helper. CLI callers can
use `ludus scripts cook` with the same six explicit path arguments documented in
[S4](behavior-s4.md). The Editor uses the selected SDK's cooker, compiler, analyzer
and profile, under its existing cancellable process supervisor and build-tree lock.

The text editor retains a draft and ordinary undo/redo. The sequence view exposes
stable node IDs, explicit child order and typed Increment/If/Repeat parameters,
with bounded undo/redo. The Editor document Save/Undo/Redo commands follow the
Scripts work area; pending graph-cell text is committed before save or draft
confirmation. Save rejects an external file change, uses atomic replace,
and retains the draft on failure. Switching assets/projects or launching a build
asks how to resolve a dirty draft. Structural graph editing remains in the
[S3 workbench](visual-s3.md); S5 does not introduce a second graph execution VM
or promise arbitrary graph/text round trips.

## Open the door on the third press

You will change one number, see a successful cook leave the old game running
and check the result outside the Editor. Start at **three** to try the finished
game first. Start at **two** to make the edit yourself. Each project has the
complete source, contract, assets, build files and tests.

### Start at either checkpoint

Use a clean Linux x86_64 checkout at one revision. Run commands from its root in
Bash. For the **Release** check, stage the pinned host tools and headless
Behavior SDK from [Run against an installed SDK](behavior-s7.md#run-against-an-installed-sdk)
through the install step. For **Live Play**, also prepare the Development
Editor and SDK under [Prepare and use](#prepare-and-use). Keep the profiles
separate. You can run either Release checkpoint without the Editor.

Choose one name. Change `three` to `two` for the baseline. The first command
that builds the game checks the selected SDK before compiling anything.

```bash
stage=three
project="$PWD/out/door-$stage"
release="$PWD/out/install/linux-clang-release"
./scripts/script-qualification --checkpoint "$stage" --prepare-only --output "$project"
./scripts/script-qualification --checkpoint "$stage" --sdk "$release" \
  --saved-graph "$project/behaviors/encounter.json" --output "out/check-$stage"
```

**Resume an edit** by setting the same three variables and skipping
`--prepare-only`. Preparation refuses to overwrite your work. For a fresh copy
choose a new project path under `out/`. A run without `--saved-graph` builds
the stock checkpoint and ignores your edits.

Look for `Behavior SDK` with the selected prefix, source revision and Release
flavor. The final lines identify the package and evidence file.
Compare the first opening against the [reviewed input sequence](behavior-s7.md#door-replay-fixture).

| Checkpoint | After press 1 | After press 2 | After press 3 | Expected terminal result |
| --- | --- | --- | --- | --- |
| `two` | Closed | Open | Still open | `Checkpoint two PASS: opened at tick 5 after 2 fresh presses.` |
| `three` | Closed | Closed | Open | `Checkpoint three PASS: opened at tick 7 after 3 fresh presses.` |

#### Setup / Repair

If you see `SDK lacks required components: ['Behavior']`,
select the S7 install with `--sdk` and repeat the check. A standard SDK can
lack the optional provider. For `Behavior SDK cook modules missing` or
`Behavior SDK host tools missing`, stage the complete paired install again,
including its compiler, analyzer and profile. Do this before disconnecting.
For Live Play, explicitly repair the new project with the Development prefix
and launch the Editor after repair succeeds.

```bash
./scripts/ludus project repair "$project" --tools "$PWD" \
  --sdk "$PWD/out/install/linux-clang-development" --no-web
out/build/linux-clang-development/apps/editor/ludus_editor
```

Open the printed `ludus.project.json`, then **Scripts**. Use Tab or Shift+Tab
to reach controls, arrows to select an asset or cell, Space on a focused
button and Enter to commit a cell. Select `encounter.json`, choose
[Cook scripts](#cook-scripts) and wait for success. From the **Play** menu
choose **Build and Start Live Play**. In **Debugger and Play Capture**,
choose **Inspect**, then **Restart behavior**. Check for `Interactions 0`.
Choose **Interact** three times, waiting for each reply. Read **Interactions**,
**Commands applied** and **Committed door state** after each press. The count
of applied commands should change from zero to one only once. In the game
window use Space and release it between presses. Leave A, D and the arrow
keys up so you address the first, unlocked door.

### Save asset

In the **two** project, find the **If** row with **Node ID**
`0000000000000030` in `behaviors/encounter.json`. In **Value**, press F2,
select the existing value, type `3` and press Enter. This is the only change.
In **three** it is already present. To rehearse the whole edit from there,
first set it to 2, save, cook, reload and restart behavior.

```diff
-      "threshold": 2
+      "threshold": 3
```

The preceding **Increment** adds the event amount to `Interactions`.
This **If** guards **DoorOpen** (`0000000000000040`, operation 200).
The later **If** with threshold 10 guards **Return**. Leave it alone.
`behaviors/package.json` selects the sequence as asset `0x100`. **Show
Generated Luau** shows its cooked form. The separately authored
`behaviors/encounter.luau` (`0x101`) remains a two-press comparison, and
`finish.luau` (`0x102`) handles the material. Editing the comparison cannot
change the active sequence.

`Unsaved asset draft. Save before cooking.` means only the Editor has the
change. Choose **Save asset**. Verify the saved value by choosing **Reload
asset** after saving. A stale source-map message is expected until you cook.

### Cook scripts

Try a rejected edit once while Live Play is running. The table rejects 11
immediately, so use a text editor on the saved checkpoint file instead.
Replace the door threshold with 11, save to disk, and choose **Cook scripts**
with no pending Editor draft. Find `Behavior cook failed: integer out of range`
in **Output**. The allowed range is 1 through 10. Inspect the prior game and
repeat its presses. A failed cook leaves both its running generation and
the last successful cook intact.

Repair the same field on disk to 3. Choose **Reload asset**, confirm the
**If** value, then **Cook scripts**. Wait for the job to finish. Look for
`Scripts cooked; build/reload to activate this candidate`. Record the new
`key` from the project's `out/build/linux-clang-development/encounter/current.json`.

**Stop here before reloading.** Starting with the two-press game, choose
**Restart behavior**, then **Interact** twice. You just cooked 3, but the
inspector says `Interactions 2`, `Commands applied 1` and
`Committed door state open`. Which action is missing?

### Activate the change

Choose **Build / Reload** in Scripts with Live Play running. A cook creates a
candidate. This step links it into a new GameHost generation and activates
it. Finish any suspended invocation with **Continue** first. If the build
fails, read **Output**, repair the reported input and repeat the failed step.
The previous generation remains active.

A successful reload can preserve the old counters and an already open door.
Choose **Inspect**, **Restart behavior**, then **Interact** twice. Verify
`Interactions 2`, `Commands applied 0` and `Committed door state closed`.
One more **Interact** must give `Interactions 3`, `Commands applied 1` and
`Committed door state open`. Use [Capture Play](behavior-s7.md#seed-a-replay-from-play)
to compare the recorded `package` with the Development cook key in `current.json`. The capture
under `out/play-captures/play-capture.json` also names the execution. Restarting resets state within the loaded code.

| What you can verify | Next action |
| --- | --- |
| Draft warning, old file on disk | [Save asset](#save-asset) |
| New value on disk, failed or missing cook | [Cook scripts](#cook-scripts) after correcting any diagnostic |
| New cook key, old two-press result after restart | [Build / Reload](#activate-the-change) |
| Three-press result in Play, two in a shipped build | [Check the extracted Release](#check-the-extracted-release) from the saved edit |

### Check the extracted Release

Keep `project` pointing to **your edited copy**, even if its directory says
`door-two`. This command takes the saved sequence into a clean copy of the
sample. It rejects a stale two-press rule and other executable graph changes.
It does not import other local source edits or use the Editor's build cache.

```bash
./scripts/script-qualification --checkpoint three --sdk "$release" \
  --saved-graph "$project/behaviors/encounter.json" --output out/door-final
```

Continue only after **PASS**. A failed run leaves the last successful pointer
in place. Read the path from that pointer and run the extracted verifier.

```bash
run=$(python3 -c 'import json; print(json.load(open("out/door-final/current.json"))["run"])')
player="out/door-final/$run/extracted/bin/scripted_game_release_verify"
"$player" --threshold 3
```

In the verifier JSON, check `report.passed`, `instances.passed`
and `single_door_checkpoint_restored` are true. The journey first diverges
at tick 5 if you run a two-press player against 3. Exit 7 reports a mismatch.
Check the directory and saved rule before rebuilding.

```text
saved encounter.json → Development cook → Build / Reload → Live Play
                     → Release cook → static player → ZIP → extracted verifier
```

Both paths read the saved sequence. The second builds its own package and runs
without the copied SDK or project. In the printed `evidence.json`, compare
`checkpoint.package` with the extracted replay's `package` under
`release.executions`. Record `sdk.source_revision`, `sdk_manifest_sha256`,
`sources`, the executable `identity` and `release.archive_sha256` with the
commands you ran. See [S7 iteration and shipping checks](behavior-s7.md#iteration-and-shipping-checks)
for the full performance and release run. Checkpoint runs cover just the
door and player, without the timing workload.

### Why did holding Space leave it closed?

Predict where these inputs first differ. Each command starts the same
three-press package from zero. Each digit is one update, 4 for Space held
and 0 for released. A press starts the same door interaction as **Interact**.

```bash
"$player" --trace 40444
"$player" --trace 40404
```

| Update | Hold the second press | Release and press again |
| --- | --- | --- |
| 1 | Press runs the rule, count 1, closed | Same |
| 2 | Release, no invocation, count 1, closed | Same |
| 3 | Press runs the rule, count 2, closed | Same |
| 4 | Held, no invocation, count 2, closed | Released, no invocation, count 2, closed |
| 5 | Held, no invocation, count 2, closed | Fresh press runs the rule, count 3, open |

Compare `package` and `trace.decisions`. Each decision lists invocation tick,
door slot, interactions, applied commands, request and status. Only the second
trace has a third decision. The invocation tick counts calls, unlike the
fixture's input tick, which includes idle and released frames.
`IsFreshInteraction` in `src/door_input.h` requires the Space bit now and
its absence in the preceding update. `Update` in `src/game.cpp` invokes the
sequence on that edge. Once the request succeeds, `OpenRequested` prevents
a second command.

**Try it yourself.** Order these steps for a door that opens on the third
press. Request the door once, test count ≥ ___, increment the count, detect
a fresh press. Then change the real rule to 2 and predict the result of
`40444`. Save, cook, reload and restart. Check the prediction with the
same Release command with `--checkpoint two`, `--output out/door-variant`
and that saved graph. Run its extracted verifier with `--threshold 2`. Restore 3 when finished.

**Answer.** Detect the edge, increment, compare against 3, then request once.
At threshold 2 the second press opens the door on update 3. Holding it adds
nothing.

### Restart offline

Stage the checkout, both prepared toolchains and SDKs, the Editor, system
prerequisites and the [offline documentation bundle](../development/wiki.md#offline-reading)
before going offline. Open **Runtime and editor** in the local guide, follow
the door tutorial link and start at **three** with a fresh output path.
Repeat the invalid edit, repair and extracted check. Record the guide revision,
staged inputs, first failed step, diagnostic, assistance and any unsupported
platform. A missing install requires restaging before retrying. Only the
headless Linux x86_64 Release path is covered here.

## Cook, activate and debug

Cook prepares an immutable candidate and reports strict-analysis/compiler errors
in the existing Output panel. It does not activate code. Build/Reload uses the
existing immutable native generation publication and GameHost reload protocol.
Invalid source, failed builds and incompatible state schemas retain the running
generation. State migration uses the S4 declared-state codec and exact contract
digest; the game checkpoints its counters and input edge state as explicit
little-endian fields, including the execution counter so prior restarts cannot
alias a replacement generation. Restart behavior is a separate operation that retires the
partial invocation, creates a fresh VM, resets declared state, and changes the
execution identity.

Inspect obtains a fresh cursor. Select a source line or sequence node, set a
breakpoint, and Interact or press Space. Continue, Into, Over and Out resume an
exact stop. The inspector copies bounded frames and primitive locals; active
source/node highlighting uses the cook's generated source spans. The graph
preview uses the exact numbered text passed to the compiler, published and
hashed alongside the source maps. Step Over Node skips repeated compiled stops
for the current node and generated stops without an authored node. Each
explicit breakpoint is surfaced. The bounded operation keeps the raw location
available when the mapping is missing. New stops have monotonic identities
across VM loads of a provider owner. No Lua object pointer or stack reference
escapes into Qt.

A pause holds copied invocation inputs, candidate state, command buffer and bridge
context until completion or Close. Simulation does not publish the partial tick.
GameHost exposes `script_paused`; native reload is unavailable until the invocation
completes or explicitly restarts. Completed invocations publish validated state
and admitted commands once. The sample reports the number of commands staged
for the paused invocation alongside its committed door state and tick.
Faults discard the candidate and retire the VM;
explicit restart or native reload is required to run again.

The existing ABI 1.1 ScriptDebug channel fences the outer play session, project
epoch, request and native generation. The example also checks inner game-session,
execution and stop identities. Inspect is read-only; mutations require its exact
cursor. Payloads and replies stay within 4 KiB. The example replies with at most
four frames and eight primitive locals; the provider's copied snapshot has eight
frames and sixteen locals. Commands never transport source or bytecode.

Breakpoint/highlight mapping requires the active native package key to match the
completed cook and the authored source fingerprint to match the displayed asset.
Saved-but-uncooked edits and cooked-but-unreloaded candidates cannot direct stops
into another program version. Graph fingerprints exclude layout and sort identity
collections; executable child order remains significant. The shared lowering
currently adapts S3's two logical state slots to the generated named contract fields
`Interactions` and `OpenRequested`, and requires `Target`, `Amount` and operation
200 `RequestDoorOpen`. Other project contracts can use text handlers; a broader
visual vocabulary needs a separate contract/version change.

## Ownership and evidence

Native provider and JSON bridge archives own their position-independent link
closure; private feasibility probes are not prerequisites for installed game
modules. Each native module generation owns its provider and static cooked package/maps.
Prepared replacement builds a separate candidate, restores validated state, then
commits through GameHost. Destroy closes the VM and asserts zero live VM bytes
before returning; GameHost releases the native module lease only after callbacks
and the old owner retire. Qt never owns a VM or a native callback address.

The normal offscreen Editor suite tests drafts, undo/redo and external-save
conflicts. `tools/script-provider/test_cook.py` tests shared graph lowering, maps,
layout-only cache reuse, strict failures, vocabulary rejection and read-only path
planning. Provider tests exercise real pauses, retained copied inputs, unpublished
outcomes, stale stops across replacement and Close during a partial invocation.
The explicit S5 journey copies the SDK-only example into a fresh temporary project
and drives actual Qt controls, setup, cooking, play, stepping, failed-build retention,
native reload/state preservation, stale-command rejection and VM retirement:

```bash
QT_QPA_PLATFORM=offscreen LUDUS_SDK_PREFIX="$PWD/out/install/linux-clang-development" \
  out/build/linux-clang-development/apps/editor/ludus_editor_tests '[.script-journey]'
```

The Optional editor CI lane runs this journey after explicitly installing Behavior.
Its offscreen/headless scope proves integration and lifecycle, not compositor/GPU
rendering or physical-device acceptance. The same sample builds a static shipping
executable without Editor/GameHost debug transport. S6/S7 supply the remaining
platform, safety, performance and representative usability evidence.

## References

Thanks to Wang, Head, Zhang, Oney and Brooks for
[Colaroid, CHI 2023, §§3.2–3.3](https://andrewhead.info/assets/pdf/colaroid.pdf#page=5).
The door tutorial adapts the idea of starting at a complete working stage
and inspecting a small change. Here the stages come from the same SDK sample.

This implementation preserves the reviewed source and attribution in
[S2](luau-s2.md), [S3](visual-s3.md), [S4](behavior-s4.md) and the
[Gems design review](scripting-gems-review.md). In particular, the shared generator
continues the explicit, inspectable manifest approach credited to Julien Hamaide,
“Automatic Lua Binding System,” *Game Programming Gems 7*, section 7.1,
pp. 503–516. Real break/step uses the already reviewed pinned Luau debug interfaces;
thanks to Roblox and the Luau contributors. S5 adds owner lifetime and Editor
integration, without copying another scripting framework or expanding the public
VM ABI.
