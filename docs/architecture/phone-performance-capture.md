# Phone performance capture for cinematic games

**Roadmap with [face](#transfer-a-close-up-to-the-mannequin), [body](#recover-a-body-take-on-the-neutral-mannequin) and [virtual camera](#direct-a-virtual-camera) trials.** A solo creator records a short performance with an
ordinary phone, transfers it to a character, then directs the shot in Ludus.
Start with a fixed camera and one face. A second phone, depth sensor, suit,
live connection or companion app must never be required for that shot.

Today the [character demo](../examples/character-demo.md) plays skinned
motion and corrects grips and foot plants. The [example human face](human-character-generation.md#shape-a-face)
supports [authored dialogue curves](#preview-authored-hesitation) offline. [Sequencer](sequencer-cinematics.md#scope-and-selected-decisions)
samples cameras and objects. Synchronized character and voice playback remains planned.

## Preview authored hesitation

Take 0 runs offline on the MIT-licensed Ludus mannequin. It needs no camera,
recording or tracking provider. From a configured Linux checkout, build the
inspector and sample the same two-second performance on two saved identities.
Use new relative output names each time. The inspector leaves existing files
alone. The optional contact sheet and GIF need Python 3.10+ and Pillow 10.1+
(`python3 -m pip install "Pillow>=10.1"` in a virtual environment).

```bash
cmake --build --preset linux-clang-development --target ludus_inspect_human
inspect=out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human
family=tests/scenes/characters/neutral-human
"$inspect" "$family" --dialogue faces/a.json poses/hesitation.json out/a.json
"$inspect" "$family" --dialogue faces/b.json poses/hesitation.json out/b.json
python3 tools/preview_dialogue.py out/a.json out/b.json out/hesitation.png
python3 tools/preview_dialogue.py out/a.json out/b.json out/hesitation.gif
```

![Two rows showing the same neutral pose, downward gaze, blink, pressed lips and asymmetric smile on faces A and B](../assets/characters/dialogue-rig.png)

The rows use `faces/a.json` and `faces/b.json` with the same frontal
orthographic projection, light and frame numbers. Watch the gaze drop at
frame 8, both lids close at 16 and the lips meet at 29 while the jaw stays
open. The character's left corner (image right) rises more at 46. The
preview draws the sampled head triangles with projected feature guides.
Eyes, brows and lips are landmarks on this low-poly head. The guides do
not model skin folds, tooth surfaces or occlusion by detailed facial geometry.

### Edit the curves

Copy `poses/hesitation.json` beside the original and pass the new relative
path to the inspector. Mapping 1 targets `ludus/neutral-adult/face` revision 1.
At zero every channel preserves the saved H2 neutral pose, with gaze forward,
brows resting and no turn. Left and right belong to the character.

| Curve | Inclusive range | Effect |
| --- | --- | --- |
| `left-lid`, `right-lid` | 0 to 1 | Close each upper lid onto its own lower margin |
| `left-brow`, `right-brow` | −1 to 1 | Move each brow up to 6 mm from rest, 19 mm above its globe |
| `aim-x`, `aim-y` | −1 to 1 | Aim both irises up to 20° toward +X (left) or +Y (up) for positive values |
| `left-corner`, `right-corner` | −1 to 1 | Raise each corner by up to 5 mm and pull it outward by 2 mm, or reverse |
| `lip-seal` | 0 to 1 | Bring both margins to their midpoint without moving the teeth |
| `round` | 0 to 1 | Pull each corner inward by up to 4 mm and project both lips up to 3 mm |
| `jaw-open` | 0 to 1 | Apply H2 jaw travel to the chin, lower teeth, lip and corners |
| `yaw-degrees` | −10 to 10 | Turn about +Y at the neck centre, with half displacement on the transition ring |

A clip of up to 16 KiB has an inclusive `lastFrame` from 0 to 300 at 30 fps.
Each curve lists strictly increasing integer frame numbers with finite values.
Missing curves stay neutral. Samples hold the first and last keys outside
their span and interpolate linearly between keys. For example, try a wink.

```json
{"mapping":1,"lastFrame":30,"curves":{"left-lid":[[0,0],[12,1],[16,1],[30,0]]}}
```

`TrySampleHumanDialogue` also accepts fractional frames within the clip.
It verifies the H2 mesh and landmarks, applies expressions in head space,
then turns the result once. The entire mapping and the sampled geometry
must pass before the output changes. A failed edit such as a `sneer` track
reports `UnknownExpression` and the track name. Replace it with supported
corner curves. The previous pose and accepted generation survive. Extreme
combinations can still fail the H2 geometry checks. Reduce the offending
weights toward zero. The inspector writes all integer frames as a single
JSON file with a 16 MiB budget, including family-space points in mesh order,
named features in metres and quality measurements.

### Check the landmarks

The native character tests sample every frame and half-frame, including
the exact neutral return at 60. They require no crossing, exact lid contact
at frames 15–17, exact lip contact at 26–34, at least 3 mm dental clearance,
a stationary seam, at most 35% transition edge stretch and no new intersections.
The `ludus_human_dialogue` test separately compares nine exported landmarks
per identity with hand-derived targets using a 0.000001 mm tolerance.
These are arithmetic checks against authored targets. They measure no
tracking or acting accuracy.

| Linux Clang 23 inspector | Maximum landmark error | Minimum dental clearance | Maximum edge stretch | Seam displacement |
| --- | ---: | ---: | ---: | ---: |
| A | 1.56 × 10⁻¹⁴ mm or less | 9.9787 mm | 15.1622% | 0 mm |
| B | 2.80 × 10⁻¹⁴ mm or less | 7.2787 mm | 16.9706% | 0 mm |

## Transfer a close-up to the mannequin

[Take 1](https://github.com/The-Ludus-Project/Ludus/issues/4553) is an offline
Linux desktop trial. One fixed, unmirrored camera faces one actor. Use a
local recording from any phone app. The target is H2 identity A and the
[12 dialogue controls](#edit-the-curves). Head motion is yaw only. Gaze
is an estimate. No sound, facial identity, weights or video goes into the
baked curves. World playback and voice binding belong to Take 2.

![Three frames with the covered source, corrected jaw and asymmetric smile beside the H2 replay and control traces](../assets/characters/face-take.png)

The left column is the synthetic hesitation recording. The centre shows
the native pose drawn by the CPU dialogue preview. On the right, orange
shows the original solve and teal shows the edited controls. Inspect
the flagged occlusion at frame 151, jaw opening at 201 and raised left
mouth corner at 330. The white line follows the output clock.

### Run the two synthetic takes

Build the [Take 0 inspector](#preview-authored-hesitation). Use Python 3.12
in an active virtual environment, with the system OpenGL ES library
(`libgles2` on Debian). Supply a trusted local
[Face Landmarker model bundle](https://ai.google.dev/edge/mediapipe/solutions/vision/face_landmarker#models).
The tested float16 v1 bundle has SHA-256
`64184e229b263107bc2b804c6625db1341ff2bb731874b0bcc2fe6544e0bc9ff`.
Review the provider, model and decoder terms for your use. The tool
loads local weights and does not fetch or redistribute them.

Run from the repository root. Set `model` to the approved file.
Choose fresh output names on each run.

```bash
tool=tools/phone-capture
model=out/face_landmarker.task
takes=out/face-takes
inspect=out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human
python -m pip install -r "$tool/face-requirements.txt"
python "$tool/face_fixture.py" "$takes" "$inspect" "$model"
for name in hesitation relief; do
    f="$takes/$name"
    python "$tool/face.py" track "$f.mkv" "$model" "$f-settings.json" "$f-take.json"
    python "$tool/face.py" solve "$f.mkv" "$f-take.json" "$f-marks.json" "$f-bake.json" --inspector "$inspect"
    python "$tool/face.py" preview "$f-bake.json" "$f-review.mp4" --video "$f.mkv" --inspector "$inspect"
done
LUDUS_INSPECT_HUMAN="$inspect" LUDUS_TEST_FACE_VIDEO=1 python "$tool/test_face.py" -v
```

### Prepare and correct a recording

1. Trim to one video track in MP4, MOV or Matroska. Limits are 256 MiB,
   four total streams, 30 seconds, 1,800 frames and 2,073,600 pixels per
   frame with each side at most 4,096. Quarter turns in display metadata
   are applied once. Export mirrored or changing orientations upright first.
2. Start fresh private settings for each actor. Use an anonymous `subject`,
   the zero-based source frame `neutral`, the verified `modelSha256` and
   explicit `modelTerms` and `sourceTerms` including redistribution limits.
   Set `allowLocalProcessing` to true only after confirming permission.
   Get separate clearance for review and publication. Keep all media,
   observations, marks, viewer answers and derived files outside version
   control. Do not copy synthetic permission statements to real inputs.
3. Track once. The take stores the source digest, decoder, stream, frame
   PTS, time base, rotation, provider revision and settings. Each frame
   uses independent image detection. Zero or multiple detections leave a
   gap. A partially covered face can still produce plausible scores.
   Review it visually. The rig subtracts the neutral controls, multiplies
   by optional per-channel `gains` from 0 to 10 (default 1) and clamps to
   each control range. Use a new track for a different calibration.
4. Start the marks file with `{"edits":[]}`. The solve interpolates at
   30 Hz in presentation time. Missing samples or intervals over 250 ms
   hold the preceding pose or the first visible pose at the start. The
   preview flags them in red even after correction. Native validation
   samples the original and edited curves in overlapping two-second
   segments and checks the shared pose before accepting the bake.
5. To adjust only horizontal gaze, add
   `{"channel":"aim-x","keys":[[148,-0.44],[164,0.13]]}` to `edits`.
   Each pair is an output frame and an absolute control value. Keys
   interpolate inside their inclusive interval. Later edits win. Undo
   by dropping that entry and solving to a fresh name, or reopen the
   earlier bake. Record measured `artistMinutes` in the marks. Omit it
   for unknown time. Optional `authored` uses the same edit format on
   neutral controls for an independent comparison.
6. Inspect the four variants with `--variant neutral`, `jaw`, `raw` or
   `corrected`. Add `authored` when supplied. Omit `--video` for a muted
   character-only MP4, including after removing the private recording,
   weights and observation cache. Keep the bake, matching rig and inspector.
   Relink a moved video by passing its new path. A digest mismatch requires
   restoring the original or tracking a new revision.

Use Ctrl+C or create the path passed to `--cancel` to stop. A candidate
is staged beside the output and published via a new hard link only after
checking input revisions. Existing files survive failure, late completion
and cancellation. The default `--memory-mib 1024` checks the Python
process peak resident size between steps and frames. Native decoder and
model allocations may exceed the threshold before a check. The inspector
runs separately. Use an OS memory limit for hard isolation.

### Interpret the trial

In the marks, `hold` gives the inclusive frame range for root mean square
second differences in each control's units per frame squared. Each entry
in `beats` specifies a channel, direction (`up` or `down`), threshold,
inclusive search window in frames and annotated time in seconds. The
first threshold crossing gives signed timing error in milliseconds.
A null means the event was missed. Read missed events alongside the
worst detected error.

Both synthetic videos have 450 frames over 15 seconds at variable
intervals. MediaPipe 1.5.0 missed the ten covered samples in each.
The hold and the return to the output clock flagged frames 148–158.
On Linux x86-64 with Python 3.12, tracking took about 11–12 seconds
per take and the tracking process peaked near 223 MiB.

| Take and controls | Gaze departure | Jaw opening | Left smile onset |
| --- | ---: | ---: | ---: |
| Either, neutral | missed | missed | missed |
| Hesitation, raw | +33 ms | +400 ms | missed |
| Relief, raw | +33 ms | missed | −67 ms |
| Either, corrected | +33 ms | 0 ms | 0 ms |

Horizontal gaze jitter during frames 115–140 was 0 for neutral,
0.023 for hesitation and 0.028 for relief, unchanged by edits later in
the take. Scripted corrections require zero artist minutes on replay.
They use known fixture timing. These results measure the editing path.
They do not establish performance accuracy, artist time or recognition
on phone recordings.

For the [muted comparison](#decide-whether-the-acting-survived), run
`python tools/phone-capture/face_trial.py --prepare out/private-sheet.json`.
Keep the randomized sheet with the facilitator. Show the two clips in
each row's order as A and B without revealing the labels. Use separate
viewers for source, authored, jaw, raw and corrected pairs. Record an
anonymous viewer code, `unseen` confirmation, `beats`, `mismatches` and
`sincere` as A, B or unsure. Run the same command with `--score` in
place of `--prepare` for counts and the decision rule. Record the final
continue or revise decision with the measured editing burden. The
independent viewer comparison remains open.

## Direct the first shot

An actor hears unexpected news, looks away, hesitates, says “I'm fine” and
forces a smile. Record about 15 seconds in steady light, with both eyes,
mouth and shoulders in frame. Include a relaxed neutral pose. Record a second
delivery of the same words with a genuinely relieved reaction. Keep the
phone fixed. Frame the final shot with a virtual camera after the performance.

1. Import a local recording, mark the actor and trim a take. Choose the
   dialogue audio and a neutral frame. Show the detected orientation, timing,
   missing samples and unsupported inputs before processing.
2. Pick a rigged character and preview the mapping. Extract the performance
   locally. Scrub the source and the character together, then hide the
   source and mute the dialogue. Check whether the reaction still reads.
3. Inspect suspect intervals. For example, when a hand covers the eyes,
   mark the last reliable gaze, aim at the scene partner on recovery and
   preview the transition. Allow the creator to leave the gap unresolved.
4. Accept the edited take, bind it in a World sequence and cut from a
   medium shot to a close-up during the pause. Play, interrupt and return
   to gameplay. Reopen the project and check the same moments.

This workflow transfers motion and selected speech. The author supplies
the character, set, props, lighting and cuts. Reconstructing the room,
copying the actor's identity and generating dialogue are outside scope.

## Decide whether the acting survived

Before tuning, annotate the two source deliveries with the intended reading
and visible beats, including gaze departure, pause, lip closure and smile
onset. Reserve a delivery for evaluation. Keep the rig, light, lens, framing
and edit identical across comparisons. Include an authored control to show
what the rig can express and a jaw-only baseline to isolate the added value.

- Show randomized, muted character clips to viewers who have not seen the
  source. Ask what happened, when the feeling changed and which delivery
  seemed sincere. Collect answers before revealing the recordings. Compare
  with independent readings of the muted sources. Record viewer count,
  agreement, missed beats and conflicting readings.
- Set the trial thresholds before the solve. As a first decision rule, ask
  five independent viewers to distinguish the deliveries. Require at least
  four correct pairings on both source and transferred performances using
  separate groups, and better recognition than the jaw-only baseline.
  Treat this as a small creative test, with no population-level claim.
- If the source is ambiguous, reshoot. If the authored control loses the
  expression, revise the rig. If only the solve loses it, inspect confidence,
  timing and smoothing. Report raw and corrected results separately, plus
  artist minutes, processing time, peak memory and host details. Decide
  whether the correction burden justifies extending the workflow.
- With sound restored, compare annotated mouth and head events against
  presentation timestamps. For the first shot target at most one output
  frame of timeline error at 30 fps, including after a seek. Measure device
  output latency separately. Report errors in milliseconds, including the
  worst case. Do not shift the speech to conceal a poor facial solve.

## Choose the recording setup

| Recording | What the author can recover | What needs direction |
| --- | --- | --- |
| One close-up | Head pose, expression and a gaze estimate with the original voice | Eyelines in the virtual set, subtle lip and eyelid corrections |
| One fixed wide view | Steps, turns and reaches with visible hands and feet | Scale, floor, depth, joint twist and contacts hidden by the body |
| Close-up and wide view together | Facial and body detail from the same performance | Clock alignment and which view drives the head |
| Multiple calibrated wide views | A later trial of triangulation where at least two views see the same joint | Lens calibration, shared coordinates and simultaneous visibility |
| Tracked handheld phone | A virtual camera path recorded during a separate directing pass | Origin, lens, scale, tracking loss and cuts |

Two differently framed recordings can complement each other without
triangulation. Test calibrated reconstruction only if a measured depth or
occlusion error remains costly after manual correction. Compare it with
the same wide take alone. A moving handheld view needs its own camera
trajectory before it can support a world-space body solve.

## Keep recordings separate from game assets

| Owner | Inputs and responsibilities | Output |
| --- | --- | --- |
| Desktop import tools | Decode selected local media and apply orientation once. Validate time bases, frame extents, duration, stream counts and peak decoded memory before unbounded work. | Immutable source revision and timestamped samples |
| Offline tracking tools | Run a versioned provider on the selected range. Preserve camera calibration, subject IDs, per-channel confidence, visible gaps and the provider's coordinate conventions. | Observations tied to source time |
| Character and animation tools | Apply the neutral calibration, rig map, constraints and accepted edits. Bind to a specific target revision. | Editable take and target-specific baked tracks |
| Editor | Own take selection, comparisons and undo. Use the same Sequencer operations for authoring and preview. | Accepted take revision and World bindings |
| Game | Resolve cooked assets and sample character, voice, prop and camera tracks at the chosen time. | Playable performance without capture tools |

Keep media, observation caches and model files local and out of version
control, logs, telemetry and game packages by default. Require explicit
selection of any speech to ship. Document performer permission separately
for processing, sharing review footage and redistribution. Use cleared
fixtures or synthetic inputs for public tests. Provide cache deletion and
relinking. Removing a source prevents reprocessing but leaves an accepted
bake playable. Review model, weights, decoder and output terms separately
before selecting or distributing a provider. The close-up trial uses a local provider. No runtime provider is required.

Key a solve by source digests, stream IDs, trims, calibration, provider
and model versions, settings and subject. Key the bake additionally by the
accepted observations, edit revision and target rig fingerprint. Persist
accepted results so reopening never requires repeating inference. Check
repeatable cooking from those results separately from provider variability.

A new request stages a candidate. Publish only a complete, current revision
as one undoable edit. Cancellation, late completion and failure leave the
accepted take and last drawable frame intact. Report the affected channel
and interval beside the preview with a repair such as choosing another
neutral frame, remapping a control or marking a gap. Never silently replace
a missing observation with a neutral expression.

## Transfer and edit motion

**Face.** Keep identity parameters fixed. Map observed motion relative to
the actor's neutral frame onto a versioned rig with authored ranges and
correctives. Drive lids, eye aim, brows, lip seal, rounding, corners and jaw
independently. Preserve left and right differences. Evaluate expression in
head-local space and compose the head transform once. Check lip gaps, lid
closure, teeth and the neck seam through a turn on two identities.
[Authored glTF mouth tracks](https://github.com/The-Ludus-Project/Ludus/issues/1404)
can test interchange independently of any video solver.

**Body.** Calibrate scale and floor using visible marks or author input.
Keep image observations distinct from positions in metres. Fit fixed limb
lengths and a separate root trajectory. A pose relative to the hips cannot
determine travel across the room by itself. Route target preparation through
[Animation cooking](skeletal-animation.md#import-cooking-and-decompression)
and [offline retargeting](https://github.com/The-Ludus-Project/Ludus/issues/1539).
Recompute contacts on each build. Pin a foot only during its support
interval. Show an unreachable grip and allow release or a moved target.
Measure sliding and grip error in world millimetres before and after edits.

**Corrections.** Store trims, masks, offsets, local curve edits, gaze targets
and contact windows above the accepted solve. Keep low-confidence intervals
visible. Offer bounded interpolation or manual keys with a before/after
preview. Preserve the original timing outside the edit. Evaluate
[automatic dropout repair](https://github.com/The-Ludus-Project/Ludus/issues/2526)
only where an intact repeat exists. Do not smooth away an intentional pause.

## Recover a body take on the neutral mannequin

[Take 3](https://github.com/The-Ludus-Project/Ludus/issues/4555) has a
desktop trial for one fixed, upright camera and the
[H5 neutral rig](human-character-generation.md#h5-skeleton-and-skinning).
It tracks twelve coloured markers or accepts manually labelled observations.
No face, audio, model weights, network or second camera is needed. The
example is an original **synthetic** performance. It tests the file and
motion workflow. Accuracy on physical phone footage remains unmeasured.

![The marked reference, step, turn and reach above the corresponding skinned H5 replay](../assets/characters/body-take.png)

Watch the lifted left foot clear the floor, the right sole hold its mark
through the turn and the left wrist extend. The top row comes from the
decoded recording. The lower row samples the saved motion independently.

### Run the trial

Use a fresh directory in a configured native checkout. With Python 3.12
and a virtual environment active, run these commands from the repository root.

```bash
tool=tools/phone-capture
take=out/body-take
python -m pip install -r "$tool/requirements.txt"
python "$tool/fixture.py" "$take"
python "$tool/capture.py" track "$take/step.mkv" "$take/setup.json" "$take/take.json"
cmake --build --preset linux-clang-development --target ludus_inspect_human
inspector=out/build/linux-clang-development/modules/content/procedural/character/ludus_inspect_human
python "$tool/capture.py" solve "$take/take.json" "$take/motion.json" \
    --marks "$take/marks.json" --inspector "$inspector"
python "$tool/preview.py" "$take/motion.json" "$take/replay.mp4"
python "$tool/preview.py" "$take/motion.json" "$take/compare.png" --fixture-video "$take/step.mkv"
LUDUS_INSPECT_HUMAN="$inspector" LUDUS_TEST_BODY_VIDEO=1 python "$tool/test_body.py" -v
```

The source is a lossless FFV1 video. The fixture also writes camera and edit
settings and separate evaluation labels. Only the evaluator reads the labels.
The inspector calls `TryCookHumanClip` and evaluates the cooked clip at
65 times on the neutral build. Remove `--marks` for a take without reference
labels. Omitting `--inspector` skips native validation. A failed fit, tolerance
check or inspector run leaves the previous motion file intact.

Save the JSON report from standard output for the input and motion digests,
costs and suspect intervals. The accepted H5 document has clamp timing,
rest-relative local rotations, planar travel, residual root offsets in leg
lengths and sole contacts. It can be cooked again or previewed after deleting
the original video and observations. Keep the video, setup and editable take
private for reprocessing. The preview skins the source mesh on the CPU with
Python and Pillow. It does not exercise a game renderer.

### Record and correct another take

- Start facing the camera with both hips, knees, ankles, shoulders, elbows
  and wrists visible. Use a neutral background, the joint colours in
  `markers.py` and the proportions of this rig. Each marker needs at least
  eight matching pixels within a 49 by 49 pixel box. A duplicate colour may
  invalidate its track. Export an upright local MP4, MOV or Matroska file
  with a single video stream, up to four streams total, 256 MiB, 30 seconds,
  1,800 frames and 2,073,600 pixels per frame. Trim before importing.
- Copy the example setup. Name one `subject`. Set `originPixel` and
  `rightPixel` on the floor, with their measured `distanceMetres`.
  Image coordinates start at the upper left. Positive X follows the marks,
  Y points up and Z points towards the camera. Keep the action near one
  depth plane. The first visible pose defines zero pelvis and shoulder yaw.
- `directions` keys are pairs of take seconds and sign, starting at zero.
  A positive hip or shoulder sign turns the actor's left side away.
  A positive knee, elbow or wrist sign bends towards the camera relative
  to its parent. The tracker estimates depth magnitude from the projected
  span and known bone length. Ankles and the hip and shoulder centres start
  at zero depth. **All depth is uncertain.** Check changes of direction
  manually. The solver assumes level feet and does not infer axial twist.
- The editable version 1 take retains source digest, stream, provider,
  image size, rational `timeBase` and integer frame `pts`. Each joint holds
  `[xPixel, yPixel, zMetres, confidence]`. Edit these directly for a manual
  track. Missing, cropped or low-confidence (below 0.5) observations are
  reported at source timestamps. Gaps up to 250 ms interpolate or hold at
  the end. For longer gaps add keys or split the take. Select an integer
  `rate` of 1–120 Hz and a trim spanning 1–255 whole output intervals.
- Set up to 16 `supports` as foot name and start and end seconds. The
  corrected solve pins each ankle at its median observed floor position
  only during support, with a two-bone knee solve. For an unreachable plant,
  shorten the interval or adjust the route. `edits.floorMetres` lowers the
  pelvis by the given amount. `edits.path` adds linearly interpolated
  `[seconds, x, y, z]` offsets in metres, holding the outer keys.
  `edits.smooth` damps tracking noise with a timestamp-weighted neighbour
  average. Re-run the solve after changing these fields.

### Accuracy on the marked take

The three-second fixture has 61 frames at 20 Hz, a one-metre scale,
a 180 mm step, a turn, a reach and two hidden right-wrist samples.
It injects a five-pixel floor error, gradual horizontal hip bias and
one-pixel oscillation. The limits in `fixture.py` apply to the corrected
bake. Evaluation uses the authored poses before marker corruption.

| Measurement | Raw | Corrected | Limit |
| --- | ---: | ---: | ---: |
| Joint reprojection RMS, pixels | 5.716 | 0.658 | 4 |
| Peak root displacement error from start, mm | 17.500 | 4.062 | 6 |
| Peak sole drift from support start including half frames, mm | 6.803 | 0.453 | 10 |
| Peak distance to the annotated floor mark, mm | 17.128 | 1.000 | 10 |
| RMS joint second difference during the 2.6–3 s hold, mm | 6.027 | 1.800 | 5 |

On Debian 13 x86-64 with four CPU cores and Python 3.12, one run took
2.61 s to decode and track, 38.7 ms to fit raw motion and 38.9 ms to apply
the saved corrections and refit. The scripted edit uses a 12.5 mm floor
offset, two path keys, smoothing and three support intervals. It requires
zero manual editing during replay. This does not estimate the time an
artist would need to label a new recording. The separate native check
measured peak sole slip below 0.28 mm. The tests also seek backwards
after the reach, reopen the motion and reject an unreachable correction.

## Share a clock with Sequencer

Use source presentation timestamps and their rational time bases. Frame
indices alone lose pauses in variable-rate video. Pick a master take and
map each stream's local time to take time with an offset and rate. A clap
establishes an offset. A later common event estimates drift. Check a third
event, report the residual and offer editable anchors. Split at timestamp
discontinuities and mark non-overlapping ranges. Never infer drift from
one event or silently stretch a missing interval.

For example, a clap and a gesture occur at 1.000 and 11.000 seconds on
the master, and 1.200 and 11.210 seconds on the wide camera. Map the wide
time `s` to `1 + (s - 1.200) × 10 / 10.010` seconds. An event at 6.205
seconds should land at 6.000 seconds. Retain exact ratios until sampling.

- Bind a sequence interval to a take revision, target and trim. Select
  one writer per channel, including the head and root, and one dialogue
  recording per line. Allow a body gesture to move independently of the
  face and speech. Reject ambiguous overlaps before replacing the draft.
- Extend [absolute sequence sampling](sequencer-cinematics.md#runtime-sampling)
  with opt-in character and voice bindings. In a native World player use
  the [presentation clock](frame-update.md#presentation-and-rendering)
  for visual poses and schedule speech through [Audio](audio-authoring.md#world-and-session-integration).
  Map elapsed time from cue start to the corresponding decoded sample frame
  with checked arithmetic. Compare the reported playback position against
  that schedule. Keep game simulation and offline image export independent.
- Scrub silently with explicit audition. On seek, invalidate prior audio
  requests and resume at the selected sample. A camera cut leaves the line
  running. Stop or skip releases voice and pose ownership and returns
  control to gameplay. Compare direct seeks with continuous playback,
  including at the exclusive end and after saving and reopening.

## Direct a virtual camera

Move a tracked device around a paused World and keep the move as
[editable camera keys](sequencer-cinematics.md#import-a-handheld-camera-take).
The result replays in the editor and in Play without the device.

### Record a take

Recording uses the [iPad tracker](virtual-camera.md#drive-the-mac-view-from-an-ipad)
on a Mac. Ludus Tracker reports ARKit world tracking poses of its rear camera.

1. Pair the iPad and calibrate it from the World view. The view follows the
   device.
2. Hold the iPad at the start of the move and choose **Record take**.
3. Walk the move. To measure accuracy, pause at a surveyed position and choose
   **Add known position…**. Enter the lens offset from the start in metres,
   as right, up and back.
4. Choose **Stop and save take…**. Reframing the shot also stops the recording.

Lost tracking is written into the take. **Resume here** starts a new tracking
frame, so the recentering stays visible after import. The recorder keeps each
pose with its capture time [mapped to the Mac's clock](virtual-camera.md#check-tracking-and-latency),
the lens-to-device transform and the largest timing error of the mapping.

### Take file

A `.camera-take.json` file is UTF-8 JSON. Lengths are metres, rotations are
`[x, y, z, w]` quaternions, and axes are right-handed with +Y up and −Z forward.

| Member | Contents |
| --- | --- |
| `format`, `version` | `ludus.camera-take`, `1` |
| `device` | `name`, tracking `method`, whether it is `synthetic`, `maximum_gap_us` and `timing_uncertainty_us` |
| `lens` | `policy` is `sequence` to keep the shot's lens, or `device` with `vertical_fov_radians` |
| `start_to_world` | Optional World pose of the lens at the first tracked sample |
| `subject` | Optional framed point in the first lens frame, used to measure framing |
| `calibrations` | One `lens_to_device` transform for each tracking `origin` |
| `samples` | `capture_us`, `origin`, `position` and `rotation` of the device, or `lost` |
| `marks` | Optional `label`, `capture_us` and known lens `position` and `rotation` from the start |

Times increase strictly. A take holds at most 36,000 samples, 64 calibrations,
256 marks, one hour and 16 MiB. Unknown members are errors. A take contains no
images or room map, but its path describes the room it was recorded in. Keep
takes private until they are cleared, and share the sequence instead.

### Accuracy on the synthetic take

[The handheld fixture](https://github.com/The-Ludus-Project/Ludus/blob/develop/tests/fixtures/camera_take/handheld-dolly.camera-take.json)
is generated by `scripts/python/make_camera_take.py`. It is an analytic
six-second dolly toward a door at 60 poses per second. The generator adds hand
shake at 1.9, 4.7 and 8.3 Hz, a 1.5% scale error, 0.3 s of lost tracking and a
recentering at 4.5 s. Known poses come from the path before those errors. The
import uses **Fit to marks** and ±200 ms of stabilization.

| Mark | Raw position, mm | Stabilized, mm | Raw rotation, ° | Stabilized, ° | Raw framing, % of height | Stabilized, % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 0.0 s | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| 0.8 s | 2.35 | 0.88 | 0.21 | 0.07 | 0.38 | 0.14 |
| 1.6 s | 1.82 | 0.56 | 0.16 | 0.04 | 0.30 | 0.08 |
| 2.4 s | 2.47 | 1.35 | 0.21 | 0.11 | 0.39 | 0.21 |
| 3.2 s | 0.90 | 1.20 | 0.07 | 0.10 | 0.12 | 0.18 |
| 4.0 s | 1.94 | 1.69 | 0.16 | 0.14 | 0.29 | 0.25 |
| 5.2 s, recentered | 11.51 | 12.02 | 0.14 | 0.20 | 0.04 | 0.15 |
| 6.0 s, recentered | 11.36 | 11.36 | 0.07 | 0.07 | 0.24 | 0.24 |

The test limits are 5 mm before recentering, 15 mm after it, 0.29° and 0.5% of
frame height. Stabilization barely helps beside a gap because its window ends
there. Recentering holds one sample of a moving shot, which leaves the 11 mm
offset for the rest of the take.

![Height error of the raw and stabilized cameras against the known path, with the lost and recentered intervals marked](../assets/editor/camera-take-path.png)

*Height of the two imported cameras minus the known path, sampled from the
editor preview. Look for the smaller orange swing, the held interval that ends
in a cut at 2.9 s and the offset that remains after 4.5 s. Keys stay within
1 mm of each path.*

### Replay without the device

![Editor viewport and packaged player renderer showing the same door framing at three times](../assets/editor/camera-take-replay.png)

*The stabilized camera in the locked-door room at 0, 3.2 and 5.2 s. Compare
the door frame between columns. Its sides and foot fall on the same pixels at
0, 1.6, 3.2, 4 and 5.2 s. The editor preview draws its grid and omits the sky
and shadows. Both columns use software Vulkan (llvmpipe).*

The right column comes from a trial program that links the player's scene,
renderer and shot playback and reads only the prepared snapshot. It starts the
shot from its entity, draws each time by playing and by seeking back from the
end, and requires identical pixels. It then checks that the walking view
returns unchanged. Reproduce both columns on Linux with a Vulkan driver:

```bash
build="$PWD/out/build/linux-clang-development"
output="$PWD/out/camera-take"
mkdir -p "$output/play"
cmake --build "$build" --target ludus_editor_tests ludus_camera_shot_player_trial
QT_QPA_PLATFORM=offscreen LUDUS_EDITOR_CAMERA_TAKE_CAPTURE="$output" \
  "$build/apps/editor/ludus_editor_tests" "[camera-take]"
"$build/apps/first_person_player/ludus_camera_shot_player_trial" \
  "$output/room.luplay" "$output/play" 0 1600 3200 4000 5200
```

### Limits of this trial

- **No physical take has been measured.** An 11-inch iPad Pro (M4) with ARKit
  world tracking [has driven the live view](virtual-camera.md#inspect-a-physical-ipad-run),
  but that run did not establish travel error or drift. To qualify it, record
  a take with surveyed marks and report the operating system, mark errors,
  drift and lost intervals. Synthetic errors do not predict real ones.
- The tracker controls and native Play are macOS builds and have not been run
  with a take. Linux checks cover the recorder, importer, editor and the
  player's shot and renderer code.
- The take records motion. It does not record focus, zoom or a video reference.
- A recentered segment has no known offset to the one before it. Record the
  move again when its marks must agree across a recentering.

## Extend the shot

**Handheld direction.** [Direct a virtual camera](#direct-a-virtual-camera)
in a separate pass, with or without a performer take in the scene.

**Two roles.** A solo creator can perform both sides separately against
a reference line. Stage each root in the World, choose reciprocal eyelines
and give a prop one owner at a time. Compare with a synchronized two-person
take. Keep actor assignments explicit through crossings. Pause for manual
reassignment on ambiguous identity and measure contact error at handoff.

## Delivery plan

The first playable target is **Take 2**. Body capture and camera direction
can start independently. The editor must still support a single phone when
the optional synchronized workflow arrives. Track status and prerequisites
on [Ludus Kanban](https://github.com/orgs/The-Ludus-Project/projects/1).

| Milestone | Requires | Evidence for review |
| --- | --- | --- |
| [Take 0](https://github.com/The-Ludus-Project/Ludus/issues/4552) · Expression rig | One cleared character fixture | Authored reaction and neutral recovery on two identities |
| [Take 1](https://github.com/The-Ludus-Project/Ludus/issues/4553) · Close-up | Take 0 | Muted comparison, uncertain intervals and correction time |
| [Take 2](https://github.com/The-Ludus-Project/Ludus/issues/4554) · Voiced scene | Take 1 | Preview, Play and packaged shot agree across cuts and seeks |
| [Take 3](https://github.com/The-Ludus-Project/Ludus/issues/4555) · Body | One fixed wide recording | Step, turn and reach against floor marks on one rig |
| [Take 4](https://github.com/The-Ludus-Project/Ludus/issues/4556) · Retargeting | Take 3 and [#1539](https://github.com/The-Ludus-Project/Ludus/issues/1539) | Measured foot and hand contacts on a second build |
| [Take 5](https://github.com/The-Ludus-Project/Ludus/issues/4557) · Two phones | Takes 2 and 3 | Held-out sync event, drift, dropped frames and single-view comparison |
| [Take 6](https://github.com/The-Ludus-Project/Ludus/issues/4558) · Direct and edit | Takes 2 and 4 | Replace one body performance while keeping face, voice and cuts |
| [Take 7](https://github.com/The-Ludus-Project/Ludus/issues/4559) · Virtual camera | A tracked device and an authored scene | [Synthetic trial](#direct-a-virtual-camera) records, edits and replays a move without the device. A measured physical take remains. |
| [Take 8](https://github.com/The-Ludus-Project/Ludus/issues/4560) · Two actors | Takes 5 and 6 | Compare separate roles and simultaneous acting through a handoff |

For each stage publish the fixture revision, supported input and host
profiles, limits, failure cases and captioned evidence cleared for review.
For playback, verify a clean installed native game without the source
recordings or inference dependencies. Record the actual renderer backend
and device. Qualify other platforms separately.

## Design references

- Thanks to Epic Games for [Animation from Mono Video Capture](https://dev.epicgames.com/documentation/metahuman/metahuman-animation-from-mono-video-capture-in-unreal-engine-and-unreal-editor-for-fortnite?lang=en-US),
  especially the separate face and body solves and sequence editing. Ludus
  would keep its own rig contract and require the muted acting comparison.
- Thanks to Google AI Edge for [Face Landmarker](https://developers.google.com/edge/mediapipe/solutions/vision/face_landmarker).
  Its landmarks, expression scores and transforms illustrate possible
  observations. A character still needs neutral calibration and a rig map.
- Thanks to the OpenCap team for [Best Practices](https://www.opencap.ai/best-practices).
  Fixed calibrated views and joint visibility inform the later depth trial.
  The initial two-phone setup only aligns complementary recordings in time.
