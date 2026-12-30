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
| `--raster-skinning` | Force the default A5 vertex path |
| `--compute-skinning` | Request Vulkan compute skinning, including motion history |
| `--formation` | Profile 128 synchronized characters with `--profile-skinning DIRECTORY` |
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

## Measure repeated vertex skinning

Use the installed sample's Release build on Linux x64 with a physical Vulkan
adapter. From the copied sample directory, with the SDK variables set as above,
set `SDK_REVISION` to the commit used to build the SDK. Run the trial with
Python 3.10 or later. Leave validation layers and GPU capture tools off for
timing.

```bash
cmake --preset linux-clang-release
cmake --build --preset linux-clang-release --target character_demo
python3 profile_skinning.py out/build/linux-clang-release/character_demo \
    --trial "$SDK_REVISION" --output trial.json
```

The driver launches the demo three times with fresh output directories.
`trial.json` keeps the revision, host OS, raw samples, per-run estimates and
the `investigateCompute` decision. It requires the same physical Vulkan adapter,
driver version and character vertex count across runs. A valid trial exits
successfully for either decision. It never switches renderers.

Omit `--trial "$SDK_REVISION"` to collect one diagnostic run on any supported
adapter. Use a different output file for that run.

The executable also accepts `--profile-skinning DIRECTORY` directly. A successful
run writes `skinning.json` there. Exit 77 means the adapter or timestamp queries
are unavailable. Check the exit code before reading an existing report.

The **A5 neutral run** holds scripted tick 300 at 960 × 720 with the full body,
tool and floor. The single-pass control draws the lit view with its existing
shadow map. The multipass case also renders the 1024 × 1024 directional shadow
atlas. Both include the same final presentation pass. Holding the pose fixed
makes the candidate shadow and the previously published lit view use the same
vertices despite the demo's one-frame publication delay.

For each case, compare A5 vertex skinning with a rigid copy posed once by
`TrySkinVertex` before timing. At most 0.1% of pixels may differ by more than
two 8-bit codes in any RGB channel. The benchmark reverses measurement order,
warms up eight pairs and records 32 pairs per case. Each frame retires before
the next sample. The report keeps the frame probe separate from the overlapping
pass intervals and includes vertex invocations where available. Counts cover
all draws in a pass. CPU preparation, readback and display latency are excluded.

Subtract the paired frame times (raster minus baked), then subtract the single
median from the multipass median. This estimates the additional cost of the
skinned shadow path, including its bindings and shader variant. The rigid
shadow uses the flat depth pipeline. The difference cannot isolate shader
arithmetic or predict a compute speedup.

For [#1715](https://github.com/The-Ludus-Project/Ludus/issues/1715), record the
revision, OS, adapter and driver for three separate runs. Investigate compute
when that estimate exceeds both 0.10 ms and 5% of median multipass GPU frame
time in all three runs, with a positive paired shadow-pass delta. Treat software
and virtual adapters as correctness checks only. For a subsequent compute trial,
budget 16.67 ms per GPU frame at p95 and 16 MiB of additional peak vertex and
history storage including overlapping frames. Require a repeatable 5% median
multipass frame improvement before changing the default. The frozen control
measures neither that storage nor moving-pose history.

### A5 results on Intel UHD Graphics 620

The installed Linux x64 Release demo on Ubuntu 26.04.1 LTS, Intel UHD Graphics
620 (WHL GT2) and Mesa 26.2.4 used SDK `4d850d0e9` and driver script
`fe6d23d13`. Both passes drew the same 468 character vertices at tick 300.
Vulkan reported 623 vertex invocations per pass across the full draw list.

All times below are GPU microseconds. The two frame columns are raster medians.
Each delta is the median paired raster minus baked time.

| Run | Single frame | Multipass frame | Single delta | Multipass delta | Shadow pass delta | Extra cost | Frame share |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 7,868.75 | 10,022.58 | −38.50 | 748.00 | 15.13 | 786.50 | 7.85% |
| 2 | 7,611.42 | 8,160.13 | −142.58 | 50.96 | 20.13 | 193.54 | 2.37% |
| 3 | 7,542.83 | 9,006.46 | 107.58 | 200.38 | 21.29 | 92.79 | 1.03% |

Only run 1 cleared both thresholds. Background compilation was active on
this shared host. The shadow pass delta stayed between 15 and 22 µs while the
whole-frame estimate varied widely. Keep A5 vertex skinning for this workload.
### Compare computed vertices

For a higher draw count, the synchronized drill uses 16 columns and eight
rows at 1.5 m spacing. Each character has a separate world transform and tool.
The 128 bodies share the neutral mesh and one mesh-local pose. The scene also
includes the floor. Alternating equivalent material instances prevent the
frozen control from merging draws. The profile checks 257 visible draws, the
full level and zero shadow fallbacks. This measures repeated work on one pose.
Independent animation clocks would need separate outputs.

The [three-run formation trial](https://github.com/The-Ludus-Project/Ludus/issues/1715#issuecomment-8226299555)
recorded 79,236 invocations in each geometry pass. Additional shadow-path
estimates were 2,752, 1,274 and 1,112 µs, or 13.95%, 6.70% and 5.71% of the
raster frame. All three passed the investigation threshold.

Run the original frozen control first, then the [compute path](../architecture/renderer-systems.md#skinned-meshes-and-motion-vectors)
on the same device and build.

```bash
python3 -O profile_skinning.py out/build/linux-clang-release/character_demo \
    --formation --trial "$SDK_REVISION" --output formation.json
python3 -O profile_skinning.py out/build/linux-clang-release/character_demo \
    --formation --compute --trial "$SDK_REVISION" --output compute.json
```

The second command pairs forced vertex skinning with compute. Both paths
draw a fresh unshadowed lit view in the one-pass control. The normal multipass
frame draws the new pose's shadow while shading the last published pose, both
at tick 300. Each compute output thus serves shadow and lighting in successive
frames. The deformation query includes the dispatch and GPU stalls. Raster
deformation runs inside each pass and has no separate timestamp. The frame
probe includes presentation. Check the median of paired savings as well as
the two frame medians and nearest-rank compute p95 in each run.

The report counts additional logical GPU vertex bytes. It counts one complete
stream per active level and pose, two resident versions for current and history
and three at peak while the replacement is prepared. Timed submissions retire
before the next pair. Extra in-flight versions in a window add one stream each
until the last reader retires. Bind geometry, influence buffers, palettes, CPU
upload scratch and driver allocation padding are outside this counter.
The raster path has zero additional posed vertex streams.

On Intel UHD Graphics 620, the [three installed Release runs](https://github.com/The-Ludus-Project/Ludus/issues/1715#issuecomment-8226939966)
measured 20.04–20.67 µs for the formation's multipass deformation dispatch.
Compute reduced shadow time in each run. The additional vertex streams used
74,880 bytes resident and 112,320 bytes at peak, within the 16 MiB budget.
Compute p95 frame time ranged from 22.75 to 26.93 ms against 16.67 ms allowed.
No run achieved 5% median frame savings. Vertex skinning remains the default.

## Check the Linux Release package

To test relocation, [create a Release project](../development/game-packaging-publishing.md#create-a-project-with-release-files)
named `character_demo` with the same Linux Release SDK. In this new project,
copy `src/`, `shaders/`, `assets/`, `profile_skinning.py` and `CMakeLists.txt`
from the installed sample. Keep the generated project presets, release
descriptor and `cmake/GameRelease.cmake`. Include the neutral human's MIT
license in the asset inventory in `NOTICE.txt`.

In the copied CMake file, remove the `target_compile_definitions` line for
`character_demo`. The executable defaults to
`assets/neutral-human` relative to the working directory. Keep the qualification
target's definition. Append these rules so the tests run from the same layout
as the extracted game.

```cmake
include(cmake/GameRelease.cmake)
install(DIRECTORY assets DESTINATION . COMPONENT GameRelease)
if(BUILD_TESTING)
    set_tests_properties(character_demo_capture character_demo_skinning_profile PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
```

Run `ludus project repair` on the new project with the prepared tools and
Release SDK so it detects the shader requirements and runs all three tests.
[Build and verify the package](../development/game-packaging-publishing.md#build-and-inspect-the-package)
and extract `game.zip` into an empty directory. From its root, run
`bin/character_demo --script --frames 400`. The executable contains the compiled
shaders. For a matched comparison, create a `captures` directory and run
`bin/character_demo --capture captures`. Compare all 16 files with the installed
sample's `out/build/linux-clang-release/capture/` from CTest on the same GPU.
Repeat with `--compute-skinning` and `--raster-skinning` in separate directories.
Use the same `--animation PROJECT` on both runs to compare a saved editor take.
A forced compute run reports unsupported setup explicitly. Omit the switch to
use the default raster path.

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
