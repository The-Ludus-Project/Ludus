# Virtual Camera

**VC0 replay, VC1 Mac tracking and VC2 iPad viewfinder** · [Design issue #4548](https://github.com/The-Ludus-Project/Ludus/issues/4548)
· [Delivery roadmap](#delivery-roadmap)

An operator crouches behind a wall in the open World, rises to frame a
character and pulls focus as the character walks away. A director watches
on another screen. The level artist can still orbit the scene in the Editor
and see the moving camera and its frustum. After the shot, the operator can
edit the move in Sequencer and render it again.

The physical device measures motion. The virtual camera has a position,
orientation and lens in the World. Its image comes from the World renderer.
This is a single camera view. Headset stereo and late updates belong to the
[XR design boundary](camera-systems.md#renderer-views-projection-and-history).
Compositing the room into the shot is outside this proposal.

## Replay a tracked shot

Open the World you want to film in the native Editor. Wait for the project
graph to draw, frame the subject, then choose **View → Virtual Camera replay…** (on Mac, **View → Virtual Camera…**)
in the World viewport. In the separate window the camera travels 1.5 metres
right, returns through centre, moves left and returns home in eight seconds.
It pans towards the subject by up to 0.25 radians. At one World unit per
metre, a subject six units ahead should stay near the middle of the shot.

Orbit the main view to see the moving frustum. Its edges correspond to
the last image displayed in the monitor. Changes applied to the World
appear in the shot without saving. **Restart from current view** (**Switch to replay from current view** on Mac) copies the
current framing and lens. Closing the monitor removes the overlay. No camera
entity, undo entry, player movement or recording is created.

The monitor requests a 640 × 360 raster output on the World device and fits
the resolved extent inside its window. It owns a private graph and camera
history. The GUI timer services one outstanding frame at a time. On each new
submission it samples elapsed monotonic time immediately before view
extraction. Slow readback skips intermediate poses. Playback speed stays
constant. A failed replacement keeps the last image and reports the failure.
Changing Worlds or stopping the device retires the session.

![World frustum and camera view at zero and two seconds](../assets/editor/virtual-camera-replay.png)

The software renderer shows the same replay at the start and two seconds
later. The left column shows the frustum in a fixed overview. The right
column shows the shot extracted from that pose. The Editor monitor uses
the project’s GPU raster graph.

### Check the live replay

These two views come from one World Demo session on an Apple M5 running
Metal. After the monitor started updating, the test moved the World view
back and to the side. The yellow frustum points at the board. The monitor
kept its own head-on view of the red square and the green bar.

![World viewport showing the replay frustum beside the board](../assets/editor/virtual-camera-world.png)

![Virtual Camera monitor showing the board from the tracked pose](../assets/editor/virtual-camera-monitor.png)

To repeat the capture on macOS, build `ludus_editor_tests` with World Demo
and Editor render preview enabled. Run from the checkout in a desktop session.

```sh
mkdir -p out/replay
QT_QPA_PLATFORM=cocoa LUDUS_EDITOR_VIRTUAL_CAMERA_CAPTURE="$PWD/out/replay" \
  out/build/macos-clang-development/apps/editor/ludus_editor_tests '[virtual-camera]'
```

Inspect `world.png` and `camera.png` together. The test checks all 12 frustum
edges and verifies that closing the monitor removes the outline. For an
offscreen Qt run, leave the capture variable unset. That platform can check
the changing monitor image but disables the interactive World overlay.

### Use the installed camera library

Link `Ludus::GameplayCamera` and include
`<ludus/gameplay/camera/tracking.hpp>`. Copy the starting `CameraSample` into
`TrackingBinding::Start`, choose a separate nonzero output and identify the
World. Call `TrackedCamera::Start` with the calibration sample, then
`Submit` each later sample in order. Call `Present` after simulation
interpolation with a `TrackingPresentation` containing the selected World ID and monotonic
time in microseconds.
Use the returned sample for the dedicated view only. The
[installed consumer](https://github.com/The-Ludus-Project/Ludus/blob/develop/tests/sdk_consumer/tracking.cpp)
uses the same `MakeTrackingReplaySample` source as the Editor.

- Submit from one owner thread. The queue holds 16 unread poses plus the
  most recent past pose. Overflow rejects the newest input. Keep sequence
  numbers and capture times strictly increasing within a generation.
- Use metres, +Y up and −Z forward. Keep each mount and relative translation
  component within 10,000 metres. Only local offsets narrow to float32.
  Subtract the render origin from the float64 World position at extraction.
- Positions interpolate linearly and orientations take the shortest arc.
  The age bound is 100 ms. Call `LoseTracking` on a quality loss. A stale
  presentation also freezes the shot. Use `GetView` while held, then
  `Resume` with a fresh sample to rebase at that shot. Use a new generation
  and `Start` for a replacement session.
- The camera tests allow 0.00001 World units of position error and 0.00001
  absolute quaternion dot-product error for calibrated motion. The synthetic
  trace must match exactly at shared timestamps at 25 and 100 Hz, including
  the return to the start.

## Drive the Mac view from an iPad

Use an ARKit world-tracking iPad running iPadOS 17 or later and a Mac with
the [native Editor prerequisites](../wiki/getting-started/install.md) and
full Xcode with the iOS SDK. Turn on Wi-Fi and Bluetooth on both devices.
The tracker uses Bonjour to find the selected Mac over a local network or
a nearby peer link. The Mac draws the shot and can send its picture back to
the same iPad. The iPad sends motion and timing only. No recording is
enabled in this version.

### Build from a fresh checkout

From the repository root, prepare the Editor with render preview, then
generate the independent tracker project. Substitute a bundle identifier
unique to your Apple development team.

```sh
./init.sh --cli macos-clang-development --preset-only --with-editor --with-tests --configure-editor-only
./scripts/build macos-clang-development --target ludus_editor
out/host-tools/venv/bin/cmake -S apps/pose_tracker -B out/tracker -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 \
  -DLUDUS_TRACKER_BUNDLE_ID=org.example.myteam.LudusTracker
open out/tracker/LudusTracker.xcodeproj
```

In Xcode sign in under **Settings → Accounts**. Select **LudusTracker**,
select your team under **Signing &
Capabilities**, enable automatic signing and choose the physical iPad as
the destination. Trust the Mac and enable Developer Mode on the test iPad
if prompted. Run the app. If iPadOS asks you to trust the developer,
check your own identity under **Settings → General → VPN & Device
Management** on the iPad before trusting it. Launch the Mac Editor with
`./scripts/editor --preset macos-clang-development`. Build the app and the
Editor from the same checkout. After updating an existing checkout, run the
`cmake -S apps/pose_tracker` command again before building in Xcode.

### Pair, calibrate and stop

1. Open the desired World and frame a subject. To start from a particular
   camera, look through it first. Choose **View → Virtual Camera…** in
   the World viewport. **Pair iPad** switches from the moving replay to
   a dedicated **Session Camera** at the current view. Authored cameras
   remain unchanged. Only the paired iPad can drive this output.
2. On iPad tap **Scan Mac code**, allow Camera access and point the iPad
   at the QR code on the Mac. Allow Local Network access on both devices
   and incoming connections on the Mac. With Universal
   Clipboard, **Copy code** on the Mac and **Paste** on the iPad also work.
   The code grants one pairing attempt. Keep it out of screenshots and
   messages. If it expires, choose **Pair iPad** again and scan the new code.
3. Wait for **Approve on the Mac**. Match the short Mac ID on both devices,
   then choose **Approve**. Check the destination Mac and Session Camera on
   iPad. Choose **Start sharing pose**. If Camera access was refused,
   use **Open Settings**, allow Camera and pair again. Scanning a code
   does not start motion sharing. Camera images stay on the iPad. The
   Mac picture appears on the iPad once sharing starts. When
   tracking is ready, frame your subject in the World view. Hold the iPad
   where you want to start and choose **Calibrate from current view**
   once. **Live · Starting position set** confirms that this position
   is zero. You can shoot immediately. One metre moves one World unit.
   Orbit the primary view to see the frustum. An applied edit appears without saving.
4. If the shot holds, uncover the camera and move slowly in a well-lit
   space. **Reset tracking** on iPad starts a new origin. After tracking
   recovers choose **Resume here** on the Mac to keep the last displayed
   framing. To replace the shot with the observer’s framing, choose
   **Details → Reframe from World view** outside a check. On disconnect,
   pair again and resume. Replacing the World closes the monitor and requires a new selection.
5. **Stop sharing** on iPad cancels locally even when disconnected.
   Check for **Sharing stopped** before handing over the device. Leaving
   the app during sharing also stops it. **Revoke**, switching to replay
   or closing the monitor ends the Mac grant. A fresh key, Mac approval
   and local Start are required to share again.

![Mac pairing panel with an inactive example code and two-minute countdown](../assets/editor/virtual-camera-pair.png)

Scan the code in your own Editor window. This example uses an inactive
code and a synthetic Mac ID. The countdown shows how long you have to
scan or paste before you need a fresh code.

| Sharing pose | Sharing stopped |
| --- | --- |
| ![Active sharing, Mac ID, camera and Stop sharing button](../assets/editor/virtual-camera-sharing.png) | ![Stopped state offering Scan Mac code and Paste](../assets/editor/virtual-camera-stopped.png) |

These iPad Simulator layouts use synthetic state and predate the Mac
picture, which now fills the space above **Stop sharing**. Check that the recipient
and **Stop sharing** appear together and that the stopped screen requires
a fresh code. Physical tracking and the operator trial require a real iPad.

### Watch the shot on the iPad

The iPad shows the Mac's Session Camera above **Stop sharing**. It is the
image from the Mac monitor, without the Editor window, gizmos or frustum.
Applied World edits appear in it without saving, cooking or reinstalling.
The line under the picture names the camera, the World revision the Mac
drew and the resolution. Rotating the iPad moves the controls around the
picture. The shot keeps its 16:9 shape and does not rotate.

| iPad | Meaning |
| --- | --- |
| **Live** | The picture follows your motion. |
| **Shot paused** | The Mac holds the framing. Calibrate or choose **Resume here** on the Mac. |
| **Picture stalled** | No current picture for half a second. The last one stays visible. It clears by itself when a current picture arrives. Keep the iPad close to the Mac if it repeats. |
| **No picture yet** | The message in the picture area names the next step. |

Approving an iPad also lets it watch while **Show on iPad** is checked in
the Mac panel. Clear it before or after approval to withdraw the picture.
Tracking continues, and the iPad says how to bring the picture back. The
picture ends with **Stop sharing** or **Revoke**. The checkbox reports
**Waiting**, **Live** or **Stalled**. A refused device or a failure appears
beside it. **Details** adds the timing described in
[Check the viewfinder](#check-the-viewfinder).

### See how far the camera moved

**Shot from start** reports the displayed camera's displacement in centimetres
along the right, up and forward axes of the starting view. The values freeze
with the shot. Calibration and **Resume here** set a new starting point.
The readout can differ from incoming sensor data while the renderer is busy.

For a clear comparison, frame a nearby object against a distant background.
Slide sideways without turning the iPad. The nearby object should move
farther across the image than the background. In a wide shot, a small
slide can be hard to see. In the 640 × 360 test room an 8 cm slide shifted
the yellow player by just two pixels. In an orthographic view, moving
forward does not magnify the subject. Use a perspective view to check depth.

The Mac uses gravity at calibration to align the sensor with the starting
view in portrait or landscape. Keep the camera pointing into the room.
When the camera points almost straight up or down, the Mac keeps the
sensor axes because gravity cannot establish the horizon. The alignment
stays fixed as you roll the iPad during a shot.

### Try the guided checks

After calibration, the Mac shows one instruction at a time. Both checks
are optional. **End check** returns to shooting. To stop sending motion,
use **Stop sharing** on the iPad.

- **Check motion** advances when the monitor displays a frame for each
  movement. Slide sideways, lift, move forward, then pan, tilt and roll.
  Next, cover the rear camera until tracking pauses. Uncover it and
  choose **Resume here** when the Mac offers it. Repeat with **Reset
  tracking** on the iPad. Compare the framing yourself. The guide
  detects tracking loss and an origin change. It cannot tell whether
  the framing looked right. A late packet alone does not count as a
  camera interruption.
- **Measure travel** uses two real tape marks on a table. **Set mark A**
  starts a separate measurement without moving the shot. Follow the
  direction and countdown on the Mac. A round trip counts after a steady
  pause at each end. The last step reports the largest travel error and
  return drift across ten trips. If tracking pauses, resume the shot,
  end the interrupted check and start again at A.
- **Details** shows the recipient, distance from calibration, rotation,
  sample age, clock uncertainty, discards and holds. The travel check
  measures from A, which can differ from the camera calibration point.

![The optional travel guide shows how to place A and B before setting zero](../assets/editor/virtual-camera-guide.png)

The synthetic shot stays visible while the guide explains where to
place the two marks. **Set mark A** is available only during setup.

### Recover a connection

- **Connecting to nearby Mac…** means the iPad is trying to reach the listener.
  If the Mac never sees the request, check Local Network permission and
  turn on Wi-Fi and Bluetooth on both devices, then scan a fresh code.
- **Approve on the Mac** means the authenticated link is ready. If you
  did not initiate the request, choose **Revoke**.
- **Waiting for a fresh pose** means motion data arrived too late or
  stopped arriving. The last shot stays on screen. Once the signal
  recovers, **Resume here** keeps that framing and resets the shot offset.
- If the Mac rejects the code or the listener has closed, open **Pair iPad**
  and scan a new code. Never reuse an earlier clipboard entry.

| Tracking has returned | After **Resume here** |
| --- | --- |
| ![Paused monitor with the shot 50 cm right of its start](../assets/editor/virtual-camera-paused.png) | ![The same framing with the shot offset reset to zero](../assets/editor/virtual-camera-resumed.png) |

In this synthetic Metal test the tracker moved 50 cm right before losing
tracking. Compare the yellow square and the edges of the board. They stay
in the same place while **Shot from start** returns to zero. The next move
starts from the held shot, even if the iPad moved during the pause.

### Check tracking and latency

The one-writer listener uses Network.framework TLS with a random 128-bit
pre-shared key. Bonjour advertises a random service name only. Scanning
or pasting transfers the name and key together. The offer expires after two
minutes and the listener closes after authentication.
Protocol v1 fixes the pose-only role and camera.
Each length-prefixed JSON record is limited to 768 bytes. The Mac requests
one pose at a time. When both peers support it, the iPad answers on the
next ARKit update. A 25 ms timer lets the sender report its latest state
if the camera stalls. The Mac spaces request starts at least 8 ms apart.
With older peers it waits 16 ms after each reply. Silence expires the
active link after three seconds on the host. Stop retires the outstanding
request, including any pending frame callback.

The Mac checks the full exchange against the 50 ms round-trip limit and
the 100 ms worst-case age limit. The iPad reports how long it waited for
a frame. The Mac rejects a wait longer than the exchange or 25 ms. It
maps the iPad send time to the midpoint between request time plus that
wait and receipt, then subtracts the device’s frame age. Half the remaining
interval bounds the clock error. A fresh pose wakes the monitor to start
rendering immediately if the shared surface is available. While the UI
is busy, newer poses replace the pending sample. The monitor timer still
services unfinished GPU work and checks for stale input.
The monitor reports the distance and angle from the last calibration and
the median and 95th percentile age at the last 300 tracked view extractions.
A rebase starts a new measurement window.

### Check the Mac tracker connection

Run the [replay capture](#check-the-live-replay) with
`LUDUS_EDITOR_TRACKER_LOOPBACK=1` to drive the same monitor with a synthetic
sender over TLS. The sender reads the QR image from the panel. The test
applies an unsaved edit, checks the moving view and frustum, undoes the
edit and replaces the World. It also revokes the grant and pairs a
stationary replacement at a different position. The displayed pixels
must match the held shot before and after **Resume here**. Run
`out/build/macos-clang-development/apps/editor/ludus_pose_link_tests`
for admission, refusal, expiry, malformed input, revoke and Stop cases.

For a repeatable timing check, also set `LUDUS_EDITOR_TRACKER_TIMING=1`
and keep the capture directory set. The sender simulates a 60 Hz sensor
with 30 ms between capture and callback. The monitor writes its first
complete 300-extraction window to `timing.txt`. A hold during the window
fails the run. Compare runs on the same hardware and network. This test
does not measure physical iPad accuracy or motion-to-display latency.

These views show the TLS loopback test on an Apple M5 running Metal.
The test opens `room.world.json` directly, moves the player start to
X = −3 and applies the change without saving. Look for the yellow frustum
in the World overview and the yellow square to the left of the red square
in the independent monitor. **Shot from start** shows 45 cm right with
no vertical or forward movement. The test uses synthetic motion on this Mac.
It cannot establish physical tracking accuracy or motion-to-display latency.

![World overview with the yellow frustum pointing at the board](../assets/editor/virtual-camera-tracker-world.png)

![Session Camera with the applied player edit and a 45 cm sideways shift](../assets/editor/virtual-camera-tracker-monitor.png)

### Inspect a physical iPad run

On 30 December 2026, an 11-inch iPad Pro (M4, iPadOS 27.2.1) paired
by QR with an Apple M5 Mac (macOS 26.6, Metal, 60 Hz). A temporary
test driver used the Editor World workspace at `24f72d9dd`. It opened
the Studio project's starting World, switched to `room.world.json`
and applied the player start at X = −3 without saving. The monitor used
the default 640 × 360 raster graph. Bonjour discovered the local service
with peer-to-peer enabled. The specific network interface was not recorded.

The first session disconnected after calibration. After pairing again,
the operator resumed the shot. The guide detected six movements and
two recoveries including a tracking origin change. Compare the yellow
frustum with the tilted board in the shot. The yellow player square
is left of the red square.

![World view showing the Session Camera frustum after recovery](../assets/editor/virtual-camera-ipad-world.png)

![The Session Camera shows the unsaved player position and six detected movements](../assets/editor/virtual-camera-ipad-monitor.png)

These captures predate the **Shot from start** readout and the gravity
alignment change. The operator could see rotation but found translation
hard to judge. The guide then counted incoming poses. The current guide
waits for the corresponding displayed frames. The unmarked trial cannot
establish travel error, return drift or continuity through recovery.

The first complete 300-extraction window after resuming measured
**38.5 ms p50 and 45.3 ms p95** sample age against 35/75 ms targets.
The median missed by 3.5 ms. The host had counted five holds and 51
discards on that connection, including 46 before the first usable pose.
The [earlier run](https://github.com/The-Ludus-Project/Ludus/issues/4562#issuecomment-8228407042)
measured 49.7/63.0 ms. Conditions differed between runs. Measuring motion
to visible response still requires an external recording.

### Measure a physical run

Use the following VC1 acceptance targets for a physical run.

- Use synthetic names and an applied unsaved edit in a non-starting World.
  Put two pieces of tape 0.50 m apart on a table. Hold the iPad upright
  with its rear camera facing the room. Line up the left edge with the
  first mark. In **Measure travel**, choose **Set mark A** once to set zero.
  Slide right to the second mark and back ten times without turning the
  iPad. Pause for two seconds at each end to record distance and angle.
  Aim for at most 0.03 m travel error and 0.02 m and 2° drift
  on return. Check the other five axes, occlusion, reset, suspension,
  reconnect and World replacement. Capture the frustum and shot together.
- Target sample age p50/p95 of 35/75 ms. Film the physical mark and Mac
  monitor together at 120 fps or faster for at least 30 direction changes.
  Divide the frame count between physical and displayed response by the
  recording rate. Target motion-to-display p50/p95 of 100/180 ms. Report
  both distributions, hardware, OS, revision, graph, network, resolution,
  refresh rate, holds and discards. Never publish a pairing key.
- Stop once while connected and once with the Mac unreachable. Move the
  iPad, restore the network and suspend and resume the app. Verify that the
  old session cannot send motion, even after host requests. Start a new
  session and check that **Resume here** preserves framing. The
  [first-time operator trial](https://github.com/The-Ludus-Project/Ludus/issues/4736)
  checks whether someone unfamiliar with the UI can identify the recipient
  and stop sharing unaided.

### How the picture reaches the iPad

```text
pose reply ──> extraction ──> raster readback ──> newest image (1)
                                                       │ free slot
iPad display <── decoder <── TLS connection <── H.264 encoder (≤ 3 in flight)
      └── receipt: decoded, displayed at ──> frees the slot, reports timing
```

The picture uses a second TLS connection. Its key is derived from the
pairing key, and the Mac also checks the random session number that only
the approved pose connection carries. A copied pairing code therefore
cannot open or replace the picture. The viewer can send only its hello and
receipts. It cannot move a camera or change the project. Before sending, the
Mac checks the protocol version, H.264 support and a size limit of
1920 × 1080. Each refusal tells both people what to do.

| Choice | Reason |
| --- | --- |
| H.264 without frame reordering, 6 Mbit/s target | Every ARKit iPad decodes it in hardware. Each picture can be shown when it arrives. |
| Length-prefixed records over TLS and TCP | It reuses the pose link's authentication, discovery and peer-to-peer path, and adds no dependency. |
| At most three pictures in flight and one waiting | A newer image replaces the waiting one before encoding. Old shots never queue behind a slow iPad. |
| CPU image from the existing monitor readback | The encoder and network never hold a GPU resource. On the iPad, decoded surfaces stay alive until Metal finishes reading them. |

TCP repeats lost data, so loss appears as delay. The window limits how much
can be delayed. WebRTC and a datagram transport remain candidates
if physical runs show loss stalls on ordinary Wi-Fi, or for more viewers in
[VC3](https://github.com/The-Ludus-Project/Ludus/issues/4564). Encoding
directly from a GPU surface becomes worthwhile if the measured **draw** or
**encode** stage dominates at a larger output.

Every picture carries its session, sequence, World revision, size, the
iPad's own capture time for the pose it shows, and the Mac's stage
durations. The camera is fixed in the session's welcome.
Each connection starts at a complete picture. So does
recovery from a decoder error. If an iPad stops answering for three seconds
the Mac closes only the picture connection. The iPad reconnects by itself.

### Check the viewfinder

The tracker checks also run the real encoder, decoder and TLS link on one
Mac. They compare the decoded picture with the image sent, before and after
a World edit. They slow, pause and cut the connection, stop and fail the
decoder, and keep a silent viewer connected. They refuse devices without
the key, with the pairing key alone, from another session, and with an
unsupported version, format or size. To keep the matched pair, name an
existing directory:

```sh
mkdir -p out/view
LUDUS_VIEW_EVIDENCE="$PWD/out/view" \
  out/build/macos-clang-development/apps/editor/ludus_pose_link_tests
```

Compare `host.png` with `viewer.png`. The red, green and blue corners and
the white subject must match in place and colour. The
[Mac tracker connection](#check-the-mac-tracker-connection) run also watches
the Editor's own picture and turns **Show on iPad** off and on. With the
variable set it saves the last one as `ipad.png` beside them.

The protocol, pacing, staleness and timing rules use Foundation only. With a
Swift toolchain they run on Linux as well:

```sh
mkdir -p out/view && echo 'ViewChecks.run()' > out/view/main.swift
swiftc -swift-version 5 apps/pose_tracker/View.swift \
  apps/editor/tests/ViewChecks.swift out/view/main.swift -o out/view/checks
out/view/checks
```

**Details** on the Mac reports the last 300 tracked pictures as p50/p95
milliseconds. **Motion to iPad display** subtracts the ARKit capture time
from the time Metal reports the picture on screen. Both come from the
iPad's clock, so it contains no clock estimate. It excludes the response
time of the panel. The stages are pose age at extraction, **draw**, **wait** for a
free slot, **encode**, **network**, **decode** and **display**. Network is
what remains after the Mac's stages and includes the pose link's clock
uncertainty. The line also gives the frame rate, network interface, pictures
in flight and images replaced before encoding.

Target 100/180 ms p50/p95 from motion to iPad display at 640 × 360 on a
60 Hz iPad, with at least 30 pictures a second. That is the
[VC1 budget](#measure-a-physical-run) for the Mac monitor. For a physical run:

1. Start from a clean checkout and [build both apps](#build-from-a-fresh-checkout).
   Pair, calibrate and frame a moving subject. Apply an unsaved edit on the
   Mac. Check that the iPad shows the edit, the new World revision, the whole
   shot and no Editor controls. Photograph both screens together.
2. Move the iPad continuously until **Details** reports 300 pictures. Copy
   the line with both devices' models, OS versions, commit, project graph and
   display rates. Film the physical mark and the iPad screen at 120 fps or
   faster to check the reported median.
3. Rotate the iPad, walk out of range until the picture stalls, and return.
   Turn Wi-Fi off and on. Keep orbiting the World view throughout. It must
   stay responsive, and the iPad must return to a current picture.

No physical iPad run of the viewfinder has been recorded yet.
[#4563](https://github.com/The-Ludus-Project/Ludus/issues/4563) tracks it.

## Operate a shot

The following workflow extends the iPad prototype into the planned live-device phases.

1. Open a World and frame the starting shot. Choose **Virtual Camera**, create
   a session camera from the current view or bind an existing camera, and
   select **Host** or **On device** rendering.
2. Pair a tracker and choose where to watch. The current prototype uses an
   iPad, the Mac monitor and a viewfinder on that same iPad. A
   separate viewer can then join with display-only access.
3. Hold the tracker comfortably, face the intended forward direction and
   choose **Calibrate**. The starting image stays still. Step left to reveal
   the side of the subject or tilt up to see above it. The Editor shows the
   camera name, frustum and focus distance outside the shot.
4. At the edge of the room, hold **Clutch**, walk back and release. The shot
   continues from the same framing. **Recenter** establishes a fresh origin
   at the current shot. **Teleport** deliberately moves to a chosen World
   pose and starts a cut.
5. Choose **Record**, perform the shot, then **Stop**. Review the take and
   either add it to a sequence or discard it. Ending the session releases
   control and leaves the original camera and viewport intact.

These controls are planned. Today's [Play on Device](playable-world-workflow.md#play-on-device)
player renders a packaged revision, and [Sequencer](sequencer-cinematics.md)
can already sample authored tracks. Neither operation establishes live tracking.

## One camera, independent devices

| Operator setup | Pose source | Renderer | Display |
| --- | --- | --- | --- |
| Desktop prototype | iPad | Mac | Separate Editor view |
| Handheld viewfinder | iPad | Host | Same iPad |
| Camera operator and director | Tracked phone or mounted tracker | Host | Separate tablet or attached monitor, optionally both |
| Offline scouting | iPad | Same iPad using a cooked World | Same iPad |
| Live local preview | Paired tracker | Device with a matching revision | Device display |

A physical camera needs a pose provider. An ordinary video signal alone
does not supply scale, position and orientation. A rigidly attached tracker
also needs a measured transform to the lens. The monitor can be a plain
display attached to the renderer or a paired client that decodes video.

```text
Tracker pose and quality ──> session owner ──> evaluated World camera
Operator controls ───────────────┘               ├──> Sequencer take
                                                ├──> host raster view ──> monitor or stream
                                                └──> local raster view + compatible World
```

The branches show possible consumers. Choose one evaluation authority per
camera. In a connected session the host owns the camera and grants one
tracker the right to drive it. It publishes evaluated samples for local
renderers. Offline, the player owns the session and evaluates local input
directly. Switching authority requires a new session generation and an
explicit handoff at the last accepted pose.

### Bindings and presentation

- The Editor or game owns the World binding and the lifetime of the session.
  Give each camera a stable session identity, a World identity, an optional
  authored binding and a logical output. Track device identity separately.
  Replacing a tracker preserves the camera. Replacing the World invalidates
  the binding and requires a new selection.
- The camera is selectable in the World during the session. Keep its live
  transform in a presentation override. Connecting, moving and disconnecting
  leave authored transforms, undo history, player spawn and simulation aim
  unchanged. Saving a camera or accepting a take is an explicit undoable edit.
- A platform adapter supplies poses. A portable evaluator feeds the existing
  [camera director](camera-systems.md) per logical view. Keep device SDKs,
  codecs, networking and Editor UI outside GameplayCamera. Include a replay
  adapter for tests and installed runtime consumers.
- In the Editor viewport and player [presentation phase](frame-update.md#presentation-and-rendering),
  sample against the monotonic presentation time after World interpolation
  and before view extraction. Use the bounded frame delta for damping. Publish
  one immutable result with the pose, resolved lens, shot aspect, camera ID,
  revision, presentation time and cut marker. All viewers of one shot share
  that result. Each rendered output owns its viewport and temporal history.
- Draw from the selected project's current applied World, including unsaved
  applied edits. Keep the primary viewport independent. Use the same World
  coordinates across render-origin changes. For a [partitioned World](world-partition.md),
  admit the view against the loading budget or report unavailable regions.
  A camera must never move the player to force cells to load.

## From tracking space to World space

At the adapter boundary convert once to right-handed, +Y up, forward −Z,
metres and monotonic capture time. Account for the provider's sensor axes,
display orientation and the optional rigid mount. Rotating the monitor
changes its image layout without rotating the shot.

Let `C(t)` be the physical lens pose in tracking space, after applying the
mount. At calibration save `C(0)` and the desired virtual `CameraToWorld`
pose `A`. Using [column vectors](../decisions/0010-foundation-math-module.md#name-and-compose-coordinate-transforms),
evaluate the relative rigid transform as follows.

```text
D(t) = inverse(C(0)) × C(t)
CameraToWorld(t) = A × rigid(rotation(D(t)), translation(D(t)) × s)
```

Here `s` is World units per metre times the operator's motion multiplier.
At calibration the result is exactly `A`. With one unit per metre and a
10× multiplier, a 0.5 m step to camera right moves five units along the
starting camera's right axis. A quarter turn remains a quarter turn.
Apply scale only to displacement. Rebase at the current evaluated pose
before changing scale or releasing the clutch.

Apply optional axis locks in the calibrated frame, then stabilization, then
an optional [collision constraint](camera-systems.md#physical-collision-and-target-visibility)
before publication. Raw mode bypasses these adjustments. Calibrate and
rebase from the final constrained pose. Reset filter and renderer history
on cuts. A continuous rebase preserves framing. Bind focal length, aperture,
focus distance and exposure to the [physical camera model](camera-systems.md#physical-camera-model).
Keep the virtual lens independent of the tracking sensor. Identify effects
the selected preview cannot draw.

## Session and failure handling

Pair on demand on the local network. Use an authenticated, encrypted
transport and a short-lived pairing challenge with host approval. Ask for
camera permission on the tracker only. Keep physical images and room maps
on that device. Show active participants and allow immediate revocation.
Use separate grants for pose, operator commands and viewing. A viewer
cannot record, move a camera, change the project or invite another device.

Use the bounded decoding and admission rules in [Networking](networking.md).
Negotiate protocol version, roles, supported output formats and size limits
before accepting samples. Send acknowledged control changes in order.
Use a bounded queue for replaceable poses. Include session generation,
camera ID, tracking-origin generation, increasing sequence number, capture
timestamp, tracking quality and rigid pose. Reject expired grants, invalid
lengths, non-finite or invalid transforms and old generations before use.

Estimate clock offset with timestamp exchanges and track uncertainty.
Map samples to the owner's monotonic clock. Interpolate position and
shortest-arc orientation between valid samples when available. Otherwise
hold the newest fresh pose. Never wait for the network on the render thread.
Declare sample age, clock uncertainty, queue and participant limits in one
session policy. Record discarded samples and transitions.

| Event | Visible result and recovery |
| --- | --- |
| Permission denied or tracking unavailable | Keep the existing view. Offer permission settings or another tracker. |
| Tracking lost, origin changed, clock unreliable or sample too old | Freeze the last accepted pose, mark tracking lost and mark a take gap. After valid input returns, offer **Resume here** to rebase. |
| Operator holds clutch | Freeze the pose while continuing to observe tracking. Require valid tracking before release. |
| Stream stalls | Mark the last frame stale. Tracking and recording continue. Resume from a current decodable frame. |
| Tracker revoked or disconnected | Stop accepting input immediately. Pair a replacement and rebase. A departing viewer only releases that subscription. |
| Session ends or World closes | Retire pending work by generation, stop subscriptions, offer to keep a recoverable take and release overrides. |

## Render and deliver the view

### Host rendering

Render the dedicated raster output with the shot's aspect policy. Keep
Editor chrome and gizmos out of the image. Fit the result inside each
display and map touch through that same rectangle. Tag frames with session,
camera, World revision, presentation sequence and source time. Reject stale
frames after switching cameras.

Drop superseded work before encoding when saturated. Isolate viewer queues
and request a fresh decodable frame after loss. A slow display cannot stall
the director's view or the Editor. An encoder fed from GPU surfaces must
retain each one until GPU and encoder completion. VC2 encodes the monitor's
CPU image instead. See [how the picture reaches the iPad](#how-the-picture-reaches-the-ipad)
for the transport and codec choice and what would change it.

### Device rendering

VC4 uses the [Play on Device snapshot](playable-world-workflow.md#what-travels-with-the-demo).
Show its pinned revision. The iPad can relaunch without a host and draw new
views from tracked movement. Publishing a new package is explicit. Check
the requested graph, mode, dependencies and target capabilities before
replacing the last usable package. Offer host rendering when available if
a graph cannot run locally. Require the operator to choose the switch.

VC7 adds a connected mode. The host publishes a revision manifest and
changed cooked dependencies. Stage and validate the complete candidate
before swapping at a frame boundary. Associate live object transforms,
lighting and evaluated camera samples with their revision and presentation
time. Begin with rigid transforms and a light edit in a small resident
World. Declare unsupported edits and request a new snapshot for them.
On a missing update, show the last complete revision as stale and request
resynchronization. Never combine frames, bindings or assets from different
revisions. Compare framing at matched times across rendering modes. Shader
capabilities and display transforms can differ.

## Record a take

Tap the evaluated output before encoding, including the accepted lens and
effects settings. Record the camera binding, World revision, aspect, timebase,
initial pose and subsequent samples against session time. A take describes
camera motion. Reproducing a moving subject also requires its animation or
World state at the same times.

Use bounded capture storage. Report exhaustion and keep the valid prefix
available for review. Mark holds, gaps and cuts explicitly. At stop, convert
times once to [Sequencer ticks](sequencer-cinematics.md#runtime-sampling).
Resolve coincident keys deterministically, preserving cuts, and reject any
unrepresentable boundary before changing the document. Use step keys at
discontinuities and the existing [physical lens channels](sequencer-cinematics.md#physical-lens-tracks)
for supported values. Show unsupported settings before commit. Validate a
candidate by sampling it against the take. Preserve the draft on failure.

Save, reopen and edit the resulting tracks without the tracker. Compare
selected frames through the [raster capture runner](sequencer-cinematics.md#run-a-sequence-capture).
Converged graph capture is tracked separately in
[#1190](https://github.com/The-Ludus-Project/Ludus/issues/1190).

## Delivery roadmap

Each issue owns its acceptance checklist. The prerequisites below are direct
GitHub **Blocked by** relationships. After VC1, streaming, local rendering
and camera controls can proceed independently.

| Phase | Deliverable | Requires | First proof |
| --- | --- | --- | --- |
| [VC0](https://github.com/The-Ludus-Project/Ludus/issues/4561) | Portable pose evaluation and World binding | [Design #4548](https://github.com/The-Ludus-Project/Ludus/issues/4548) | Replay the same calibrated move through a separate view at two frame rates. |
| [VC1](https://github.com/The-Ludus-Project/Ludus/issues/4562) | iPad tracking into the Mac Editor | VC0 | Move around a marker in the open World and recover after occlusion. |
| [VC2](https://github.com/The-Ludus-Project/Ludus/issues/4563) | Host-rendered viewfinder | VC1 | Frame an unsaved edit on the tracking iPad and measure motion to display. |
| [VC3](https://github.com/The-Ludus-Project/Ludus/issues/4564) | Independent monitors | VC2 | Revoke one viewer while the other continues watching the shot. |
| [VC4](https://github.com/The-Ludus-Project/Ludus/issues/4565) | Local iPad Metal rendering | VC1 and [iPad player #3612](https://github.com/The-Ludus-Project/Ludus/issues/3612) | Cold-launch offline, step sideways and reveal previously hidden geometry. |
| [VC5](https://github.com/The-Ludus-Project/Ludus/issues/4566) | Lens, navigation and stabilization | VC1 | Film a long move in a short room, clutching and pulling focus. |
| [VC6](https://github.com/The-Ludus-Project/Ludus/issues/4567) | Editable Sequencer takes | VC5 | Reopen a take and reproduce the shot without the tracker or stream. |
| [VC7](https://github.com/The-Ludus-Project/Ludus/issues/4568) | Multiple cameras, live revisions and Android tracking | VC3 and VC4 | Watch two independent shots, publish a light edit and isolate one failed tracker. |

VC4 can use the command-line package workflow independently of the
[Editor deployment action](https://github.com/The-Ludus-Project/Ludus/issues/3613).
VC7 uses Android as a pose source. Running the local renderer there depends
on [Android deployment](https://github.com/The-Ludus-Project/Ludus/issues/3615)
and is outside that proof.

### Evidence for each phase

Use a redistributable World with a marked floor, an occluder, a moving subject
and a light. Start away from the project's Starting World. Keep a timestamped
trace with a measured translation, a turn, loss and recovery. Run from
documented clean setup. Declare tolerances and budgets before the run.

- Compare position, angular error, projected landmarks and lens settings at
  matched timestamps. Measure drift on returning to the mark. Test an
  origin change and a delayed sample from the old session.
- For interactive trials record the hardware, OS, revision, graph, display
  rate, resolution and network. Report median and 95th percentile motion to
  visible response, frame drops, clock uncertainty and peak queue use.
  Measure physical motion and display together with an external high-speed
  recording. Record sample age separately to locate delays.
- Attach [captioned visual evidence](../wiki/contribute/index.md#show-visual-results)
  for the tested revision. Include the frustum and corresponding shot.
  Record physical backend and capability results and link remaining gaps
  in the [GPU coverage ledger](../development/gpu-coverage-ledger.md).

## Design references

Thanks to Epic Games for the operator workflow in
[Controlling a Virtual Camera Actor using Live Link](https://dev.epicgames.com/documentation/en-us/unreal-engine/controlling-a-virtual-camera-actor-using-live-link-in-unreal-engine).
Ludus separates device roles and supports a pinned local World.
Thanks to Apple for [ARWorldTrackingConfiguration](https://developer.apple.com/documentation/arkit/arworldtrackingconfiguration)
and Google for [Fundamental concepts, Motion tracking](https://developers.google.com/ar/develop/fundamentals).
The adapters use the tracked pose while Ludus owns calibration and projection.
Thanks to Apple for [Explore low-latency video encoding with VideoToolbox](https://developer.apple.com/videos/play/wwdc2021/10158/)
(WWDC21, session 10158). The Mac encoder adopts its low-latency rate control
and falls back to ordinary real-time encoding where that is unavailable.
