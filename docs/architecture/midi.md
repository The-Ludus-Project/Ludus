# MIDI import, audition and playback

**Desktop reader and renderer available.** [Render a WAV](#render-a-wav-on-the-host)
with the installed SDK or [inspect and time a score](#read-a-score-on-the-host)
in a host application. The [MIDI roadmap](audio-content-milestones.md#midi-delivery)
tracks the planned editor controls and catalog import command.

A composer should be able to answer “What does this score sound like in my
game?” before registering anything. A Standard MIDI File specifies events and
timing. The instrument bank determines the sound. Ludus will keep both inputs
reproducible, render once on the host and play the resulting audio through the
same path in preview and in the game.

| Composer needs | Delivery path | Trade-off |
| --- | --- | --- |
| Hear and ship a cue from a sequencer, script or LLM | Render a stereo WAV and reference it from Music v1 | Fixed instrumentation and a larger package, with no synthesis cost during play |
| Bring in percussion on entering combat | Render aligned groups of channels for [Music v2](audio-authoring.md#dynamic-music-extension) | More storage and concurrent streams |
| Change the instrument on an upcoming note in response to play | [Evaluate live synthesis](#live-synthesis-decision) separately | Requires a bank on the device and a hard per-callback budget |

The first delivery targets desktop authoring and installed host tools. A game
can play a render wherever its existing audio profile admits it. Browser
authoring, MIDI hardware, recording, a piano roll, DAW plug-ins, MIDI export and
network generation are outside this delivery. Files from generators follow the
same validation as any other file.

## Render a WAV on the host

Use the native SDK's `bin/ludus-midi` from a directory containing the score.
All paths are relative to that working directory. Pick a **new** output
name in an existing directory. A failed command returns nonzero and leaves
existing files alone. No MIDI device, sound service, system bank, plug-in
or network connection is required.

```sh
ludus-midi render cue.mid take.wav
ludus-midi render cue.mid quieter.wav starter-v1 500
ludus-midi render cue.mid custom.wav instruments.json
```

The optional last argument is linear gain in thousandths, from 0 to 1000
(default). For clipping, retry with the reported lower gain. For an unmapped
attack, check the channel, bank and program or drum key at the reported tick.
Open the resulting stereo 48 kHz PCM16 WAV in a player or
[import the audio](../examples/audio-content.md#composer-workflow). The command
creates no catalog entry or Music definition.

### Starter sounds and reuse

The built-in `starter-v1` covers bank 0. Program 0 is a soft triangle,
program 41 a brighter triangle and saw blend. Channel 10 key 36 is a short
descending kick. These are original Ludus sample generators in
`modules/audio/midi/src/bank.cpp`, with no recordings or General MIDI sound
equivalence. The pitched samples loop eleven A3 cycles in 2,400 frames
(root 57, 220 Hz). All have a 96-frame attack and unity patch gain. The
pitched release lasts 4,800 frames. The kick ends after 7,200 frames.

The starter sounds ship under the repository MIT license, copyright 2026
Alegruz. You can use them in rendered game audio. Include the copyright
and permission notice from `share/Ludus/licenses/starter-v1-LICENSE.txt`
when distributing the bank or substantial portions of it. Clear rights
to the composition and any project samples separately.

### Project bank version 1

For example, save this as `instruments.json` and supply your own mono
48 kHz `samples/bell.wav` recorded at middle C. Replace the example
credit and terms with the actual source and rights. Use a score with
program 0 on a melodic channel.

```json
{
  "version": 1,
  "rate": 48000,
  "origin": "Bell recorded by the project composer",
  "terms": "Project use and game distribution permitted",
  "patches": [
    {
      "sample": "samples/bell.wav",
      "bank": 0, "channel": 0, "drum": false, "number": 0,
      "root": 60, "gain": 800, "attack": 24, "release": 2400,
      "begin": 0, "end": 0
    }
  ]
}
```

All fields are required. Use 1–256 distinct rows. Origin and terms are
nonempty strings of at most 255 bytes each. Each sample must be a regular
`.wav` or `.flac` file under the project root. Content rejects traversal
and symlinks below that root. Samples must decode to finite mono values
in the range −1 through 1. Repeated references count once per row.

- Use bank 0–16383 and program or drum number 0–127. Channel 0 is the
  default map. Channels 1–16 override matching rows. Use `drum: true` for
  percussion key numbers on channel 10. A project map replaces the starter.
- Set the sample's root key (0–127) and gain (0–1000). Attack and release
  are linear ramps in output frames, each 0–96,000. Set both loop endpoints
  to zero for natural sample end or use an increasing half-open frame range
  within the sample. The loop continues under the release envelope.
- Drums play once at recorded pitch, up to 96,000 frames. Use zero loop
  endpoints and zero release. Note-off does not stop a drum. CC 120 does.

### Render from a worker

Link the same `Ludus::Midi` component as the reader. Include
`<ludus/audio/midi/render.h>` and call `MakeStarterBank` or `ReadBank`
with a project root and captured manifest. Check the returned diagnostic
before calling `RenderScore(score, bank, wav, options, cancellation)`.
Only a successful call replaces the caller's `foundation::Array<uint8>` WAV.
Keep the score and bank immutable through the call. Cancellation is cooperative
between events, render blocks (128 frames by default, 1–4096 allowed) and
sample decode chunks. File reads are synchronous.

Set `HasLoop`, `BeginTick` and `EndTick` to request a loop check.
`RenderReport` returns source frame boundaries and flags carried state just
before events at either seam. Use `TryGetFrame` for other ruler positions.
Inspect `UnmatchedReleases`, `Peak` and `Error` before offering playback.

Renderer version 1 uses equal-tempered semitone ratios rounded to Q24,
linear interpolation between adjacent ratios for bend, and linear sample
interpolation with a 24-bit fractional phase. Velocity, CC 7 and CC 11 scale
amplitude linearly (both controllers start at 127). Pan starts at 64 with
both sides at unity and fades the opposite side linearly to zero at
0 or 127. The first attack frame uses 1/attack. Release starts from the
current attack level and ends at 1/release of that level. Voice gain uses 16 fractional
bits with truncation. Accumulate in attack order in signed 64-bit integers,
apply master gain and round to nearest PCM16, ties away from zero. No dither,
normalization or voice stealing is applied.

## Hear a cue before saving

The following editor workflow is planned.

1. Choose **Content → Import audio** or **Audio → Import audio** and pick
   `.mid` or `.midi`. Both open the same draft. Show format, duration, tempo
   and meter changes, tracks, channels, programs and unresolved sounds. Display
   channel numbers 1–16 and label program numbers 0–127.
2. Choose the supplied starter bank or a project bank. Show the resolved patch
   per channel and program. Select **Play** to render and audition the draft.
   Show preparation progress, **Cancel**, **Stop**, playhead, waveform and peak.
   Neither a catalog entry nor a Music definition is required to listen.
3. Change a mapping or render gain and play again. Mark the earlier render with
   its revision while the replacement prepares. Show a tick ruler with the
   corresponding source frames. Audition a proposed loop across its seam.
4. Choose **Import** and supply a stable source ID such as `source/harbor`.
   Publish exactly the admitted full mix. Offer **New music** with that ID
   filled in. Save `music/harbor` separately with the chosen bus, gain and loop.
   Cancelling this last step leaves a usable registered source.
5. Reopen the source in Content to inspect the recipe, audition or **Reimport
   selected** with a new score. Show changed programs, duration and affected
   loops before applying. Keep the Music ID and saved frame ranges. A tempo
   change can move a beat even if the old loop still fits. Show that difference
   and offer to open Music for an explicit edit.

A missing patch produces an actionable row, for example “Track 2, channel 3,
program 41 at tick 960 has no instrument. Choose a patch or replace the bank.”
Select the row to focus its mapping. Keep the draft editable and the last good
render playable. A device error disables listening only. Keyboard users can
complete the same steps. Respect the editor's dirty switch and undo policies.

## Ownership and execution

| Owner | Inputs and result | Lifetime |
| --- | --- | --- |
| Host MIDI reader | Bounded score bytes to owned ordered events, tempo segments and diagnostics | Worker, independent of Qt and devices |
| Host instrument renderer | Timeline, immutable patch data and recipe to staged PCM WAV, peaks and frame report | Cancellable job with reserved memory |
| Content import service | Prepared artifacts and expected digests to registered sources | One publication gate shared by CLI and editor |
| Editor Audio workspace | Draft, job generations, playback commands and errors | GUI owns edits. The preview control worker owns AudioSystem |
| AudioContent and Audio | Music ID to a leased stream and mixed output | Existing game and preview sessions |

Extract the shared import operation from the editor's native import path.
Keep Qt dialogs and progress presentation in the editor. The host library
uses explicit statuses and owned inputs, with no engine exceptions. It links
the existing audio inspection and Content services. The game, browser runtime
and audio callback acquire no host tool dependency.

A proposed installed invocation is
`ludus-midi import harbor.mid --bank starter-v1 --content content --id source/harbor`.
A dry run reports the resolved inputs, limits, output frames and key without
publishing. Rebuilding by ID uses the saved recipe. Return nonzero with the
same stage, location and remedy as the editor on failure. No UI, device or
network is required.

Each edit advances the draft generation. A job captures project epoch, source
ID, generation and input digests. It moves through **Reading**, **Resolving**,
**Rendering**, **Validating** and **Ready**, or ends **Failed** or **Cancelled**.
Check cancellation between chunks and render blocks. Only a current Ready result
can replace the draft render. **Play** prepares that WAV as a temporary Music
stream with the selected playback settings in the isolated
[preview session](audio-authoring.md#editor-document-and-preview-ownership).
Switch after prefill succeeds. **Stop** invalidates pending play requests as
well as stopping active playback. Retire buffers after worker and stream
release. Project switch, launch and shutdown invalidate outstanding work and
drain preview through the existing shutdown path. No GUI join or callback I/O.

## Read a score on the host

Use the native SDK component `Midi` on a worker. The desktop editor links the
same library. The reader opens no device, does no file I/O and has no Qt
dependency. It stays out of the browser and game playback paths.

```cmake
find_package(Ludus CONFIG REQUIRED COMPONENTS Midi)
target_link_libraries(my_tool PRIVATE Ludus::Midi)
```

Include `<ludus/audio/midi/score.h>`. Capture at most `MAX_FILE_BYTES` and
keep those bytes immutable through the synchronous call. For example, a
draft owner can retain its last successful `Score` across attempts.

```cpp
namespace midi = ludus::audio::midi;

midi::Diagnostic Inspect(ludus::foundation::BorrowedView<const ludus::foundation::uint8> capture,
                         midi::Score& inoutDraft, midi::Cancellation cancellation) noexcept
{
    return midi::ReadScore(capture, inoutDraft, cancellation);
}
```

On failure show `Diagnostic::Repair` with `Source.ByteOffset`, the zero-based
track and tick when known, and `Required` and `Allowed` for limits.
`MAX_TRACKS` means the error is outside a track. A malformed delta reports
the preceding tick. Cancellation preserves the previous score and its views.
On success the new score owns all event and text storage. Display names and
markers as plain text using the offset and length in each event. Bytes outside
printable ASCII become `?`. The total text payload fits within the file limit.
`SkippedMetadata` counts omitted events.

Read `ChannelMask` as bits 0–15. Use `Meter{}` for 4/4 until a
`Kind::TimeSignature` event. Meter requires nonzero counts and a denominator
exponent of 0–31. The reader accepts the channel messages in the first
renderer policy below and rejects pressure and unlisted controllers.
Use `TryGetFrame` for ruler ticks through `EndTick` and `GetEvents` for each
half-open frame interval. Dispatch events at `EndFrame` once before draining
tails, even when the last audio block ends exactly there.

## File and timing contract

Accept SMF format 0 with one track and format 1 with simultaneous tracks,
positive ticks per quarter note (PPQ) and one shared timeline. Read big-endian
chunk lengths within the captured extent. Validate header, declared track
count, data bytes, four-byte maximum variable-length quantities, track-local
running status and a final End of Track in each track. Clear running status
on meta and system-exclusive events. Reject truncation, trailing data, format
2, SMPTE division, system-exclusive data and unsupported system messages.
Report byte offset, track, tick where known and how to re-export.

- Expand deltas to checked absolute ticks. Merge by tick, file track index,
  then event ordinal. Channels share state across tracks. Retain this order
  even when multiple ticks land on one sample frame.
- Read tempo and meter from the first track. Reject conflicting changes of
  the same kind at one tick or changes elsewhere. Start at 500,000 microseconds
  per quarter and 4/4 when unspecified. Reject zero tempo and invalid meter.
  Meter labels the ruler. It never rescales elapsed time.
- Retain bounded track names and markers as plain display text. Skip other
  well-formed metadata by length and summarize omissions. Markers never
  execute actions or silently change loops.
- For each constant-tempo interval ending at or before tick `t`, including
  the partial final interval, accumulate `deltaTicks * microsecondsPerQuarter`.
  Map to the first frame at or after the event using
  `ceil(sum * 48000 / (PPQ * 1000000))`. Carry the exact remainder between
  intervals using checked quotient and remainder arithmetic. Fail on overflow.
  A tempo change governs the interval starting at its tick.
- Apply events before rendering their frame. Render blocks cover
  `[start, end)`. An event at the end belongs to the next block. Preserve
  leading rests and trailing silence through the latest track end. Release
  outstanding keys and pedals there and drain any remaining bounded tails.

For a test at 480 PPQ, change tempo from 500,000 to 750,000 at tick 480.
Ticks 0, 480, 720 and 960 map to frames 0, 24,000, 42,000 and 60,000.
At 960 PPQ and 500,001 microseconds per quarter, ticks 1 and 960 map to
26 and 24,001. Rounding each tick independently would end at 24,960.

## Instrument and mix contract

Ship a small, original, versioned starter bank with melodic and percussion
samples and explicit reuse terms. Show its approximate timbres before play.
Do not claim General MIDI sound equivalence. Allow a project bank to bind a
program to a pitched mono sample with root key and finite release, or a drum
key to a one-shot. Use validated project WAV or FLAC inputs and the existing
decoder. The bank manifest records rate, tuning, gain, envelope, optional
sample loop, provenance and distribution terms. Never consult a machine's
default synth, fetch missing instruments or silently substitute a piano.

| Input | First renderer policy |
| --- | --- |
| Note on/off | Velocity zero releases. Pair overlapping keys FIFO per channel and key. Warn on unmatched releases. Bind the patch at attack. |
| Program and bank | Start at bank and program zero. Latch CC 0/32 on program change. Resolve explicit overrides first, then bank and program. Channel 10 uses the percussion key map by default. |
| CC 7, 10, 11, 64 | Volume, pan, expression and sustain affect held voices. Pedal values at least 64 defer releases until pedal up. |
| Pitch bend | Center 8192, fixed two-semitone range on pitched voices. |
| CC 120 and 123 | Silence the channel immediately or release its keys respecting sustain, respectively. |
| Other controllers, pressure or unsupported patch | Diagnose before playback. Require a supported export or explicit mapping where applicable. |

Version the sample interpolation, attack and release rules, tuning table,
controller defaults, pan law, accumulation order and PCM rounding with the
renderer. Use stable voice order and fixed-point phase and mixing for repeatable
output. Report clipping with the peak and suggested lower gain. Reject clipped
renders and capacity overflow without normalizing, stealing voices or cutting
tails. Encode canonical stereo 48 kHz PCM16 WAV without timestamps.

A loop belongs to the Music definition in half-open source frames. Convert
both proposed tick boundaries with the same absolute mapping. Reject collapsed
or out-of-range intervals. The decoded waveform repeats exactly those frames,
including any carried sound. No notes retrigger at the seam. Warn about keys,
pedal or releases crossing a boundary and let the composer listen and adjust.

## Reproducible publication

Keep a source's provenance reachable from its immutable catalog path. For
example, the proposed source entry is

```json
{
  "id": "source/harbor",
  "kind": "audio-source",
  "path": "sources/midi/54c1/mix.wav"
}
```

Here `54c1` abbreviates a full SHA-256 key. Use a reserved directory layout
for MIDI imports. Each directory contains the WAV, captured SMF, bank manifest,
referenced sample snapshots and a versioned `recipe.json`. Keep them in source
control. Validate project-relative paths through Content, forbid traversal and
reject incomplete or mismatched revisions. Identical audio from different
scores can have different recipes. The catalog path identifies which one to
reopen without a second mutable index.

The recipe records schema version, input and bank digests, patch overrides,
channel selection, render gain, renderer version, output profile, frame count
and WAV digest. Compute the directory key over a canonical, length-delimited
encoding of those fields in fixed order. Sort maps by key and omit host paths,
timestamps and the directory key itself. A missing renderer version requires an
explicit rebuild and comparison before replacing the active revision. Only use
instruments whose terms permit the intended source storage and rendered use.
Track any required credits in the game distribution.

1. Capture inputs and expected catalog and dependent document digests. Reserve
   the candidate budget while accounting for the previous preview. Inspect the
   completed WAV through Audio and validate every dependent definition against
   its actual format, rate and frame count.
2. Stage the complete immutable directory. Verify any existing key before
   reuse. Recheck input digests, generation and dependencies, then use the
   [Content catalog switch](content-resources.md#saving-and-replacing-content)
   as the sole publication point. Cancellation before commit leaves the old
   catalog intact. After commit report success. Report orphaned files on a
   failed switch. Existing leases keep the prior revision alive.
3. Route replacement of a MIDI-backed row through its recipe. Show conflicts
   instead of overwriting a different source kind or discarding provenance.
   Reimport never rewrites a Music document. For a shorter replacement, name
   the affected ID, new frame count and required end frame. Offer another file
   or an explicit loop edit followed by retry.
4. Package by the existing explicit dependency closure. For `music/harbor`,
   include the Music definition, registered WAV and required catalog/manifest
   records. Never recursively package the source directory. Verify staging
   digests without rerendering. Test a relocated install with the authoring
   inputs, editor and synthesizer absent.

### Admission and cost

The host reader admits at most 4 MiB per SMF, 64 tracks and 200,000 events
including metadata and ends. It validates the entire capture and counts
events, tempo segments and text before allocating, then decodes and sorts in
place. See [measured reader boundaries](../development/audio-content-evidence.md#midi-reader-m1).

The renderer limits are 64 concurrent voices including releases,
32 MiB of decoded bank data and two seconds of release per voice.
The renderer stages frames in one
reserved byte array. A compile-time 128 MiB payload budget covers the captured
score and timeline, bank samples and rows, mixer, previous WAV and candidate.
Bank preparation is a separate phase. The command releases JSON and encoded
sample buffers before reading the score. See the
[render measurements](../development/audio-content-evidence.md#midi-renderer-m2).

Reuse Audio's `BROWSER_ENCODED_CAP_BYTES` for each encoded source and Content's
[document and save limits](content-resources.md#limit-ownership) independently.
For a 44-byte header, the current 32 MiB import cap permits
`floor((33554432 - 44) / 4) = 8388597` stereo PCM16 frames, about 174.76 seconds
at 48 kHz **including tails**. Preflight the end tick and check the actual
tail while rendering. For a longer cue, show the required bytes and offer a
shorter selection in the source tool or an external FLAC export that fits.
Do not truncate or raise an unrelated budget. Browser playback still needs
its own decoded and peak admission checks.

## Dynamic layers

Assign each used channel to exactly one stem. A track is a display grouping
and may share channels with another track. Resolve channel state on the common
timeline, then render the groups with the same origin, rate, gain calibration,
end and loop. Preserve leading silence and pad each group to the common final
frame. Validate mixed peaks and compare the recombined stems against the
full mix within one PCM16 unit per stem per channel for independent rounding.

Require a single tempo and meter representable by Music v2, with exact
quarter-note rate `60000000 / microsecondsPerQuarter` reduced to its rational
terms. Offer a single baked cue for an incompatible map. Validate the whole
set, including outgoing and prefilled streams against the existing four-stream
limit, before switching all source entries in one catalog update. Author the
Music v2 definition separately. MusicDirector owns transitions and the mixer
owns transport. A muted layer continues advancing. Game ticks never advance
a second MIDI clock.

## Live synthesis decision

Evaluate one case that a fixed mix cannot express cheaply. Change the next
phrase's instrument after a gameplay cue and compare against pre-rendered
variants. Keep this experiment off the default runtime path.

- Prepare ordered frame events and resident patches off the audio thread.
  A future shared cooked format belongs to a versioned FoundationBase-only
  interface with checked, field-wise serialization. The runtime never parses
  SMF or links the cooker. Package only banks cleared for redistribution.
- Deliver copied requests from the game presentation phase. The control
  owner pins the revision and admits a whole plan against bounded queue,
  event density and voice budgets. Acknowledge accepted frames and reject
  late or over-capacity changes explicitly. Preserve the prior plan.
- Split mixer blocks at event frames using the actual session rate. Preserve
  voice and pedal state across blocks. For the first trial restart loops from
  a prepared controller snapshot at a silent boundary. Reject crossing voices.
  Stop and device reset retire voices before releasing their leases. No
  allocation, I/O, locks, logging or unbounded event runs in the callback.
- Compare rendered markers and PCM with the offline reference at matched
  rates. Measure worst callback time against its deadline, overruns, memory,
  package size and transition latency on named targets. Publish a decision
  and limits before adding a runtime API. Unsupported targets return a clear
  status. A game may explicitly select a separately packaged baked cue.

## Specification sources

Thanks to The MIDI Association for [Standard MIDI Files, RP-001](https://midi.org/standard-midi-files),
[Summary of MIDI 1.0 Messages, Table 1](https://midi.org/summary-of-midi-1-0-messages)
and [MIDI 1.0 Control Change Messages](https://midi.org/midi-1-0-control-change-messages).
These define the interchange vocabulary. The restricted event set, ordering,
instrument choices, limits and publication rules above are Ludus design decisions.
