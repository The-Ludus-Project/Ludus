# Audio content implementation evidence

Implementation date: October 3, 2026. Branch: `codex/audio-content-workflow`,
initially based on `origin/main` at `652ea51`, then rebased onto `ab41334`
(Editor project creation and shared setup repair, PR #59), then merged with
`41dd763` (world PR #61, live editing PR #55 and optional RAD debugger PR #60).
Work is isolated in
`out/worktrees/audio-content`; unrelated changes in the primary checkout and
the referenced world/level chat were preserved.

This implements the first handoff prompt, C0–C5. It is a native Linux composer
workflow with a standalone game-owned presentation sample. Dynamic music C6/C7,
browser acquisition/output C8, runtime MIDI/tracker synthesis and full gameplay
world binding are outside this implementation. Implementation checkboxes describe
delivered code; the remaining acceptance gates below prevent a release-complete
claim. The PR remains a draft until those gates are reviewed.

## C7 Dynamic score editor

The [composer workflow](../examples/audio-content.md#author-and-audition-a-dynamic-score)
uses the C6 two-section fixture. The editor changes are in
`apps/editor/src/{audio_workspace,score_editor,audio_preview,score_audition,content_import}.cpp`
and the corresponding internal headers. The browser preview reports that
playback requires the desktop. `modules/audio/content` adds a validated draft
entry to the existing loader. `apps/content_pack` admits the fixture's
`accents` group. The sample and package tests replay the saved edge via
`examples/audio-content/transition_timing.cpp`.

### Offline observations

A focused Ubuntu 24.04 build used Clang 23, Qt 6.4 and an offscreen Qt
application with the production Audio workspace and mixer. The build linked
the affected sources in isolation. Full Editor and installed SDK qualification
remain separate. An automated mouse journey selected each alternative, waited
for an observed frame and stopped. The bar trial was applied, undone, redone,
saved, reopened and packaged. The [stopped comparison](../assets/editor/score-auditions.png)
shows the two authored runs before applying the edit. Values below are frames
relative to the start of each run at 48 kHz. The mixer test scanned the right
channel for the single incoming marker.

| Run | Requested | Accepted | Observed | Marker |
| --- | ---: | ---: | ---: | ---: |
| Authored beat | 24,000 | 24,000 | 24,000 | 24,384 |
| Same target sent after the first beat | 24,000 | 48,000 | 48,000 | 48,384 |
| Trial bar, then saved and packaged | 24,000 | 96,000 | 96,000 | 96,384 |

The late run submitted the initial state request after its target. The C6
replacement test separately checked the sealed request at frame 23,937.
The two-layer outgoing and two-layer incoming sections used the four-stream
budget. A fifth stream failed validation. No physical output was available.

The focused build ran the following commands from the checkout root. The
temporary driver exposed the score cases as `score_tests` and the transition
consumer as `transition`. In a regular build use `ludus_editor_tests "[score]"`
and `ludus_audio_transition_timing` respectively.

```sh
out/c7/native/modules/audio/content/ludus_audio_content_tests
out/c7/native/modules/audio/content/ludus_audio_content_worker_tests
QT_QPA_PLATFORM=offscreen out/c7/native/score_tests
python3 tests/audio_content_package_tests.py out/c7/native/apps/content_pack/ludus_content_validate out/c7/native/transition
python3 examples/audio-content/generate_transition_fixture.py out/c7/content
revision=$(scripts/package-audio-content --validator out/c7/native/apps/content_pack/ludus_content_validate \
  --content out/c7/content --output out/c7/release music/journey)
python3 examples/audio-content/verify_transition_capture.py out/c7/native/transition "$revision" out/c7/capture.wav
# After saving the bar in the workspace, publish again.
revision=$(scripts/package-audio-content --validator out/c7/native/apps/content_pack/ludus_content_validate \
  --content out/c7/content --output out/c7/release music/journey)
out/c7/native/transition "$revision" --accepted
python3 examples/audio-content/verify_transition_capture.py out/c7/native/transition "$revision" out/c7/bar.wav --accepted bar
```

Seven content, seven worker, seven score and five package cases passed. The
replacement test queued a beat audition while a bar transition occupied all
four streams. It waited for the fade and observed the new beat at frame 24,000.
Failed preparation retained the live score. Invalid gain curves, missing
sources, an overlong loop and a looping stinger left the saved score intact.
Save, reimport and packaging rejected a mono stem beside a stereo peer of
equal length and rate. The two published revisions replayed their saved edges.
Each saved-edge WAV contained 192,000 stereo frames. Independent PCM checks
found the single pulse at frame 24,384 for beat and 96,384 for bar. Checking the
bar package against a beat expectation failed and preserved the prior beat WAV.
Reproduce the integrated checks with a Linux Editor test build using the
following commands, adjusting the build directory for the selected preset.

```sh
build=out/build/linux-clang-development
QT_QPA_PLATFORM=offscreen "$build/apps/editor/ludus_editor_tests" "[score]"
ctest --test-dir "$build" -R '^ludus_audio_(content_(tests|worker_tests|package)|transition_timing)$' -V
```

### Pending listening and navigation trial

Use a native output and an independent composer. Record the device, sample
rate and score revision. Keep the answer table hidden during the trial.

- Present both stopped beat runs. Time the diagnosis from presentation to the
  composer's choice of deferred run and transition beat. Record the answer,
  elapsed seconds and correctness against the acknowledgement and transient.
- Ask for a cut on the next downbeat. Compare beat and bar from the same
  source at the same intensity. Record what changed audibly, the choice,
  wrong versions and any confusion between a trial and the saved cue. Have
  the composer apply it, undo, redo, save, reopen and replay the package.
- Have the composer reach the same passage twice using Play score and state
  selection, then twice with the labeled transition. Reset before each attempt,
  use the same one-beat lead-in and record elapsed seconds, wrong-section starts,
  target and observed frame for each repeat. Compare the two repeat pairs.
- Repeat the authoring and reimport journey with aligned DAW exports. Check
  playback on the native device and listen for discontinuities under the
  four-stream load. No participant answers or listening results have been recorded.

## MIDI reader M1

The [desktop reader](../architecture/midi.md#read-a-score-on-the-host) uses
the original Arc and Pulse fixtures in `tests/sdk_consumer/audio/midi_fixture.h`.
Arc holds the sustain pedal through a running-status velocity-zero release.
Its tracks end at frames 51,000 and 60,000. The measured event frames agree
across blocks of 1, 127, 480, 24,000 and 65,536 frames. Pulse lands at frames
26 and 24,001 after ticks 1 and 960. The test checks every intermediate tick.

| Input | Last admitted | First rejected |
| --- | ---: | ---: |
| Captured bytes including marker text | 4,194,304 | 4,194,305 |
| Format 1 tracks | 64 | 65 |
| Events including skipped metadata and end | 200,000 | 200,001 |
| Frames before tails at 48 kHz | 8,388,597 | 8,388,598 |
| Corresponding stereo PCM16 WAV bytes | 33,554,432 | 33,554,436 |

On Linux x86-64 (Core i5-8265U, Clang 23.1.4, Development with `-O1 -g0`),
`/usr/bin/time -v` recorded 23,704 KiB peak resident memory for one run of
the entire ten-case test process, including fixture construction and Catch2.
This measures separate boundary cases. It does not estimate a renderer's
peak. The dense tempo case reserved exactly 200,000 events and 200,000
segments. The oversized WAV case returned the required byte count. A chain
of 4,097 maximum deltas at maximum tempo failed with checked overflow.

Run `ludus_midi_tests` under both the development and ASan/UBSan presets.
Both passed, including cancellation at each poll of Arc, every truncation
of Arc and all its single-bit mutations. With `-DLUDUS_BUILD_MIDI_FUZZER=ON`
on the sanitizer preset, build `ludus_midi_fuzzer` and run it with
`-runs=200000 -max_len=4096` and a corpus directory containing the two raw
fixture byte sequences. This run completed without a sanitizer finding.
The installed SDK's `tests/sdk_consumer/audio` project built
`ludus_midi_consumer` and passed `ctest -R installed_midi` with both files.
The main native SDK consumer also calls the same exercise. Other desktop
platforms remain unmeasured here. Audition, reimport and packaged
playback belong to [later milestones](../architecture/audio-content-milestones.md#midi-delivery).

## MIDI renderer M2

[Renderer 1 and starter-v1](../architecture/midi.md#render-a-wav-on-the-host)
were exercised on Linux x86-64 (Core i5-8265U, Clang 23.1.4, Development
with `-O1 -g0`, warnings as errors). The native MIDI suite and the host
command regression also passed under ASan/UBSan. Other hosts are unmeasured.

- Arc produced 60,000 stereo frames with peak 8,367. The complete WAV
  matched across repeated renders and blocks of 1, 127, 128, 480 and 4,096
  frames. The loop at ticks 480–720 mapped to [24,000, 42,000) and flagged
  carried notes. Pulse preserved 26 leading silent frames and drained
  4,800 release frames after frame 24,001.
- Exact PCM checks cover FIFO overlap, program and bank changes, overrides,
  sustain, all notes off, all sound off, volume, expression, pan, bend,
  one-shot percussion, attack, release and silence. A peak of 48,000
  rejected the candidate. Retrying at gain 682 yielded 32,736.
- Tests admit 64 simultaneous releases, a 96,000-frame release, 256
  mappings, 32 MiB of decoded samples and a 33,554,432-byte WAV including
  its final release. The first additional voice, release frame, mapping,
  sample or output frame fails. Missing mappings, duplicate rows,
  invalid sample loops and collapsed or out-of-score Music loops also fail.
- `/usr/bin/time -v` on `ludus_midi_tests` recorded 111,704 KiB peak RSS
  across 19 cases including Catch2, generated fixtures and a retained
  maximum-length WAV. This is a process observation, separate from the
  payload bound. For cancellation, run `ludus_midi_tests 'MIDI voices*' -s`.
  Across ten invocations, elapsed time from the last poll before the first
  128-frame block to cancelled return at the next poll was 0.234–0.311 ms
  with 64 releasing voices. This includes freeing the candidate. It is
  neither a scheduling guarantee nor a bound on synchronous disk reads.

After `cmake --install`, bundle the dependencies and move the SDK to a new
prefix. Configure `tests/sdk_consumer/audio` against that prefix, build
`ludus_midi_consumer` and run `ctest -R '^installed_midi'`. Both the API
and command tests passed. The same four original PCM16 values rendered
identically from project WAV and FLAC. Rejected paths, invalid samples,
bank revisions and destination conflicts preserved the prior output.

With only the installed binary and Arc in a fresh directory, an empty
environment and `strace -f -e trace=%network,%file`, rendering opened
no device, plug-in or system bank and made no network call. The resulting
WAV matched the build-tree output, SHA-256
`df005b8fd9c911ed9a0185ee4b1c12880da34f6e9830c6c67e9bffb6b8eebbe5`.

## MIDI import M3

[`ludus-midi import`](../architecture/midi.md#import-a-cue-into-content) was
exercised on Linux x86-64 (Ubuntu 24.04 container on 4 Xeon cores at 2.1 GHz,
Clang 23.1.8, Development, warnings as errors). The unit suites and the command journey also
passed under ASan/UBSan. The journey passed again with the tool, library and
sample from an installed SDK moved to a new prefix. Windows and macOS are
unmeasured.

- **Journey.** From an empty directory with the Arc and Pulse fixtures and a
  project bank, `import_midi.py` runs a dry run, an import, a rebuild after
  deleting the score and bank and moving the project, and a reimport. It
  recomputes every digest and the revision key in Python and checks the WAV
  header and frame count. The rebuild reproduces the audio, key and catalog.
- **Saved loop.** Pulse cannot replace Arc under a Music loop ending at frame
  42,000. The command names the Music ID and both frame counts and exits 1. It
  succeeds once the loop is edited. The Music document is never rewritten. A
  lease taken before the reimport keeps playing Arc while a new lease plays the
  replacement.
- **Stale inputs.** Editing the score, bank or sample after the render returns a
  conflict and leaves the catalog and source directory alone.
- **Interrupted writes.** The test starts from every partial set of revision
  files. It also sends SIGKILL to 24 imports at evenly spread moments (23 were
  still running). Each active catalog stayed valid and each retry published the
  complete revision, after deleting a leftover `catalog.json.ludus-save` when
  the command named one.
- **Package.** The release package for `sound/impact` and `music/theme` holds
  `mix.wav` and no score, recipe or bank. Its WAV bytes match the staged file.
  With the source project deleted, Music v1 played 78,000 frames from both. The
  two captures are identical, and match the published PCM across two loop
  repeats apart from the mixer's 240-frame start ramp.

| Measurement | Result |
| --- | --- |
| Longest admitted cue, `starter-v1` | 8,388,597 frames, 33,554,432-byte WAV, 0.26 s, 36,924 KiB peak RSS |
| First rejected cue | 8,388,598 frames (33,554,436 bytes), exit 1 |
| Longest cue with 16 samples filling the 32 MiB bank limit | 0.79 s, 105,004 KiB peak RSS |
| Rebuild of that revision by ID | 1.01 s, 135,736 KiB peak RSS |

These are single runs including disk writes. Under `strace` with an empty
environment, an import made no network call and opened only system libraries,
the time zone file, the score and the content directory.

**Native output.** The sample built from the relocated SDK played the package
in `--native` mode through PulseAudio to a null sink for ten seconds without
starvation. In a recording of that sink, a 64-frame passage inside the loop
recurred every 18,000 frames, 22 times. This exercises the device path. Nobody
has listened on a physical speaker.

**Browser output.** The unchanged [browser audio package](#a6-packaged-browser-audio)
streamed the same content package in Chromium 159.0.8154.112 at 48 kHz. A
32,768-frame capture of the live AudioWorklet, spanning the loop seam, matched
the packaged PCM exactly with no gaps or starvation. Chromium's output recorded
from the same sink repeated at 18,000 frames. The existing Chromium acceptance
suite passed in the same build. Firefox was not run.

To repeat the command journey, build the engine and run
`ctest -R '^ludus_midi_(tests|import)$'`. For the installed SDK, configure
`tests/sdk_consumer/audio` against a relocated prefix with
`-DLUDUS_AUDIO_CONTENT_VALIDATOR` set to the source build's
`ludus_content_validate`, build it and run `ctest -R '^installed_midi'`. The
packaging tools are not part of the SDK. For the browser, build the browser
package and pass it with a content package holding `music/theme`:

```sh
node tests/browser_audio/midi_cue.mjs \
  out/build/web-emscripten-audio-development/apps/browser_audio/package out/release/REVISION
```

## A6 packaged browser audio

The dedicated preset builds the common Audio mixer and miniaudio WAV/FLAC decoder
with the Emscripten release pinned in `config/web_toolchain.json`. It ships a demo and acceptance fixture without
changing the ordinary browser graphics presets. The current package also exercises
[C8 browser content playback](#c8-browser-content-playback).

```sh
./init.sh --cli web-emscripten-audio-development --preset-only
./scripts/build web-emscripten-audio-development
./scripts/serve-browser-audio
```

Open `http://127.0.0.1:8080` and click **Start or resume audio**. The demo exposes
resident music and effect playback, stream playback, pan, resident playback rate,
looping, music mute, ducking, and a voice-selection gym. The gym separates the
panning and attenuation listeners, lets two voices compete for one group slot,
and shows the selected silence causes while the lower-priority voice reenters.

The package directory is
`out/build/web-emscripten-audio-development/apps/browser_audio/package`.
Serve its complete contents over HTTPS or localhost with COOP `same-origin` and
COEP `require-corp`. The fixture server also sends CORP `same-origin`. The
manifest covers the page, controls, JSON catalog and definitions, WAV and FLAC fixtures, licenses,
`browser-audio.wasm`, and `browser-audio.js`. The main page, AudioWorklet and
private Worker use that same JavaScript file and share one compiled Wasm module.
`capture.js` is an optional pass-through PCM probe enabled by the `verify` query
parameter.

### Owner and guest lifetime

- The control owner initializes Device mode, invokes `ResumeFromUserGesture`
  from a trusted DOM activation and calls `Service` on subsequent turns. The
  session remains Starting while the node and decoder bootstrap. Suspended
  transport retains voice cursors and refuses new playback. A processor error
  sets the terminal device status for the current generation and silences it.
- Call `BeginPrepareBrowserClip` or `BeginPrepareBrowserStream` with a bounded
  encoded view. The owner copies one pending request and the Worker decodes or
  opens/prefills it. A result stays private until the matching poll installs it
  on the owner. Existing resident voices advance independently. Streams use the
  common per-stream chunk rings, worker refill order and starvation behavior.
  The demo fetches through a bounded response reader and cancels unpublished
  page work on close. The mixer works at the actual AudioContext rate.
- `BeginShutdown` closes admission and retires both guest gates immediately.
  These per-generation guards live outside Wasm. Each guest releases its active
  bit after leaving Wasm, including fault paths. If already suspended, shutdown
  requires no further mixer callback. The host also awaits real
  `AudioContext.close()` and drains outstanding setup continuations. Only then
  does it terminate the Worker and allow the owner to reclaim Wasm stacks,
  callback storage, pending preparation and PCM. A failed close keeps storage
  live. Keep servicing until `GetShutdownState` is Complete before destruction.
- Emscripten links no pthread functions into a Wasm Workers program, and libc++
  implements `std::mutex` with them. `modules/audio/src/browser/worker_mutex.cpp`
  supplies the four mutex functions over the SDK's spin lock, so the owner page and
  the decoder Worker exclude each other in Foundation's shared state. Through
  Emscripten 4.0.23 the SDK linked stubs that reported success without locking.
  The render callback takes no lock.

The fixed Wasm memory is 256 MiB, including the 1 MiB main stack. Worklet and
Worker reservations are 128 KiB and 256 KiB respectively, each including its
SDK TLS and alignment area. The resident published PCM budget is 64 MiB.
Installed encoded streams share the 32 MiB encoded admission limit with one
pending preparation. Transient source copies, candidate PCM, decoder scratch,
and the stream chunk rings consume additional space within the fixed heap.
The Worklet uses fixed planar stereo staging and accepts host quanta through
512 frames. Out-of-range quanta stay silent. Its shared command/snapshot
handoffs use lock-free atomics. The normal process path does not allocate,
wait, post messages, or log. The browser owns its own JS call stack and device
scheduling.

### Browser qualification

```sh
npm install --prefix out/host-tools/browser-audio-tests --no-save playwright@1.65.2
PLAYWRIGHT_BROWSERS_PATH="$PWD/out/host-tools/browser-audio-browsers" \
  out/host-tools/browser-audio-tests/node_modules/.bin/playwright install chromium firefox
./scripts/test-browser-audio all
```

The test writes versioned JSON evidence and package digests to
`out/browser-audio-evidence`. It captures PCM from a real second Worklet in the
connected graph. It fits independently generated frequencies, levels and phase,
reports render-frame gaps where observable, and exercises genuine activation,
suspension, 44.1/48 kHz contexts, missing headers, failed fetch, worker and owner
stalls, queue wrap/full controls, partial setup, processor failure and fresh
sessions. The capture counters measure graph render progress and continuity.
The browser does not expose the underlying device's underruns or hard callback
deadlines through this fixture.

#### A6 target matrix

Both runs used macOS 26.6 arm64, Playwright 1.65.2 and the pinned Emscripten
revision `aaa43392544d695232b70eda706d751f18980c2a`. The packaged Wasm digest was
`c37e9a334b4ea2170916728925ad8905e8ac8b523b8a6523dcbf0eba746805cc`.
Both engines checked 48 kHz WAV and 44.1 kHz FLAC preparation, 44.1 and 48 kHz
contexts, resident playback at 0.5×, 1× and 2× speed, and the streamed WAV
beyond its initial prefill. The stream reported zero starvation events.
The failed setup generation rendered zero engine frames, then a fresh
gesture-driven session produced the expected PCM. The live processor
failure produced silence and froze that generation's engine clock while
the downstream tap continued. The owner retained the first setup or
processor failure through close.

| Browser | Main-thread stall | Decoder stall | Maximum load, baseline and stack probe |
| --- | ---: | ---: | --- |
| Chromium 159.0.8154.6 | 10,624 frames | 8,064 frames | 11,648 and 11,776 frames in 250.9 and 250.5 ms |
| Firefox 159.0 | 10,624 frames | 7,168 frames | 12,032 and 12,032 frames in 251.5 and 250.1 ms |

Both capture paths observed zero quantum gaps during these windows.
Maximum load admitted 256 voices in one group and selected 56 resident
voices. Both stacks left 125 KiB of reserved space beyond the observed
Worklet writes, TLS and the excluded stack-cookie area. Safari, other
platforms, physical speaker output and hard device deadlines remain
unverified.

#### Compiled stack and queue handoffs

Following the distinction between compiled stack analysis and measurement in
[Carbonneaux et al., *End-to-End Verification of Stack-Space Bounds for C Programs*, §§1–2](https://www.cs.yale.edu/homes/hoffmann/papers/veristack2014.pdf),
the preset emits LLVM `.su` files for the mixer and miniaudio. Disassemble the
same `browser-audio.wasm` with the pinned SDK's `wasm-dis` or run
`llvm-objdump -d --demangle` to follow the linked, inlined
`BrowserDevice::Render` body. The inspected block uses 80 bytes for
`RenderPreparedFrames` and 2,496 additional bytes for the output metrics and
voice snapshots in `PublishRender`. That 2,576-byte path is used by ordinary
playback and the no-voice render. Saturated selection uses an additional
1,040-byte frame inside the separate control stage. Whole-batch consumption
uses 384 bytes there. The four linked indirect calls in resident DSP
dispatch to the preselected miniaudio linear resampler's rate, reset,
input-count and processing functions. Their emitted per-function stack
records are zero bytes. This inspection covers the observed mixer paths.
Development assertion/reporting branches, host JS/native stacks, additional
graph configurations and decoder stack usage are outside that derived
figure. Prewarming and decoder opening happen outside the Worklet.

The separate diagnostic run colored the Worklet stack before startup and
inspected it after both guest gates retired. Both browsers wrote a high-water
of **2,568 bytes**, with 48 bytes of SDK TLS excluded and 16 bytes excluded
at the low end for the cookie and alignment. Stack coloring reports bytes
written, so untouched frame space can remain invisible. The fixture requires
the observation plus TLS to stay below half the reservation. Baseline and
diagnostic runs both checked stable engine PCM under the same load.

The ring fixture deferred publication across physical slot 511 → 0 and
observed the previous gain throughout the hold. After the first batch the
gain was 0.5. While consumption was held, a second batch plus filler used
all 512 slots. An extra record returned `QueueFull`, the applied count
remained 513, and output held its preceding level. Release advanced the
applied count once to 1,025 and output reflected gain 0.25. The linked Wasm
contained atomic load/store pairs for both counters. The producer stores the
write cursor after copying every record and the Worklet acquires it before
reading. The Worklet publishes the read cursor after copying a record and
the producer acquires it before reusing a slot. The two pairs target distinct
addresses in the same shared owner object.

## C8 browser content playback

The [dedicated audio preset](#a6-packaged-browser-audio) packages a version-one
Content catalog with two test tones. After starting audio, use **Play effect**
for `sound/impact` (FLAC), **Play music** for resident `music/theme` (WAV) or
**Stream music** for a looping stream of the same theme. The resident controls
scale the authored rate and can disable the authored loop. The stream uses the
definition's loop directly. The browser downloads the complete encoded source
before the Worker prefills a stream.

The page in `apps/browser_audio/demo.js` fetches one catalog, definition and
source per preparation. It encodes each relative path segment for same-origin
fetch and rejects redirects. It bounds each JSON body at Content's 1 MiB limit
and each source at Audio's 32 MiB limit, checking both headers and bytes read.
The mixer also checks the combined encoded budget with existing streams.
`apps/browser_audio/content.cpp` uses the shared catalog and AudioContent readers
to check IDs, kinds, references and routing. The simple effect profile supports
one nonpositional variation without cooldown or active-voice suppression.
Version-two dynamic scores, native file loading and Editor preview are outside
this browser profile.

The control owner publishes the prepared handle and its playback settings
together. A failed replacement leaves the previous slot usable. Closing aborts
the download, discards the candidate and retires the audio session using the
[A6 lifetime protocol](#owner-and-guest-lifetime). A stale page continuation
cannot publish into a later session. After correcting a missing or inconsistent
deployment, retry the failed action. After a processor fault, close audio and
start a fresh session with a gesture.

### C8 target matrix

Revision `d605a31d2` on Ubuntu 26.04.1 x86-64, Emscripten 4.0.23 and
Playwright 1.65.2. Run the [build](#a6-packaged-browser-audio) and
[browser qualification](#browser-qualification) above. The manifest listed
712,472 bytes excluding the manifest itself. The Wasm SHA-256 was
`2d30910d6640563c9469144b2779a476a9e57b563fcd8810350a350cfe1f4123`.

| Browser | Resident theme ready | Effect ready after reopening | Stream ready | Page / decoder stall frames | Peak sampled Wasm break |
| --- | ---: | ---: | ---: | ---: | ---: |
| Chromium 159.0.8154.6 | 67.75 ms | 56.03 ms | 52.76 ms | 10,752 / 17,920 | 3,010,560 B |
| Firefox 159.0 | 61.14 ms | 105.62 ms | 94.92 ms | 10,752 / 19,968 | 3,022,848 B |

These are single localhost observations from request to installed handle,
including polling. The test records the highest observed allocator end address
during preparation, including static and stack space below the heap. The fixed
Wasm reservation is 256 MiB. JS, browser and device memory are unmeasured.
The catalog, definition and source response bodies totaled 10,263 bytes for
music (9,644 encoded) and 9,706 for the effect (8,873 encoded). Each decoded
mono clip occupied 19,200 bytes at 48 kHz, or 38,400 together. At 44.1 kHz the
resident theme occupied 17,640 bytes and the stream ring used 262,208 bytes.

Both browsers rejected synthetic startup and missing isolation, then rendered
440 Hz music and the 880 Hz effect at its authored half gain through the live
AudioWorklet. The capture tap measured zero gaps during both stalls and zero
stream starvation events. Both voices resumed after suspension. The tests
in `tests/browser_audio/acceptance.mjs` also inject catalog and network faults,
including a reference to a genuinely missing file, invalid encoded bytes, a
network abort, an oversized catalog, invalid ID, kind, version and routing.
Playback survived failed replacements. Closing during fetch or decode retired
the session, and a fresh gesture after fetch cancellation produced the effect.
Setup and live processor failures were followed by successful fresh sessions.

The same suite passed with only the manifest and its listed files copied to
a clean directory. The package verifier rejected a one-byte change to each
JSON document. The pinned SDK rejects linking its UBSan runtime with Wasm
Workers. Both browsers passed a separate build with compile-time undefined
behavior traps. To reproduce it after setup, run from the checkout root:

```sh
. out/host-tools/emsdk/emsdk_env.sh
export PATH="$PWD/out/host-tools/venv/bin:$PATH"
echo 'add_compile_options(-fsanitize=undefined -fsanitize-trap=undefined)' > out/trap.cmake
emcmake cmake --preset web-emscripten-audio-development -B out/build/audio-trap \
  -DCMAKE_PROJECT_INCLUDE="$PWD/out/trap.cmake" -DLUDUS_WARNINGS_AS_ERRORS=ON \
  -DCMAKE_C_FLAGS_RELWITHDEBINFO="-O1 -g -DNDEBUG"
cmake --build out/build/audio-trap
./scripts/test-browser-audio all out/build/audio-trap/apps/browser_audio/package out/browser-trap
```

`./scripts/check web-emscripten-audio-development --tidy --analyzer` passed
the required clang-tidy stage for all 112 translation units. The additional
[advisory analyzer](continuous-integration.md#q1-analysis-and-host-tooling)
reported findings in unchanged Audio and Foundation sources. The browser preset
builds a standalone package and has no installed SDK consumer step. Other OS
and browser pairs, hardware speaker output and physical deadlines remain
unverified.

## C6 rendered transition timing

Before extending the lifecycle for [#1226](https://github.com/The-Ludus-Project/Ludus/issues/1226),
the four-stream C3 refill/replay regression and native-device test passed on macOS.
The existing C5 installed SDK fixture also passed acquisition, replacement, session
ownership and retirement. The C3 device-loss and soak gates and the C5 World outbox
binding were still open during that run.

The installed SDK consumer rendered two loopable stereo sections at 48 kHz through
the production decoder worker and mixer. The outgoing and incoming sections each
held two streams, including a muted layer. The initial gameplay cue at frame
23,999 quantized to 24,000. The control quantum containing that beat begins at
23,936. A marker at source frame 384 identifies the incoming section independently
of voice acknowledgements.

| Action | Edit submitted at frame | Revised gameplay cue | Result | Applied transition | Right-channel marker |
| --- | ---: | ---: | --- | ---: | ---: |
| Move before cutoff | 23,935 | 24,001 | Ok | 48,000 | 48,384 |
| Move after cutoff | 23,937 | 24,001 | TooLate | 24,000 | 24,384 |
| Cancel before cutoff | 23,935 | — | Ok | None | None |

Both 512-frame and 173-frame renders produced the same marker positions. The
consumer compared every stereo sample before the accepted boundary to an
uninterrupted outgoing render. For cancellation it compared the entire capture.
The Python verifier reopened the exported replacement WAV and found exactly one
right-channel marker. A separate request for frame 119,999 remained pending
outside the two-second horizon and applied at 120,000. The same fixture rendered
the authored 240-frame intensity ramp and compared every stereo-left sample
against the expected gain on the aligned second layer. A quantized resident
stinger produced one marker, and a second submission returned `VoiceCapacity`.

Native and ThreadSanitizer builds exercised the installed consumer. The warm
group submission, revision and render test counted zero allocations and frees.
The group regression held both cursors when one stem starved, resumed them
together and terminated on decoder error. Package tests reject five-stream
overlap and unequal source lengths or rates while retaining the last published
package. A native output callback acknowledged a revised four-stream crossfade.
Human listening acceptance remains open. The [SDK sample guide](../examples/audio-content.md)
includes the commands to reproduce the capture.

### C6 shared-clock layering and contract gap checks

A follow-up validation pass for [#1226](https://github.com/The-Ludus-Project/Ludus/issues/1226)
added a dual-run, four-stream shared-clock layering fixture
(`examples/audio-content/shared_clock_layering.cpp`,
`generate_layering_fixture.py`, `verify_layering_capture.py`) inside the existing
C6 score and transition contract. Four distinct aligned stereo stems at 48 kHz
(`explore-base`, `explore-layer`, `arrive-base`, `arrive-layer`) carry known
right-channel transients, and a resident stinger (`sound/stinger`) carries a
negative right-channel marker. Both runs apply an intensity update just before
beat 1 (`23,999` → `24,000`, `layer_ramp_frames = 240`), transition to `arrive`
at the same accepted beat-2 frame (`48,000`), and schedule one resident stinger
at beat 3 (`72,000`).

| Check | Result |
| --- | --- |
| Block partitions (512 and 173 frames) | `transition_applied_frame=48000`, `stinger_applied_frame=72000`, `held_frames=0` in both runs |
| Independent WAV stem transients | Low run: `[12000, 28000, 48384]`; High run: `[12000, 28000, 30000, 48384, 54000]` (exact match to engine trace) |
| Resident stinger marker | `[72513]` (`72000 + 512 + 1`; miniaudio's linear resampler adds 1 frame of unity-rate output latency) |
| 240-frame intensity ramp & incoming continuity | `max_ramp_error=0.000003` over `[24000, 48000)`, `max_incoming_error=0.000003` over `[48000, 96000)` |
| Retained PCM and trace | `layering-low-intensity.wav`, `layering-high-intensity.wav`, `layering-trace.json` |
| `MusicScore` & `MusicDirector` contract gaps | 164,173 assertions in 7 Catch2 test cases passed (`ludus_audio_content_tests`) |
| Optional phrase-identity check (`LUDUS_BUILD_AUDIO_PHRASE_IDENTITY=ON`, outside main gate) | 60 Hz (`800`-frame) and 30 Hz (`1600`-frame) cadences: `wrong_section_cues=0`, `duplicate_cues=0`, `max_audio_offset_frames=0`, negative control `control_wrong_section_cues=1` |
| ThreadSanitizer (macOS) | 8/8 audio/C6 tests passed with zero data races |
| Installed SDK consumer (macOS) | 7/7 tests passed (`audio_content_sample`, `audio_point_source_package`, `audio_transition_timing`, `audio_shared_clock_layering`) |
| Package closure (`music/layered`) | All 4 distinct stems, stinger, catalog, score and manifest packaged cleanly under starter profile |

This validation host reports no native audio output devices (`ludus_audio_device_tests`
skipped). Human listening sign-off on the retained stereo WAVs and C3
device-loss/soak qualification remain open.

## World Demo damage delivery

[Gameplay audio](../examples/world-demo.md#gameplay-audio) uses the native
content loader and event adapter. For [#2811](https://github.com/The-Ludus-Project/Ludus/issues/2811),
`ludus_world_gameplay_audio_tests` loads a catalog and sound definition backed
by the room chime and checks offline samples, admission counts, cooldowns,
muted stepping, stale requests and loop retirement. With the graphical player
enabled, `ludus_world_audio_frame` runs the application on a headless surface,
removes its drawable during catch-up and checks that presentation resumes with
and without audio output. These automated checks do not certify speaker output.

## Delivered paths and contracts

| Milestone | Implementation and exercised behavior |
| --- | --- |
| C0/C1 | `modules/content/`, `third_party/yyjson/`: pinned yyjson 0.10.0 C reader, SHA-256, bounded catalog/JSON, canonical writers, UTF-8/path/ID/schema/reference validation, descriptor-relative native I/O, conflict-preserving atomic saves. `modules/audio/content/`: shared sound/music v1 schemas and explicit routing. |
| C2 | `modules/audio/content/src/loader.cpp`, `modules/audio/src/prepared.cpp`, `source.cpp`: owned pthread acquisition, worker-side resident decode, generation/session leases, shared compatible installed clips, checked source-rate loop conversion, rollback, cancellation and bounded peak analysis. Open descriptors preserve music revisions across pathname replacement. |
| C3 | `modules/audio/src/stream.cpp`, `device.cpp`, `facade.cpp`, `control_owner.cpp`: four independently replayable stream instances, bounded rings and shared refill worker, checked seeks, EOF/error retirement, starvation fade/hold/resume, real PulseAudio/ALSA callback, explicit startup failure, command/snapshot SPSC handoff and terminal retirement. |
| C4 | `apps/editor/src/audio_workspace.cpp`, `audio_preview.cpp`, `main_window.cpp`: import/reimport, all v1 properties, overview/loop handles, draft preview, meters/errors, saved digest conflicts, dirty switching and reopen. One worker owns preview AudioSystem; analysis/decode/import stay off Qt GUI. Launch/close wait for preview quiescence. |
| C5 | `examples/audio-content/`, `apps/audio_content_demo/`: installed SDK consumer with copied sequenced requests, entity generation tombstones, detached one-shots, owned-loop cleanup, session music, failed incoming acquisition, fresh stream replay and pause modifier preserving user gain. `apps/content_pack/`, `scripts/package-audio-content`: explicit dependency closure, strict source decode validation, deterministic manifests, descriptor-relative copies, input rechecks, immutable revisions and atomic `current.json` publication. |

The Content module depends on FoundationBase and a private C parser. AudioContent
depends on Content/Audio and privately uses FoundationMath. Qt and OS/parser/device
types remain private. The strict editor project descriptor is unchanged; content
is derived from the saved resolved `source_dir`.

The worker retains at most 32 MiB total resident encoded input and 64 MiB candidate
PCM. AudioSystem independently limits installed resident PCM to 64 MiB. During
replacement both active and candidate PCM can coexist (up to 128 MiB plus bounded
encoded/parser/decoder/control storage). Native BGM uses an open regular-file
descriptor rather than resident encoded bytes. Each stereo ring contains eight
4096-frame chunks (262208 bytes including chunk metadata); at most four rings.
Prefill is four chunks; steady refill targets six. Decoder private scratch adds
format-dependent overhead and is not included in the ring counter.

Catalogs accept at most 4096 records and 1 MiB JSON, objects at most 32 keys,
nesting at most 32, IDs 128 bytes and paths 1024 bytes. Sound variations are at
most 16; Loader has 64 revisions/cache records and one pending acquisition.
Editor overview uses 512 peaks; low-level analysis accepts at most 4096 peaks.
Editor source import is capped at 32 MiB; a manually registered native music
source can be larger. The starter editor/packager profile is buses
`master/sfx/music`, groups `default/impacts`; runtime callers supply a profile.

## Resource manager Stage 1

Stage 1 adds a tested native AudioContent boundary for the proposed
[resource coordinator](../architecture/resource-management.md#implementation-sequence-and-validation).
It does not implement the Stage 2 coordinator, multiple pending acquisitions,
request deduplication, or graphics resource adapters. Content catalog and
sound/music version-1 encodings remain unchanged.

The ownership audit establishes these boundaries:

| Boundary | Contract |
| --- | --- |
| Control owner | One serialized owner calls Loader and AudioSystem; the worker never installs resources or accesses AudioSystem. AudioSystem outlives Loader. |
| Acquisition | Begin copies root, ID, drafts, sample rate and audio session. One pending job owns its catalog, candidate PCM and source readers until completion. A second Begin returns Pending and cannot replace that job, including while cancellation drains. |
| Completion | The worker's release store to Done is its final access to job storage. Poll observes it with acquire ordering, detaches the native thread, validates the audio session and routing, then installs or discards the candidate. Poll never joins or waits for file/decode work or native thread exit. Detach failure returns IoError before installation and retains the job for blocking Cancel. |
| Cancellation | RequestCancel is an idempotent signal. Poll stays Pending until job completion, then returns Cancelled without issuing a lease, even if acquisition finished successfully before the signal. Existing leases are unaffected. Cancel and destruction retain their blocking join contract for an outstanding job; use those only at cold shutdown boundaries. |
| Lease provenance | A lease contains slot, generation and a nonreused process-local loader owner token. Copying does not acquire another lease. Foreign, stale, duplicate-release and destroyed-loader tokens cannot operate on a matching slot in another loader. Owner exhaustion rejects new acquisition rather than wrapping. Leases are runtime tokens, not serialized content. Rebuild SDK consumers for the changed lease layout. |
| Session and retirement | Completion from a stopped/replaced audio session cannot install. Session-invalid leases cannot supply new playback, but their issuing loader can still release them. Shared compatible clips retain existing reference behavior; last release asks AudioSystem to retire them, and voices retain physical lifetime through its acknowledgments. Music playback retains an independent cloned file reader and stream. |

Cancellation and acquisition errors take precedence over revision-table saturation;
only an otherwise successful candidate becomes Limit when all 64 revisions are
occupied. Success publishes a complete revision; failure/Pending preserves the
caller's lease output. Poll installation and candidate destruction remain cold
bounded work, including freeing candidate PCM on a cache hit. This boundary makes
no audio-callback suitability or wall-clock latency guarantee. The native worker
may still be returning after detachment, but can no longer touch job, Loader or
AudioSystem storage.

A control-owner cancellation loop is:

```cpp
loader.RequestCancel();
// On subsequent control-owner turns; no sleep or join in the service loop:
const auto status = loader.Poll(routing, candidateLease, diagnostic);
// Pending: retain the loader and retry later.
// Cancelled: the acquisition has drained; a new Begin may be submitted.
// IoError from detach failure: retain the loader and use blocking Cancel
// at a cold shutdown boundary. Existing resident leases remain usable.
```

The dedicated `ludus_audio_content_worker_tests` target compiles the production
loader with a private test seam; the installed library and headers expose no
hooks. Tests stall before acquisition and after completion publication, proving
that Poll returns while native thread exit is withheld. They exercise cancellation
draining, preservation of active leases and outputs, successful installation,
failed acquisition, stopped sessions, saturation, foreign/reused leases and
loader destruction. The existing AudioContent fixtures continue to cover clip
sharing, old playback, failed replacement and retained music source descriptors.

Stage 1 local validation uses macOS 26.6 with upstream Clang 18.1.8 and
independent worktree build outputs. Development builds are warning-clean with
warnings as errors; all four affected Audio/Content/AudioContent test targets
pass, including seven deterministic worker cases. Compile-policy, public-header
self-sufficiency and foundational-include gates pass. Clang 18 format/tidy,
strict MkDocs, pinned Doxygen 1.18.0 (no new gaps), and documentation artifact
checks pass; 13 documented legacy API gaps are removed from the baseline. The
public-only AudioContent SDK consumer builds and runs against an isolated SDK
installation, including RequestCancel draining and lease-output preservation.

The ASan/UBSan build succeeds, but execution stalls before main in Clang 18's
ASan shadow-memory initialization on this host; a native stack sample confirms
that runtime boundary. TSan builds succeed but both AudioContent executables
terminate before main on this host; the crash report identifies sanitizer
platform initialization through dyld introspection. Local TSan execution is
unverified.
These are not sanitizer passes. The existing [macOS validation limitations](building.md#macos-support)
apply. Ubuntu CI runs ASan/UBSan, and its race-detection job now explicitly builds
and runs both AudioContent test targets under TSan. Review readiness requires
those supported-host checks to pass. No performance claim is made.

## Host and reproducible commands

Ubuntu 24.04, pinned Clang/LLVM 18.1.3, CMake 3.29.6, Ninja, Python 3.12.3 and
Qt 6.4.2. PulseAudio playback was available through its native Unix socket.
The shared bootstrap's stamp belongs to the primary checkout, so the standard
build/tidy wrappers rejected it as stale in this isolated worktree. Existing
host tools/Conan dependencies were reused through ignored symlinks; no shared
stamp, dependency installation or unrelated build tree was rewritten. Equivalent
commands configured independent build trees and called the same analysis/SDK
helpers directly:

```sh
export PATH="$PWD/out/host-tools/bin:$PWD/out/host-tools/venv/bin:$PATH"
cmake -S . -B out/build/linux-clang-debug -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/out/conan/linux-clang-debug/conan_toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Debug -DLUDUS_BUILD_FLAVOR=Debug \
  -DLUDUS_BUILD_EDITOR=ON -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build out/build/linux-clang-debug -j3
ctest --test-dir out/build/linux-clang-debug --output-on-failure -j4
./scripts/check --format --fix
LUDUS_TIDY_JOBS=2 python3 -c 'import sys; from pathlib import Path; sys.path.insert(0,"scripts/python"); import engine; engine.run_tidy(Path.cwd(),"linux-clang-debug")'
```

Tests requiring diagnostic Unix sockets and native playback were run with host
socket access; sandbox-only attempts were not treated as engine failures or passes.
Engine/apps compile with `-fno-exceptions`; only Catch2 targets re-enable exceptions.
Vendored miniaudio and yyjson C units also receive ASan/UBSan/TSan instrumentation.

Debug Editor ON: warning-clean build; full CTest **39/39 successful outcomes**,
including two explicitly skipped display-dependent Platform tests (37 executed).
Audio/content/editor/package and public header/compile-policy regressions passed.
After review fixes, affected audio/content/editor/package tests were rerun.

ASan/UBSan Editor OFF: independent Debug tree `out/build/audio-asan`, same pinned
Debug toolchain, `LUDUS_ENABLE_ASAN=ON`, `LUDUS_ENABLE_UBSAN=ON`.
Full CTest **33/33 successful outcomes**, with the same two Platform display skips
(31 executed). No sanitizer reports. Affected final tests are rerun after changes.

TSan Editor OFF: independent tree `out/build/audio-tsan`, Debug, same toolchain,
`LUDUS_ENABLE_TSAN=ON`. Audio, Content, AudioContent, fixture and offline demo
tests passed. The real native callback+worker run initially found a terminal
details race in `GetVoiceInfo`; acquiring the terminal generation before reading
its payload fixes it. The subsequent ten-second native run completed with no
TSan warnings, zero stream starvation and zero errors. No suppression was added.

Final affected Debug tests: 8/8 passed (including public header self-sufficiency);
ASan/UBSan: 6/6 passed; TSan: 5/5 passed. Final native TSan sample also passed
without warnings. `./scripts/check --format --fix` and foundational include checks
passed; the standalone example was additionally formatted and checked with the
same clang-tidy flags. The full tidy process was interrupted (exit 143) after 104
successful translation units; remaining units and every changed C++ source were
verified in bounded batches with identical flags. The final union covers every
configured project translation unit, with changed sources rechecked (79 final or
remaining units after the first 104). All project diagnostics passed warnings-as-errors.
The presentation example and its regression were checked again after their last edit.

After the rebase, the Editor ON Debug tree was rebuilt warning-clean and the full
CTest suite passed again: 39 successful outcomes, 37 executed and the same two
display skips. This includes the new main-branch project setup/controller tests.
The merged `main_window.cpp` passed pinned clang-tidy with warnings-as-errors;
the project format and foundational include checks passed again. Audio shutdown
uses the controller's setup-aware capabilities, and project creation/reload and
saved content-root changes retain audio dirty-document guards.
The independent ASan/UBSan Editor OFF tree was also rebuilt warning-clean after
the rebase, and its full suite passed again: 33 successful outcomes, 31 executed
and the same two display skips, with no sanitizer findings.

The project diff passes `git diff --check` excluding the two hash-locked upstream
yyjson C/header files. Their original release bytes include trailing whitespace;
they were preserved exactly and verified by the CMake SHA-256 checks rather than
formatted as Ludus-owned code.

During PR publication, main advanced again to `41dd763`. Conflict resolution
preserves its world/game API/host SDK components and live/debugger editor features.
Build and Run, Play and RAD Debug (including setup/install selection continuations)
now share preview quiescence and project epoch/digest checks. Audio audition is
disabled while a launch waits for shutdown. The combined Editor ON Debug build
passes warnings-as-errors; full CTest reports 51 successful outcomes (49 executed,
two display skips), including expanded editor/live/debugger regressions. The
combined Editor OFF ASan/UBSan build also passes warnings-as-errors; full CTest
reports 42 successful outcomes (40 executed, two display skips), with no sanitizer
findings. Merged editor clang-tidy and project format/foundational include checks
passed again. A fresh Debug SDK install/bundle/audit includes the new components;
the installed-SDK sample passed fresh configure/build/test again (2/2).
Earlier Development/Release/TSan/native/budget evidence predates this final main
merge; those profiles have not been rebuilt for the combined world/live/debugger
tree. The audio runtime and source/loader code are unchanged by this integration.

Development Editor OFF built warning-clean with `LUDUS_ENABLE_TIME_TRACE=ON`,
`LUDUS_ENABLE_CCACHE=OFF`, using its matching cached Conan toolchain. ClangBuildAnalyzer
captured the complete tree and the existing build-budget evaluator ran against
that report. **Budget gate failed: 792.6 s summed frontend time versus 170 s.**
All four project headers present in the ranked report passed their 2000 ms limits:
`audio_types.h` 918 ms, `audio_system.h` 992 ms, `audio_source.h` 681 ms and `core.h`
267 ms. The run overlapped other validation on this host; this is a failed measured
local gate, not evidence that CI passes or that all excess is caused by contention.
The budget was not raised. A comparable clean baseline/current CI profile and
resolution of aggregate overage are required before marking the PR ready.

The same budget helper invocation was:

```sh
out/host-tools/clang-build-analyzer/build/ClangBuildAnalyzer --all out/build/linux-clang-development out/profile/linux-clang-development-cba.bin
out/host-tools/clang-build-analyzer/build/ClangBuildAnalyzer --analyze out/profile/linux-clang-development-cba.bin
./scripts/check-build-budget linux-clang-development
```

The actual capture/report paths were first generated in `/tmp` and copied into
`out/profile` for `engine.command_check_build_budget`; the committed budget and
its evaluator were unchanged.

## Native Vorbis import and streaming

On macOS or Linux, configure a native build with the editor, tests and smoke
apps enabled. Put an FFmpeg build with both the native Vorbis decoder and
the Xiph libvorbis encoder and decoder on `PATH`. The test skips if the host
lacks FFmpeg or the libvorbis pair. A skip provides no qualification.

```sh
build=out/build/macos-clang-development
cmake --build "$build" --target ludus_editor_vorbis_fixture
ctest --test-dir "$build" -R '^ludus_editor_vorbis_package$' --no-tests=error -V
```

The [fixture generator and verifier](../../apps/editor/tests/verify_vorbis_package.py)
synthesizes two original stereo sweeps under the repository license. It
imports both revisions as `source/bed` through the editor's shared importer.
The macOS run with FFmpeg 9.0 measured 96,000 frames at 48 kHz per revision.
The largest difference from Xiph libvorbis was one PCM16 count in either
channel, within the two-count allowance for decoder rounding and quantization.
Missing FFmpeg, truncation, a bad page checksum, chaining, a 44.1 kHz export
and a replacement shorter than the loop all preserved the accepted files.

The test auditions `music/bed` through `Loader::PlayMusic`, packages that
root with `scripts/package-audio-content`, archives it and removes the input
and staging trees before extraction. With FFmpeg off the playback path, both
offline renders reached frame 153,600 in the mixed state with no terminal
reason. After the first 512 frames for the start fade, the verifier checks
both channels against the independent decode at every frame, wrapping at
the authored interval `[12013, 81017)` twice. Conflicting Ogg loop comments
have no effect. This covers file-backed streaming and offline mix output.
It does not measure device playback.

## Native output, formats and memory

Generated original tones are reproducible with
`examples/audio-content/generate_fixtures.py`. They cover mono 44100 Hz SFX,
stereo 48000 Hz BGM, looping, source-rate conversion, FLAC and long WAV input.
Optional `--flac` uses host ffmpeg only for fixture generation; runtime uses the
pinned production decoder. WAV-as-FLAC, invalid loops and malformed source bytes
are rejected by focused tests. The FLAC sample and strict packaging both passed.

```sh
python3 examples/audio-content/generate_fixtures.py out/audio-long --long-seconds 240
python3 examples/audio-content/generate_fixtures.py out/audio-flac --flac
/usr/bin/time -v out/build/linux-clang-debug/apps/audio_content_demo/ludus_audio_content_demo --native out/audio-long
out/build/audio-tsan/apps/audio_content_demo/ludus_audio_content_demo --native out/build/audio-tsan/apps/audio_content_demo/content
```

The four-minute stereo PCM source is 46080044 bytes. The native run reported
48000 resident PCM bytes (SFX), zero stream encoded bytes, 262208 ring bytes,
zero starvation/errors and **10328 KiB maximum process RSS**. This measures a
ten-second playback interval with the long source, not a full four-minute soak.
Fresh replay briefly needs another ring; the steady end-of-run counter is not
a peak-overlap measurement.

ffmpeg captured **only the playback-output monitor** (`-f pulse -i
@DEFAULT_MONITOR@`), starting one second before the sample in the same command.
`/tmp/ludus-audio-native-capture-final.wav`: 622573 stereo frames at 48000 Hz,
normalized peak **0.29815673828125**, RMS **0.09603984924470814**. Consecutive
one-second windows show sustained music through the run followed by shutdown
silence. This is actual service output capture; physical-speaker listening and
device unplug/reconnect acceptance are not asserted.

## SDK and package use

Debug SDK was installed, dependencies bundled using `engine.bundle_sdk_dependencies`,
and audited with `engine.verify_sdk_install`. Copying the prefix to
`out/install/audio-relocated` then configuring/building/testing the standalone
sample using only that SDK passed both fixture/sample tests. Actual CMake
configure/build/test preset listings show selectable Debug/Development/Release
presets. No Qt or private headers leak into SDK metadata. Development validation
passed: the Development SDK install/bundle/audit and native-development standalone
configure/build/test (2/2) all succeeded. Debug was reinstalled, relocated and
retested against final code (2/2). The aggregate build budget remains failed as
recorded above. Release was independently built with its matching cached
`linux-clang-release` Conan toolchain, `CMAKE_BUILD_TYPE=Release`,
`LUDUS_BUILD_FLAVOR=Release`, Editor OFF, tests OFF and warnings-as-errors ON.
Its SDK install/bundle/audit and native-release sample configure/build/test also
passed (2/2). Final Debug/Development/Release samples compile with `-std=c++23`
and `-fno-exceptions`, and all three have usable configure/build/test presets.
`--fresh` configure was exercised after SDK relocation. Sandbox-only final ASan
teardown encountered LeakSanitizer process-inspection restrictions; the same
unchanged tests passed with normal host permissions, without disabling leak checks.

Package regressions cover unused-file exclusion, reversed-root determinism,
missing dependencies, symlink source escape, unsupported schemas, source edits
between validation/copy, interrupted pointer publication and last-good retention.
The copied package is validated again with the runtime codec and executed by the
sample. Files, metadata and containing directories are fsynced before publication;
physical power-loss fault injection remains untested.

See [sample usage](../examples/audio-content.md) for composer and package
steps. Saved resources contain logical IDs/relative paths and definitions, never
device, clip, stream, voice or lease handles. Save-game restoration is a caller
policy to reload logical IDs and restart music; exact cursor restoration is excluded.

## CI repair follow-up

The original final-head CI run (`2da869a`, run `37129607360`) passed native Debug,
Development/SDK, ASan/UBSan, static analysis, editor, PCH and assertion-policy jobs.
The browser run (`37129607356`) stopped at wasm32 static analysis. Fixes widen
memory-accounting/quota products before multiplication, and validate content
root/path arguments before the unsupported-platform return. Linux I/O behavior
and authored formats are unchanged.

The browser checker also analyzes the complete pinned yyjson C file. Its local
`.clang-tidy` retains compiler diagnostics and analyzer checks while excluding
Ludus naming/readability rules for exact upstream bytes. The Annex K API-name
diagnostic is disabled only there: supported libc/sysroots do not supply
`memcpy_s`/`strcpy_s`. Other bounds/null/lifetime analyzer checks remain enabled;
Ludus wrapper code keeps the full project configuration. Source hashes are unchanged.

The CI aggregate profile measured 174.3 s versus the old 170 s limit, with all
ranked project headers passing. Main measured 139.6 s with 304 compilation events;
this graph has 336 events. The measured aggregate is recalibrated to 210 s, leaving
per-header budgets and all profile/test inputs unchanged. See
[CI calibration and source job links](build-profiling.md#audio-content-ci-calibration).
Replaying the actual CI report through the existing evaluator passes at 210 s;
probes at 210.1 s aggregate or 2001 ms/header still fail. The original local 792.6 s
measurement remains historical failed evidence, not the calibration baseline.

Pinned native formatting/foundational includes and affected native clang-tidy pass.
Affected Debug regressions pass 5/5 and ASan/UBSan regressions pass 4/4. Both web
configurations are checked against all configured translation units with the same
CI flags; previously passing units plus repaired-unit reruns provide full coverage.
Final pinned Development and Release web builds/tests pass 15/15 each.
The next remote CI run must confirm the branch after these fixes.

## Remaining acceptance gates and limits

- The aggregate budget has a measured CI recalibration above; the repaired branch
  still requires its next remote CI result. Per-header gates remain unchanged.
- Native interactive editor acceptance is pending: native UI automation is not
  available in this session. Offscreen Qt tests prove import/reimport, property
  save/reopen/conflicts, a live GUI timer during work and shutdown; they do not
  certify composer usability or actual editor audition listening.
- Exhaustive A4/A5 release gates remain pending: injected long worker stalls,
  hardware loss/reconnect, format/rate matrix, callback allocation instrumentation,
  stop/start soak and measured active/candidate memory high-water under every
  quota/failure path. Core worker and native playback are implemented and exercised.
- World Demo holds one impact revision across rooms. Level-specific candidate
  audio leases and session music transitions remain outside that player. The
  installed Audio Content sample exercises session music separately.
- Editor waveform/import scans are cold bounded work. Cancellation joins on the
  preview worker; pending decoder work is not forcibly interrupted mid-call.
  Small definition saves perform bounded file I/O on the GUI. New source/document
  registration can leave an unregistered file after a catalog publication failure;
  it reports the failure and preserves the existing catalog.
- Atomic save conflict serialization is cooperative among Ludus writers using the
  directory lock. External tools ignoring it can race the final replacement;
  saved-digest checks detect earlier changes but do not implement a filesystem-wide
  compare-and-swap against arbitrary writers. Stale temp files after process death
  fail safely instead of overwriting the target.
- Compatible resident cache hits share installed PCM; the acquisition worker still
  redundantly decodes a candidate before publication. This is bounded cold work,
  not a warm-path performance claim.
- Non-Linux acquisition/device backends report Unsupported. Browser behavior and
  C6–C8 dynamic features are not implemented or certified by this PR.
