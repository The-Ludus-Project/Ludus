# Audio content sample

This is a standalone game-owned consumer of `Ludus::AudioContent` and
`Ludus::Resources`. It loads
stable sound/music IDs, demonstrates copied outbox requests with entity
generations, and plays resident SFX with file-backed looping BGM. The source
checkout, Qt editor and DAW are not runtime dependencies.

The Stage 2 sample composes a private sound adapter with the resource coordinator.
Game and preview scopes request the same sound; cancelling preview leaves the game
request successful. Game code retains a move-only exact-version lease while using
the sound descriptor. Music remains an independent AudioContent playback instance.
See the [implemented Stage 2 profile](../architecture/resource-management.md#implemented-stage-2-profile)
for fixed capacities, peak reservation accounting, owner lifetime and the adapter's
single pending/resident sound limitation. Use an immutable packaged content root
throughout a session. Shutdown must drain the coordinator before its adapter goes
away. Cold process cleanup joins any outstanding acquisition through the legacy
Loader boundary; frame-loop request cancellation and manager shutdown remain
polling-based. This sample's adapter exclusively owns resident clips in its AudioSystem.

## Build with an installed SDK

Use the pinned CMake 3.29+, Ninja and Clang 23. Set `LUDUS_SDK_DEBUG` to the
installed Debug SDK directory. From the Ludus checkout root, enter the sample:

```sh
cd examples/audio-content
cmake --list-presets=configure
cmake --list-presets=build
cmake --list-presets=test
cmake --preset native-debug
cmake --build --preset native-debug
ctest --preset native-debug
out/debug/audio_content_sample --native out/debug/content
```

The Development and Release presets use `LUDUS_SDK_DEVELOPMENT` and
`LUDUS_SDK_RELEASE`, respectively. Match the SDK's build flavor to the consumer.
No shader tools are required by this sample. For IDE use, select the same CMake
executable and enable preset mode; keep host SDK/tool paths in local settings.
The full SDK's system prerequisites still apply during CMake package discovery.
After moving/changing an SDK or toolchain, configure with `cmake --fresh --preset
native-debug` (or the corresponding profile) to clear stale package/tool caches.

`--offline` runs a deterministic production-renderer smoke test without a device.
`--native` runs for approximately ten seconds and requires a working Linux
PulseAudio or ALSA playback service. It reports startup failure explicitly.

## Composer workflow

1. Export mono/stereo WAV or FLAC from REAPER or another DAW. Keep the DAW project
   separately. For a MIDI score, [import it with the SDK](../architecture/midi.md#import-a-cue-into-content)
   and continue at step 4 with its source ID.
   For an existing 48 kHz stereo Ogg Vorbis bed, follow the
   [native import steps](../architecture/audio-authoring.md#import-an-ogg-vorbis-bed).
   The editor converts it to PCM16 WAV using FFmpeg.
2. Open a game project in the optional Ludus editor. Its **Audio content** dock
   uses `<resolved source_dir>/content/catalog.json`.
3. Choose **Import audio**, select the export and give it an ID such as
   `source/impact`. Reusing that ID replaces its registered source revision
   while preserving the ID. The catalog path identifies the new artifact.
   Editor imports are limited to 32 MiB per input and output.
4. Choose **New sound** or **New music**, give the definition an ID, and enter
   registered source IDs. Sound variations are comma separated (maximum 16).
   The starter editor profile uses buses `master`, `sfx`, `music` and groups
   `default`, `impacts`, `accents`. Games supply their own explicit routing profile.
5. Set gain, priority and looping. Sound also exposes rate, spatial defaults,
   cooldown and active suppression. Loop points are source frames; left/right
   mouse dragging sets beginning/end in the waveform overview. For variations,
   a shared loop requires matching source rates and valid bounds in every file.
6. **Play draft** auditions without saving. A failed candidate keeps the previous
   admitted preview; the message identifies the failure. **Stop** stops preview.
7. **Save audio** writes canonical JSON with a saved-digest conflict check.
   Close/reopen or **Reload** reads those same runtime definitions. Dirty switching
   offers save/discard/cancel. Reload unsupported versions without rewriting them.

Native draft audition is lazy and runs in a separate audio session with its own
worker and control owner. In-game stereo pan and attenuation use the listener
pose supplied by the game. Game launch waits for preview shutdown. Interactive GUI acceptance is still pending; see
[implementation evidence](../development/audio-content-evidence.md).

## Package explicit roots

After building the engine's native tools, run from its root:

```sh
scripts/package-audio-content \
  --validator out/build/linux-clang-debug/apps/content_pack/ludus_content_validate \
  --content examples/audio-content/out/debug/content \
  --output out/audio-release sound/impact music/theme
```

The command prints an immutable revision directory. Pass that directory to the
sample as its content root. `current.json` identifies the last completed revision.
Only the requested sound/music definitions and their source dependencies are
included, with relative paths and SHA-256 digests. Missing/invalid/changing inputs
leave the previous publication usable. Copy the sample executable plus the
revision directory and required SDK/system license notices for delivery.

From `examples/audio-content/`, generated tones can also exercise longer or FLAC input:

```sh
python3 generate_fixtures.py out/long --long-seconds 240
python3 generate_fixtures.py out/flac --flac
```

The optional FLAC fixture generation uses host `ffmpeg`; playback has no ffmpeg
dependency. To ship a MIDI score, [import it](../architecture/midi.md#import-a-cue-into-content)
and package the Music definition that uses it. The package holds the rendered WAV only.
Runtime MIDI synthesis and tracker playback remain outside this sample.
To exercise packaged sound and music in Chromium or Firefox, follow the
[browser audio example](../development/audio-content-evidence.md#c8-browser-content-playback).

## Qualify point-source stereo from a clean package

Build the source tree's native `ludus_content_validate` target. In
`examples/audio-content`, configure the installed-SDK sample with that tool's
absolute path, then build and run the package test.

```sh
cmake --preset native-development -DLUDUS_AUDIO_CONTENT_VALIDATOR=/path/to/ludus_content_validate
cmake --build --preset native-development
ctest --preset native-development -R '^audio_point_source_package$' --no-tests=error -V
```

Set `LUDUS_SDK_DEVELOPMENT` as described above. The test generates a looping
mono `sound/point-tone`, packages only that sound and its WAV, deletes the
authored source directory, and launches `audio_content_sample --offline
<revision-directory> --point-source`. The sample plays the resolved sound
descriptor through Audio. The in-memory Audio DSP test tagged `[point-source]`
runs the same pose schedule with an equivalent WAV.

### Signal measurements

The sound is a 1 kHz, 48 kHz PCM tone with 0.5 peak amplitude, 0.5 voice gain
and 0.5 SFX bus gain. The default listener faces −Z with +Y up. The emitter
starts at `(3, 0, -4)` meters and the listener starts with panning at the
world origin and attenuation at `(0, 0, -4)`. The schedule holds each pose
long enough to measure its settled output.

- **Facing and split origins.** Reversing facing swaps left and right RMS and
  preserves stereo power. Moving only the panning origin places the emitter
  on the forward axis and centers it. Moving only the attenuation origin
  increases distance from 3 to 5 meters. With the authored 1–9 meter
  envelope, the combined RMS gain becomes `4/9` of its prior value and the
  normalized split stays fixed. With the per-voice panning-origin override,
  changing the attenuation origin leaves both channels fixed.
- **Head and body yaw.** The head turns through 0°, ±15° and ±30° in both
  directions, including the steps back to neutral. The emitter and listener
  origins stay fixed. The control changes body heading by ±30° with head
  yaw held at zero. Body heading is recorded by the fixture. Audio receives
  the forward vector constructed from head yaw.
- **Matched front and rear bearings.** Emitters at `(3, 0, -4)` and
  `(3, 0, +4)` use panning-origin attenuation at the same 5-meter distance
  and are sampled at matching loop phases. Their neutral right-power shares
  are both 0.80. At +15° the shares are about 0.686 and 0.893, respectively.
  At −15° they exchange ordering. The shared distance keeps their settled
  stereo power fixed.

Each settled sample window contains eight whole tone periods. Stereo power is
`RMS(left)^2 + RMS(right)^2`. The independent expectation uses the horizontal
right-vector projection to derive the normalized power split and squares the
documented amplitude falloff to predict power. Channel RMS and total power must
each agree within 0.2% relative error. The normalized right-power share must
agree within 0.0001 absolute error. The exact coordinate and gain contract is
in the [audio decision log](../architecture/audio-decision-log.md#spatial-mono-emitters-equal-power-pan-finite-attenuation).

The fixture excludes the first 384 frames of every pose from settled
measurements. After startup, it submits each update at frame 1 of that block,
and the mixer applies it at frame 128. The 5 ms (240-frame) linear channel
gain ramp reaches its target at frame 368. For the yaw replay and body
controls, the test separately checks both channels across that entire block
against the per-frame gain interpolation, using the previous settled block
at matching source phase. The absolute sample tolerance is 0.000002. The
log reports the first changed and last off-target frames detectable in the
tone and the expected apply and target frames. The Linux offline mixer and
installed-SDK sample observed the yaw changes from frame 129 through frame
367, and the body-only controls stayed at the same gain.

These checks qualify stereo routing and attenuation in the mixer and asset
path. Neutral front and rear bearings with equal lateral projection and
distance yield the same stereo cues. Turning the in-game listener can
separate those bearings in the output. Perceptual performance for nearby or
mirrored bearings depends on the signal, playback setup and listener.

## Author and audition a dynamic score

In a disposable project, generate the two-section example in an empty content
directory. Replace `$CONTENT` with the project's resolved source directory
followed by `/content`. The generator writes its own catalog.

```sh
python3 examples/audio-content/generate_transition_fixture.py "$CONTENT"
```

Open **Audio content**, choose **Reload**, then open **music/journey**. The
example has two layers per section, 120 quarter notes per minute and 4/4 meter.

1. Choose **Play score** for manual navigation. Once the beat grid appears,
   choose **State · arrived**. Move **Intensity** to raise the second layer.
   **Stinger · accent** requests a resident one-shot. Stop before comparing runs.
2. Select **explore → arrive** under **Transition**. Leave **Try timing** at
   **As authored** and **Send request** at **On time**. **Audition transition**
   restarts the source section and requests the destination on the first beat.
   Both ends need a mapped state. Wait for **observed**, then **Stop score**.
3. Repeat with **After the first beat**. The worker submits the same target
   on its first update past that beat. Compare the two rows using frames from
   the start of each run. At 48 kHz the beat request is +24,000 in both.
   A late beat request defers to +48,000. A bar request can still reach
   +96,000. A planned time can change before admission. **Observed** reports
   the renderer's applied frame. Device latency is separate.
4. Return to **On time**, try **Next bar**, and audition again. **Discard timing**
   resets the choice without adding an edit. **Apply timing** changes just this
   edge in one undo step. Check **Undo**, **Redo**, **Save audio** and reopen.
   **Play score** always uses the current authored draft.
5. **Find result** selects the latest audition for the chosen transition and
   revision. Activate a matching row to locate its transition. Earlier revisions
   stay read-only. The editor keeps up to eight runs and 32 edit snapshots
   while the score is open. Saving writes the score alone. Reopening starts a
   new history.

![Stopped beat auditions with matching targets and different applied frames](../assets/editor/score-auditions.png)

The upper run missed the first beat. The lower run landed on it. This capture
used the offline mixer. On Linux or macOS connect an output before opening the
editor for listening tests. **Offline** means the worker rendered without
sending samples to a device. Browser and Windows score playback are disabled.

### Use your own stems

Export lossless mono or stereo WAV or FLAC stems from the same DAW start,
including any leading silence. Match rate, channels and frame count within each
section. Import each under a stable source ID. Select a registered source and
choose **New score**. Enter an exclusive loop end in source frames. The two
starter sections share the source until you change their layer IDs.

Choose a section, layer, transition, state, stinger, tempo or meter under
**Properties** and use **Edit properties**. Loop ranges include the first frame
and exclude the end. A gain curve such as `[[0,0],[0.5,0.25],[1,1]]` maps
increasing intensity to linear gain. Use **Edit score JSON** to add rows or
rename linked IDs together. Follow the [score grammar](../architecture/audio-authoring.md#dynamic-music-extension).
Plan for four streams total across the outgoing and incoming layers, including
muted stems. Use non-looping sounds for stingers. Saving checks the catalog,
routing, loop ends, stem formats and stinger definitions. Repair a rejected
dependency and save again with the draft still open.

When a transition occupies all four streams, the next audition waits up to
ten seconds for streams to become available. If both scores still need more
than four streams together, stop playback and start the new audition again.
Reimport under the same ID, then
replay to load the revision. Repair an incompatible length or layout in the DAW
before retrying. For save games retain compatible score identity, state and
intensity and restart at a section boundary. Live handles and sample cursors
are local to playback.

### Verify the saved transition

For the generated fixture, build the [native consumer](#build-with-an-installed-sdk)
in Development. From the repository root package the accepted definition and
run only its saved edge. Set `$VALIDATOR` to the built `ludus_content_validate`.

```sh
revision=$(scripts/package-audio-content --validator "$VALIDATOR" \
  --content "$CONTENT" --output out/score-release music/journey)
player=examples/audio-content/out/development/audio_transition_timing
"$player" "$revision" --accepted
```

To listen to the saved version, pass the expected timing to the verifier.
For a saved bar run the following command. For a saved beat, replace
`bar` with `beat` in both the filename and the expected timing.

```sh
python3 examples/audio-content/verify_transition_capture.py "$player" "$revision" \
  out/saved-bar.wav --accepted bar
```

The timing argument checks the result. It never overrides the packaged score.
The verifier writes two bars at 48 kHz for either choice and preserves the
last WAV if the expected timing is wrong. Listen to the left channel for
the section change. The right channel carries a single test pulse.

The fixture checks one right-channel transient 384 frames after the applied
cut. Expect frame 24,384 for the beat or 96,384 for the bar. Keep the original
tempo, meter, section IDs, zero fade and source files for this check.

## Render a dynamic music transition

Build the installed sample with the matching native SDK. Run
`ctest --preset native-development -R audio_transition_timing -V` in
`examples/audio-content`. CTest generates the original four-stream score and
writes `out/development/transition-replacement.wav`. Listen to the left channel
for the two sections and inspect the right channel for the incoming marker.
The fixture checks early replacement, a late replacement at the sealed
boundary, cancellation, and a cue outside the two-second submission horizon.
It compares the outgoing samples with an independently rendered uninterrupted take.

For game playback, acquire the v2 music ID through `Loader::Begin` and
`Poll`, then pass the live lease to `MusicDirector::Start`. Keep the loader,
audio system and lease alive throughout playback. Call `Service` on the control
owner. Use `SelectState` with the desired absolute session frame. `Pending`
retains a plan outside the submission horizon. `TooLate` retains the sealed
transition. Read `GetTransport().AppliedFrame` after service to observe where
the replacement began. See the [music score grammar](../architecture/audio-authoring.md#dynamic-music-extension).

To run the dual-run shared-clock layering check and retain both stereo WAVs and
its trace JSON for listening review, run:

```sh
ctest --preset native-development -R audio_shared_clock_layering -V
```

The optional phrase-identity check (kept outside the main C6 validation gate)
can be enabled during CMake configure with `-DLUDUS_BUILD_AUDIO_PHRASE_IDENTITY=ON`
and run with `ctest -R ludus_audio_phrase_identity -V`.
