# Phone performance capture for cinematic games

**Roadmap with a [working body trial](#recover-a-body-take-on-the-neutral-mannequin).** A solo creator records a short performance with an
ordinary phone, transfers it to a character, then directs the shot in Ludus.
Start with a fixed camera and one face. A second phone, depth sensor, suit,
live connection or companion app must never be required for that shot.

Today the [character demo](../examples/character-demo.md) plays skinned
motion and corrects grips and foot plants. The [example human face](human-character-generation.md#shape-a-face)
has blink and jaw opening as its two expressions. [Sequencer](sequencer-cinematics.md#scope-and-selected-decisions)
samples cameras and objects. Capturing acting, driving an expressive face
and playing synchronized character and voice tracks are new work.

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
before selecting or distributing a provider. No provider is selected here.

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

## Extend the shot

**Handheld direction.** A tracked phone can preview a World and record
device poses in a separate pass. Calibrate the tracking origin, scale,
device-to-lens transform and lens settings. Convert samples to editable
[camera tracks](camera-systems.md#rail-cameras-and-cinematic-tracks).
Compare raw and stabilized framing. Mark tracking loss or recentering as
a gap or cut. The game never requires the phone.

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
| [Take 7](https://github.com/The-Ludus-Project/Ludus/issues/4559) · Virtual camera | A tracked device and an authored scene | Record, edit and replay a measured move without the device |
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
