# ADR 0028: Hosted World presentation with bounded render snapshots

## Status

Proposed for [#1785](https://github.com/The-Ludus-Project/Ludus/issues/1785).
The first supported path is the native macOS Metal supervised Play viewport
using Engine Raster. [#2791](https://github.com/The-Ludus-Project/Ludus/issues/2791)
tracks runtime implementation and qualification.

### Implementation status

The runtime lands in stages. Each row names what the engine does today.

| Part of this decision | State |
| --- | --- |
| [Explicit device and surface](#explicit-device-and-surface) for the clear-only compatibility path, with startup rollback, skipped acquisition and the headless profile | Implemented in `FramePresenter` ([frame_presenter.cpp](../../modules/runtime/game_host/src/frame_presenter.cpp)) and checked by `ludus_game_host_session_tests` (`[presenter]`). The device cases need a physical graphics device and skip without one. |
| RenderFrame writer and snapshot slots | Implemented. GameApi 1.2 adds `Capability::WorldFrame` and `ExtractRenderFrame` ([render_frame.h](../../modules/runtime/game_api/include/ludus/runtime/game_api/render_frame.h)). GameHost's checked writer and three-slot pool ([render_frame_pool.cpp](../../modules/runtime/game_host/src/render_frame_pool.cpp)) enforce the profile limits, defer at capacity and match every notification to a slot incarnation. The `[render-frame]` cases of `ludus_game_host_session_tests` replay the reload and capacity traces at the pool boundary. The loader and the Play tooling accept ABI 1.2 modules. GameHost runs extraction for a WorldFrame module with prepared content; other sessions keep the clear-only path. |
| Renderer admission, resource leases and Engine Raster drawing | Implemented for macOS Metal Engine Raster. `PreparedWorldCatalog` ([prepared_world.cpp](../../modules/runtime/game_host/src/prepared_world.cpp)) decodes the `--prepared-world` snapshot and keeps a retiring generation while it is leased. `FrameAdmission` ([frame_admission.cpp](../../modules/runtime/game_host/src/frame_admission.cpp)) validates each sealed snapshot, resolves its logical keys, rejects with the reason, key and kind, and leases the content generation. `WorldRaster` draws admitted snapshots on FramePresenter's device without waiting. The built-in Qt-free provider ([world_provider.cpp](../../apps/world_provider/world_provider.cpp)) extracts the prepared World. `ludus_game_host_world_tests` checks these parts, a headless session and drawn pixels. A window GameHost shows itself acknowledges presentation at its own submission; resource preparation is synchronous, so admission does not yet return Pending. Other backends report RenderingUnavailable for a windowed World session. |
| Hosted frame identity, consumer return and presentation acknowledgement | Implemented. Hosted protocol version 8 (9 on Windows) added Presented, which the Editor viewport sends from Qt's `afterFrameEnd` for the frame that replaced the shown one, before its Release. The hosted window keeps opt-in frame notices (announced, discarded, presented, released), and the RHI producers report completed frames they did not announce. `HostedFrameTracker` ([hosted_frame_tracker.cpp](../../modules/runtime/game_host/src/hosted_frame_tracker.cpp)) maps them to each submitted World frame. `WorldPresentation` keeps up to three submissions and applies producer completion, acknowledgement and consumer return to the pool, so a superseded frame returns as a terminal discard and Stop waits for the viewport's returns. A lost channel returns announced frames and discards the rest once the producer is idle. Checked by the `[hosted]` cases of `ludus_game_host_session_tests` and the frame-notice cases of `ludus_platform_hosted_tests`. |
| Supervised Play reload and capacity traces | Implemented and checked on macOS Metal by `ludus_game_host_world_trace_tests` ([world_trace_tests.mm](../../modules/runtime/game_host/tests/world_trace_tests.mm)). The test plays the Editor: it runs a hosted endpoint and consumer on its own Metal device, launches `ludus_game_host_app` over the control channel with the fixture World and reloads it through the supervisor protocol. A reloadable fixture module ([world_trace_fixture.cpp](../../modules/runtime/game_host/tests/world_trace_fixture.cpp)) marks generation A with a white light and B with a blue one, so the composed centre pixel names the generation. One B variant exceeds the writer's draw limit on its first extraction and another names a material the prepared World lacks; both retry correctly on the next. The reload traces check the active, accepted and presented identities, pixels and slot occupancy through the rejection, the corrected retry, B's first composed frame, A1's late return and a duplicate release after A1's image is reused. The capacity trace withholds a handoff until all three slots are occupied and extraction defers, then recovers when it is released. An ordinary completion control presents and returns eight frames without deferral, and Stop during a held handoff ends promptly. The `Status` reply of a session that presents a World carries a one-record `world` array: slot, lease-set and payload occupancy, peak slots, deferral count and last reason, the attempt, acceptance, rejection, submission, completion, presentation and return counters, the last accepted snapshot, the last presented snapshot and frame, and the last rejection (`draws` and the other writer limits, or the admission reason such as `missing resource`, with its generation, sequence, requested and allowed counts and resource key). Hosted protocol version 9 (10 on Windows) adds the frame sequence to Release, and the window ignores a release that names an earlier use of its image. |
| World Demo build boundary and closure check | Implemented. The World-demo import, preview conversion, validation and Scatter tab live in the optional `ludus_editor_world_demo` library ([world_demo_editor.cpp](../../apps/world_demo/editor/world_demo_editor.cpp)), which the Editor reaches through the `WorldDemoSupport` registration ([world_demo_support.h](../../apps/editor/src/internal/world_demo_support.h)) and links only with `LUDUS_EDITOR_WORLD_DEMO=ON`. [check_world_demo_closure.py](../../tools/check_world_demo_closure.py) reads the File API codemodel, the compile database, Ninja inputs and depfiles of a configured tree and names each forbidden target, source, include or header with the root chain that reaches it; the Linux Editor pull-request job runs it. Evidence on macOS Metal with the option OFF (debug, warnings as errors): nine roots (`ludus_editor`, `ludus_editor_application`, `ludus_editor_tests`, `ludus_game_host_app`, `ludus_runtime_game_host`, `ludus_world_provider`, `ludus_graphics_renderer`, `ludus_game_host_world_tests`, `ludus_first_person_player`) reach 186 targets, 1159 translation units, 16917 Ninja inputs and depfiles for all 1159 objects, with no World Demo input. In that build the Editor refuses a World-demo World (`[world-demo-boundary]`), plays the authored first-Play fixture World through supervised Play (`[first-play-fixture]` on Cocoa), and `ludus_game_host_world_tests` draws the built-in provider's prepared World. The negative control ([control.cmake](../../tests/build_contract/world_demo_closure_control/control.cmake)) injects a GameHost link to `ludus_world_demo_model` and a Renderer translation unit including a sample-private header; the check fails naming the chain `ludus_game_host_app` → `ludus_world_demo_model` and the depfile input `apps/world_demo/internal/random_domains.h`. With the option ON, the sample's own tests and the Editor's World-demo conversion and Scatter cases pass as the positive control. |

## Context

The GameHost ABI returns a clear colour and four reserved scalars.
`FramePresenter` validates those values and clears a global RHI session. The
World Demo uses the engine Renderer on an explicit device. The Editor still
links the demo model and render-item libraries through its World Demo adapter.
The built-in first-person Starting World route now also has a dedicated player
that consumes a cooked `.luplay` file. GameHost Live Play, built-in Starting World
Play, and the World Demo exercise different paths today.

See the [engine loop assessment](../architecture/engine-loop.md#3-the-engine-game-path-cannot-draw-a-world),
[GameHost reload ADR](0012-game-host-and-live-reload.md), and
[built-in Play workflow](../architecture/playable-world-workflow.md#set-up-play-for-a-project).

## Decision

### Snapshot interface and ownership

Use the [frame loop's RenderFrame](../architecture/frame-update.md#presentation-and-rendering)
as the value snapshot of a completed World for one presentation opportunity.
GameHost negotiates an optional, size- and version-checked extraction entry
point in GameApi. Keep the existing clear-only ABI as a compatibility path.
Freeze the layout and reserved fields of `RenderParams`. An explicitly
requested World profile reports an unsupported ABI or renderer before Play
starts.

The first contract carries one camera, mesh draw records (including copied
interpolated transforms and stable object IDs), authored light values and
logical references to prepared resources for Engine Raster. It can refer to
a prepared scene and material versions from the cooked World. It carries
zero asset blobs, GPU handles, component pointers, or module callbacks.
Keep the ABI records fixed-width and trivially copyable. GameHost calls
extraction synchronously on its loop thread after the last successful update
for that opportunity. Paused extraction can describe the current completed
tick. Tick and input cadence remain under the
[frame loop contract](../architecture/frame-update.md#time-and-frame-ownership).

GameHost lends an opaque writer token valid only during that call. Append
functions are host-owned and check the token by value before accessing the slot.
The module can read its World, component arrays and prepared resource keys
during extraction.
Each append copies the record before returning. A checked writer reserves one
host slot before extraction, validates the call and remaining capacity before
copying, and latches its first error. It closes the writer on return even when
extraction fails. The host discards partial output on any failure. An unavailable
slot leaves the module with its own World only. A later opportunity extracts
current state again.

| Boundary and enforcing owner | Producer obligation and guarantee after handoff |
| --- | --- |
| GameHost extraction writer | The active module supplies initialized value records from a completed World during the live call. GameHost checks the active generation, call identity, version, counts, checked byte offsets, and profile capacity. Stale writer calls fail before access. GameHost owns every copied byte. |
| Renderer frame admission | GameHost offers one sealed slot and its prepared content catalog identity. Renderer validates the whole snapshot, including finite and representable values, supported records and resource readiness. It resolves logical keys to exact resource versions and acquires all required leases transactionally. A failed or pending admission releases temporary leases and returns the slot to GameHost. Ready gives GameHost an immutable drawable and an explicit lease set. |
| FramePresenter and RHI submission | FramePresenter consumes the Ready drawable through Engine Raster when its surface can acquire. It tracks the slot and the accepted draw identity against the exact device submission and hosted image. RHI owns the GPU uses it accepts in its submission ledger and reports when they retire. A skipped acquire leaves the Ready slot eligible for a later attempt. Failed submission releases only uses that were never submitted and preserves the last visible image. |
| Editor hosted consumer | The Editor checks the Play session, surface generation, and increasing session-wide frame sequence before displaying an imported image. It acknowledges presentation when its viewport compositor submits a frame sampling that image. The consumer returns the image after its final sampling use finishes, including when a newer image replaces it. A discarded image follows the release path without a presentation acknowledgement. |
| FramePresenter slot reclamation | FramePresenter uses the exact slot incarnation, producer completion and hosted consumer return to reclaim the slot and release its frame leases. A slot stays occupied while Ready, while any of its consumers still own it, or while its image is retained for display. A mismatched, duplicate or late notification cannot reclaim a new occupant. |
| GameHost reload transaction | GameHost revokes old extraction access at module commit and governs unloading under ADR 0012's module callback and work drain. Accepted snapshots and all renderer/RHI completion work use host- or engine-owned data and code, so A's GPU work adds no dependency on A's loaded image. |

Size the initial profile for three reusable CPU snapshot slots, including
the slot for the retained displayed image and every slot awaiting completion.
Each slot admits one camera, up to 8,192 draws, up to 1,024 lights, up to
4,096 distinct logical resource references and up to 4 MiB of snapshot
payload including record and reference tables. Enforce all limits and any
lower limit of the selected renderer profile. GameHost owns these profile
limits, exposes the effective limits to extraction, and reserves the three
slots at presenter startup. One Ready snapshot may wait for submission.
Submit it in admission order when the previous submission has a presentation
acknowledgement or a terminal discard and the surface can acquire. This
gives the first path one submitted image awaiting a viewport decision while
older consumer returns can still be outstanding. Carry the viewport decision
on the bounded hosted channel with the frame identity. Hold a pending decision
for retry if the channel is full and enter session teardown if it disconnects.
If the Ready position is
occupied, defer extraction until the presenter can submit or discard it.
Resource payloads belong to the existing content and renderer
budgets. The three slots also bound retained per-frame lease sets. Use the
existing [hosted surface image ring](../architecture/editor-gui-systems.md#the-hosted-surface-and-frame-ownership)
and its separate image leases. While resizing, allow one retiring surface
generation alongside the current one and coalesce further extent changes
until the retirement completes.

An oversized or invalid candidate is rejected atomically. Known resources
still preparing return Pending. Missing, stale or unsupported resources
reject with the logical key and reason. At capacity return Deferred before
invoking extraction. Keep the last drawable and present its retained image
when possible. A permanent frame error after admission records the affected
snapshot and leaves the prior image visible. The next valid opportunity can
replace it. Device/surface loss uses the explicit session failure path.

### Reload, acceptance and presentation

Track three independent identities throughout a Play session.

- **Active module generation** advances at GameHost's reload commit, after
  checkpoint restoration and candidate activation. A rejected reload
  transaction leaves A active. A snapshot rejection after that commit leaves B
  active. Discard A's unsubmitted Ready slot on commit. Previously submitted
  A frames may finish their handoff while B prepares.
- **Last accepted drawable** is the session, module generation, content
  generation and increasing snapshot sequence of the last successful Renderer
  admission. GameHost publishes it only after all bytes and leases are owned.
  A subsequent skip, rejection or retirement leaves the identity intact.
- **Last presented frame** maps the Play session, hosted surface generation
  and increasing frame sequence to its snapshot. The Editor is authoritative
  for this identity. Only a successful compositor submission of an eligible
  image advances it. A receive, GPU completion, control-channel status,
  or lease return alone cannot advance it. Presentation here means
  compositor submission, with physical display scan-out outside this contract.

The Editor reports the active generation and the generation of the image it
shows. When it retains an older image, the Play notice can say
“Generation B active. Showing generation A” and give the pending or rejection
reason. Include the requested and allowed count or bytes for overflow, or the
resource key and available source link for a resource rejection. Give a repair
such as reducing the draw count for this profile or preparing the named asset
and retrying. A terminal first-frame failure in a fresh session restores Edit.
A successful retry clears the candidate failure
when admitted. The older-image notice clears when the newer image is presented.

#### Reload acceptance trace

A resource that is still preparing can lead to Pending followed by an explicit
failure when preparation reports that the asset is unavailable. An over-limit
retry exercises the writer rejection independently of resource preparation.

Each row describes the state immediately after the named event. A0 was presented
before this trace. A1 is the next accepted drawable from A. The Editor can
already have A1's image queued when staging starts. A late A
notification can be the actual delayed Editor release or its delayed delivery
to the host. This trace requires no GPU queue to finish B's draw ahead of A's.

| Event | Active module | Last accepted drawable | Last actually presented frame | Ownership and supervised Play observation |
| --- | --- | --- | --- | --- |
| A1 submitted, then reload stages B | A | A1 | A0 | Host and RHI retain A1. Editor still samples A0. |
| A1's image is used in a compositor submission during staging | A | A1 | A1 | After A0's final use and matching return its slot can be reclaimed. A1 remains displayed. |
| Reload commits B and B's first drawable is pending | B | A1 | A1 | No B slot is published. The Editor reports B active, showing A. A's module can unload when its existing module drain completes. |
| B offers an oversized snapshot or names an unavailable required resource | B | A1 | A1 | Writer or Renderer rejects and relinquishes the candidate slot and temporary leases. Editor reports the reason and retains the A image. |
| A corrected B snapshot is accepted and submitted | B | B2 | A1 | Host owns B2 bytes and Renderer leases. Submission alone leaves A1 visible. |
| The viewport compositor submits B2 | B | B2 | B2 | A1 stops being displayed. Its slot stays occupied while the Editor's old read or release remains outstanding. |
| The late matching consumer completion for A1 reaches FramePresenter | B | B2 | B2 | A1's producer already completed. This return retires A1's slot and leases only. The Editor keeps B2 and publishes no new frame. |

Extend the [native supervised Play regression](../development/project-live-reload-evidence.md)
with generations A and B, distinct rendered markers and copied trace records.
Run once with an over-bound B candidate and once with an unresolved B resource.
Record reload commit and A's module drain/unload, attempted and accepted
snapshot IDs, producer tokens, viewport presentation acknowledgements,
and consumer releases keyed to slot incarnations. Observe A's pixels through
B's pending and rejected attempts, then B's pixels after the corrected
snapshot. Hold the A1 consumer return past that compositor submission and
verify that it only drops A1's leases, without changing the accepted snapshot,
image ID or pixels. Inject a duplicate release after the slot has been reused.

### Capacity and pacing acceptance

Use the same supervised path after F0 is visible and the producer has
completed its work. Hold F1's presentation handoff through a controlled test
gate while its renderer-owned submission remains outstanding to FramePresenter.
Withhold the actual handoff to the viewport so it continues displaying F0.
The table accounts for every occupied CPU slot and its lease set.

| Handoff | Producer obligation | GameHost, Renderer or presenter guarantee | Occupancy and returned capacity |
| --- | --- | --- | --- |
| F1 offered and submitted | Supply a complete in-bounds snapshot and resolvable resource keys. | Copy and validate before accepting. Retain every consumed lease until its work can retire. | F0 displayed, F1 in flight. Two slots. |
| F2 offered while F1's handoff is held | Supply another complete in-bounds snapshot. | Accept into the remaining slot. Keep F2 Ready while the test gate prevents progress and retain its resource leases. | F0 displayed, F1 in flight, F2 Ready. Three slots. |
| F3 offered | Request the next extraction opportunity. | Return Deferred before extraction. Store no candidate bytes or leases. Keep F0 visible. Editor can report “Waiting for the viewport to release a frame” with 3 of 3 slots occupied. | No change. |
| Release F1's handoff | Poll the completion path and release the gate. | Publish F1 only after compositor submission. F0 relinquishes its displayed hold at replacement. | F0's matching consumer return, after final sampling and producer completion, frees one slot. F1 remains displayed. |
| Resume with F2 and a fresh extraction | Poll and submit F2, then extract the newest completed World on an eligible opportunity. | Use only a free slot for the fresh snapshot. Replace F1 only when a newer image is composed. | F2 can appear. F1's matching return can free its slot after replacement. |

The fixture controls producer completion delivery and consumer-return delivery
independently. Hold F0's return briefly after F1 appears and check its slot is
still occupied. Check peak occupied slots, bytes and resource-lease sets,
explicit deferral, unchanged F0 pixels while stalled, and recovered F2 or
newer pixels after release. Poison or track freed slots and verify that
still-owned storage is never reused. Run the same inputs with ordinary
completion as a control. Also request Stop during the stall.

A full slot pool, skipped surface or pending preparation uses a non-presenting
iteration under the [native frame pacer](../architecture/frame-update.md#time-and-frame-ownership).
Poll the platform, supervisor and completions each iteration. Neither
extraction nor rendering blocks the loop waiting for a slot. Simulation keeps
its own clock, catch-up policy and pause/step semantics. On Stop, close admission,
discard unsubmitted work, and let the Editor end its reads while FramePresenter
drains completion and release notifications. The existing supervised shutdown
deadline still applies. On loss or timeout, revoke the session and let the
device and hosted consumer teardown paths retain native objects until their
owners can safely release them. A timeout alone gives no permission to reuse
storage or destroy an image the Editor could still be sampling.

### Explicit device and surface

FramePresenter owns the Platform window, an explicit `DeviceHandle` and its
borrowed primary `SurfaceHandle`. Use `CreateDevice` with the hosted window,
poll startup via `GetDeviceInfo`, and start Renderer only when the device is
Ready. Use `SetFrameTarget(device, surface, …)` and the Renderer's
device/surface recording path for acquire and submit. A skipped acquisition
opens no frame. The compatibility clear path on this presenter can use the
same explicit `BeginFrame` and `EndFrame` lifecycle. The headless profile
acquires neither a window nor graphics resources.

On partial startup failure, preserve the first error and unwind the attempted
resources in reverse dependency order. When stopping, drain the frame side
as described above, destroy Renderer state, destroy the explicit device
(which retires its primary surface), then release the window. Keep this owner
through module reloads. The device and surface handles scope every submission
and completion. The presenter assigns non-wrapping sequences per session and
matches acknowledgements to the submitted snapshot and surface generation.
See [RHI resource and command contracts](../architecture/rhi-gdi.md#resource-and-command-contracts)
and the [lifecycle adoption decision](https://github.com/The-Ludus-Project/Ludus/issues/1791).

### World Demo and the build boundary

Keep World Demo as a standalone reference for its own level format, simulation
and examples. The supervised path uses a Qt-free built-in World provider
implementing GameApi. Take its cooked input and first-person policy from the
first-person player route. The Editor and project preparation still own the
selected authoring revision and prepare the existing `.luplay` content. The
provider consumes that content and produces snapshots. GameHost and Renderer
own graphics and do not link the provider's implementation. The existing
`ludus_first_person_player` executable can remain the separate-window baseline
while the hosted route qualifies.

Move the demo-format import, preview conversion, World validation and Scatter
tab out of Editor targets into the sample's own editor library under
`apps/world_demo/editor`. The Editor names none of the library's headers. It
reaches the library through the `WorldDemoSupport` registration, and only when
configured with `LUDUS_EDITOR_WORLD_DEMO=ON`. That development default keeps the
sample's authoring journeys. A configuration with the option OFF is the
production and supervised build. It uses the normal World formats and refuses a
World-demo World, naming the option that adds the sample. Retain demo
execution and demo-format compatibility checks under the sample. An optional
library replaces the earlier plan of standalone World Demo conversion tooling:
the sample keeps its editing features where it is wanted, at the cost of one
registration seam. See the
[prepared World contract](../architecture/playable-world-workflow.md#prepare-a-first-person-world-snapshot).

| Target boundary in the supervised build | Expected dependencies |
| --- | --- |
| `ludus_editor`, including `ludus_editor_application` | Project/World preparation, supervisor, and hosted viewport consumer. It launches `ludus_game_host_app` and supplies the built-in provider artifact and cooked World. `ludus_editor_application` never links the sample. With `LUDUS_EDITOR_WORLD_DEMO=OFF`, the app and its Play acceptance targets also exclude demo codec, demo adapter and demo render-item inputs. |
| `ludus_game_host_app` and `ludus_runtime_game_host` (`Ludus::GameHost`) | Host links GameApi and uses the engine Renderer, RHI and Platform for windowed presentation. It loads the Qt-free provider through the negotiated GameApi at runtime. |
| Built-in World provider | GameApi, playable snapshot decoding and engine gameplay/content modules. It emits the versioned values and logical resource keys. GameHost links no provider objects. |
| `ludus_graphics_renderer` (`Ludus::GraphicsRenderer`) | Engine rendering and resource facilities. It draws the Engine Raster input independently of GameHost, Qt, the provider and the sample. |
| `ludus_world_demo`, its optional editor library `ludus_editor_world_demo` and its tests | The sample owns its model, level codec, render items and Editor conversion. This is the legacy positive control. |

Qualify one authored World with an identifiable mesh, material, camera and
authored lighting through the new supervised Play route. Run the build with
the World Demo subtree unavailable to the selected targets at configure,
compile and launch time. Check the transitive closure of the configured CMake
targets, including build order and link edges, with the File API codemodel
for the qualified configuration and generated Ninja edges for custom work.
Inspect executed compilation inputs and dependencies (compile database and Ninja depfiles), including generated
inputs. Forbid demo targets, implementation sources and private headers even
if they enter transitively. Inject a test-only link edge to the demo model or
a direct sample-private include in a control build with the sample available.
Require the check to identify the offending target or translation unit and
input. Run the demo and its conversion fixture separately as a positive
control. Record the configuration, roots, resolved edges and files inspected.
This evidence covers those edges and inputs plus the tested launch.

## Consequences and alternatives

A bounded copy and separate acceptance check cost memory and work on the host
loop. They give the module a short, enforceable borrowing period and let
resource retirement outlive a reload. Growing the clear ABI into a draw
interface leaves no reusable ownership rule for variable-sized Worlds.
Passing live World storage straight to Renderer ties draw work to module
lifetime. Making the sample the built-in module would put sample rules and its
codec on the normal Play path. This decision uses the reusable first-person
content path and keeps the sample usable independently.

## References

- Thanks to George Fairbanks, *Steering Software Qualities*, IEEE Software
  42(4), pp. 93–97, Figs. 5–6, and *Architectural Hoisting*, IEEE Software
  31(4). The host writer and admission boundary enforce ownership for every
  producer. [Steering Software Qualities](https://www.georgefairbanks.com/ieee-software-v42-n4-jul-aug-2025-steering-software-qualities) · [Architectural Hoisting](https://www.georgefairbanks.com/architectural-hoisting-ieee-software-2014)
- Thanks to Guilherme H. Travassos, Forrest Shull, Michael Fredericks and
  Victor R. Basili, *Detecting Defects in Object Oriented Designs*, OOPSLA
  1999, §3 and Table 2. The reload trace compares the event sequence against
  the three state transitions and each owner's rules. [Paper](https://www.cs.umd.edu/users/basili/publications/proceedings/P86.pdf)
- Thanks to Jérôme Hugues and Sam Procter, *Contracts in System Development:
  From Multi-Concern Analysis to Assurance with AADL*, IEEE Software 39(4),
  pp. 34–38, and Albert Benveniste, Benoît Caillaud and Roberto Passerone,
  *A Generic Model of Contracts for Embedded Systems*, 2007. The capacity
  trace states the obligations and guarantees at each handoff. [Author manuscript](https://samprocter.com/wp-content/uploads/2022/05/ieeesoftware22-contracts.pdf) · [Model](https://arxiv.org/abs/0706.1456)
- Thanks to João Brunet, Gail C. Murphy, Dalton Serey and Jorge Figueiredo,
  *Five Years of Software Architecture Checking: A Case Study of Eclipse*,
  IEEE Software 32(5), and Gail C. Murphy, David Notkin and Kevin Sullivan,
  *Software Reflexion Models: Bridging the Gap between Source and
  High-Level Models*, FSE 1995. Compare just the observed CMake and
  compilation relationships with the intended boundary. [Eclipse study](https://doi.org/10.1109/MS.2014.106) · [Reflexion models](https://www.cs.ubc.ca/~murphy/papers/rm/reflexion_model_fse95.pdf)
