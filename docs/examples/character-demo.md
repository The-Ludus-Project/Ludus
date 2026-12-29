# Character demo

Walk, run, aim and fire with a skinned character that holds a tool in both
hands. The sample cooks the [neutral human](../architecture/human-character-generation.md#rig-a-body)
at startup, animates it at 60 ticks per second and draws it with the lit
renderer, shadows and motion vectors. It builds inside the engine and as a
standalone project against an installed SDK.

![Eight captures: idle, walk, run, walking while aiming, recoil, the full level, the distant level at the same distance and the character far away](images/character-demo.png)

*Lavapipe software Vulkan, `--capture`. Check the two-handed grip in every
pose, and the planted feet and their shadows. The blotches in the seventh image
come from [forcing the distant level](#mesh-levels) up close.*

## Run the engine build

```bash
cmake --build --preset linux-clang-development --target character_demo
out/build/linux-clang-development/examples/character-demo/character_demo
```

| Key | Action |
| --- | --- |
| **W** or **Up** | Walk |
| **Shift** | Run while moving |
| **A**/**D** or **Left**/**Right** | Turn |
| **E** | Aim |
| **Space** | Fire while aiming |
| **Z**/**X** | Zoom |
| **L** | Force the distant mesh level |
| **M** | Show motion vectors |
| **Esc** | Quit |

| Option | Effect |
| --- | --- |
| `--build builds/tall.json` | Use another body: `neutral`, `short` or `tall` |
| `--assets DIRECTORY` | Read the character from another directory |
| `--script` | Play the scripted input instead of the keyboard |
| `--frames COUNT` | Exit after presenting that many frames |
| `--capture DIRECTORY` | Write eight lit and eight motion images without a window |

`DIRECTORY` for `--capture` must exist.

## Replay an editor take

After [saving a character animation](../development/editor-workspace.md#edit-a-character-animation),
pass the project **directory** to the native executable. Use the neutral build.

```bash
character_demo --animation /path/to/project
character_demo --animation /path/to/project --inspect-animation
```

The first command loops the selected take at 60 ticks per second in place of
keyboard locomotion. The second prints the wrist and sole positions in world
metres at the window boundaries, the pose time and two nearby off-key times,
then exits without opening a window. Both use the same file and evaluator in
an engine build or the installed SDK sample.

## Build against an installed SDK

The SDK installs the project and its character documents under
`share/Ludus/examples/character-demo`. Copy that directory, point the presets
at the SDK and shader tools, then configure, build and test:

```bash
export LUDUS_SDK_PREFIX=/path/to/sdk
export LUDUS_SLANG_COMPILER=/path/to/slangc
export LUDUS_SPIRV_CROSS=/path/to/spirv-cross
export LUDUS_SPIRV_VALIDATOR=/path/to/spirv-val
```

```bash
cmake --preset linux-clang-development
```

```bash
cmake --build --preset linux-clang-development
```

```bash
ctest --preset linux-clang-development
```

If the SDK was built with separately installed dependencies, add their prefix
to `LUDUS_SDK_PREFIX`, separated by a semicolon. The project has presets for
Linux and macOS. The macOS presets also read `LUDUS_OSX_SYSROOT` and
`LUDUS_LIBCXX_INCLUDE`. The macOS and Windows builds have not been run.

## Follow one frame

| File | Responsibility |
| --- | --- |
| `src/character_assets.cpp` | Cook the rig and motions |
| `src/character_motion.cpp` | One tick: motor, pose plan, recoil, feet, support hand and palettes |
| `src/character_meshes.cpp` | Normals, the tool and the floor |
| `src/character_scene.cpp` | Upload meshes and poses, then draw shadows, color and motion |
| `src/character_window.cpp` | Window, input and tick driver |
| `src/character_capture.cpp` | Scripted offscreen images |

`CharacterMotion::TryTick` runs in the
[Player pose phase](../architecture/frame-update.md#simulation-phase-contract)
and makes no renderer call. The scene prepares a tick's poses without blocking
and keeps drawing the last ready view, so the image can trail the simulation by
a frame. [Animation A5](../architecture/skeletal-animation.md#a5-skinned-character-and-demo)
explains the order of the solvers, and
[Skinned meshes and motion vectors](../architecture/renderer-systems.md#skinned-meshes-and-motion-vectors)
owns the renderer contract.

## Motion vectors

![Motion vectors of the same eight moments: moving legs and floor are tinted, the still idle pose is neutral](images/character-demo-motion.png)

*The same moments with **M**. Neutral olive means no screen motion, red and
green show horizontal and vertical motion, and black is background. The camera
follows the character, so the floor moves. Compare the sixth and seventh images:
the level changes between adjacent ticks and the motion stays continuous.*

## Mesh levels

The distant level takes over by itself where the rig's 40 mm level limit covers
less than one pixel. **L** forces it at any distance. Shadows always come from
the full level, so a forced distant level can show dark blotches. The
[deformation measurement](../architecture/skeletal-animation.md#distant-level-deformation)
compares it with two other simplifications.

## Tests

```bash
ctest --test-dir out/build/linux-clang-development -R '^character_demo' --output-on-failure
```

`character_demo_tests` checks the simulation on three builds and needs no GPU.
`character_demo_capture` runs the scripted capture and skips when the adapter
cannot draw skinned meshes. Both builds also include the CPU comparison below.

## Compare animation updates

Build `character_demo_qualification` in a native engine build with tests enabled.
The installed SDK can also run it without a window, GPU or shader compiler.
From the copied sample directory, with `LUDUS_SDK_PREFIX` set as above, run

```bash
cmake -S . -B out/qualification -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_PREFIX_PATH="$LUDUS_SDK_PREFIX" -DLUDUS_CHARACTER_HEADLESS=ON
cmake --build out/qualification --target character_demo_qualification
ctest --test-dir out/qualification -R '^character_demo_qualification$' -V
```

Run on an idle machine with info logging enabled. Save the console output with
the SDK revision, build flavor, processor and available CPUs. Each line reports
nanoseconds, including the slowest range per update for parallel pose and
palette work. Timings vary by machine and never determine test success.
A nonzero exit signals a failed fixture, parity, history or allocation check.
See [animation qualification](../architecture/skeletal-animation.md#native-animation-qualification)
for the inputs and policy numbers.

Scripted capture builds palettes for the requested tick and its predecessor
to seed motion history. It logs the last skipped tick. Adjacent captures
reuse the previous frame, including the switch between mesh levels.

The interactive demo still builds every palette by default. A caller that
knows when a character is hidden can pass `false` to `TryTick`, test the
**current** mesh transform, then call `TryPresent` before drawing a visible
character. During deferral, `GetPalette` returns an empty view. Never submit
that view to the renderer. Skipping the palette keeps the motor, events,
contacts, tool and gameplay joints current.

## Limits

- The floor is flat and has no collision. The
  [contact solver](../architecture/skeletal-animation.md#solvers-and-contact-inputs)
  accepts other ground, but this sample does not query any.
- The character has one material and no face, hair or clothes.
- The sample does not run in a browser or on mobile devices.
- The World editor cannot place generated humans yet; see
  [H8](../architecture/human-character-generation.md#h8-world-and-sdk).

The character is original Ludus work under the MIT license, which the SDK
installs beside it.
