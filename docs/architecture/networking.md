# Networking architecture

Status: N0 and N1 provide the portable protocol core. N2 adds a build-tree session
and an opt-in native transport qualification. N3 adds portable replication and
headless multi-client qualification. N4 adds bounded latency compensation to the
installed replication target. N5 adds an opt-in browser interoperability fixture,
a Session inspector, and separate headless workload gates.
The native [headless link session](#run-the-headless-link-session) drives
two in-process peers with GameplayWorld’s fixed-tick driver. It drains both
links at BeginTick and sends after EndTick, using microseconds derived from
the absolute tick number. See the [simulation phases](frame-update.md#simulation-phase-contract).

## Goals and initial design

The initial design, before the reference review, was an authoritative server,
fixed simulation ticks, explicit application schemas, a small backend interface,
per-peer limits, and bounded client prediction. It separates simulation from IO
and keeps transport implementations out of the installed gameplay API. The
[reference review](networking-reference-review.md) records the subsequent changes:
checked bit packing, deterministic adverse-link testing, shared protocol decoding,
explicit synchronization metadata, and stricter admission/authentication boundaries.

Optimize for understandable ownership and bounded worst-case work first. Support
headless servers, native clients, and browser clients without dragging Platform,
windowing, rendering, an account service, or a particular transport into the core.
No singleton, hidden worker thread, automatic RPC reflection, or arbitrary entity
memory serialization. A debugger should be able to step through one peer's whole
receive-to-simulation-to-send path.

Initial workload to validate: 16 peers, 60 Hz simulation/input, 20 Hz snapshots,
1,000 relevant network objects. Games can select different frequencies.
The [N5 workload gates](#run-the-workload-gates) also run with 128 peers and
report their measured scope. MMO sharding and migrating
server authority are separate systems, not hidden requirements of the first API.

## Modules and dependency direction

```mermaid
flowchart TD
    Game[Game replication schemas and rules] --> Replication[NetworkReplication]
    Game --> Session[NetworkSession]
    Replication --> Session
    Replication --> World[GameplayWorld and FoundationMath]
    Session --> Core[NetworkCore]
    Session --> Backend[Private transport adapter]
    Backend --> GNS[GameNetworkingSockets candidate]
    Backend --> WT[WebTransport qualification gateway]
    Core --> Base[FoundationBase]
```

`Ludus::NetworkCore`, under `modules/network/core`, is implemented and links
only FoundationBase. It reuses FoundationBase byte-order codecs and contains non-templated checked wire streams, an explicit
message envelope, serial arithmetic, an outbound queue, and a link simulator.
Both native and Emscripten configure it; it makes no socket or browser API calls.

`Ludus::NetworkSession` uses FoundationTime timestamps supplied by its owner.
It owns connection generations, compatibility and admission, bounded ingress,
and negotiation and send-stall deadlines. The native adapter owns connection
liveness and lifetime. Neither target depends on game objects. The N2 session
and backend stay in the build tree while their API is qualified.

`Ludus::NetworkReplication` maps registered game schemas and network object IDs
to application messages, using NetworkCore, FoundationContainers and FoundationHash. The
installed target is transport independent. Game code gathers accepted state and
reads replicas at tick boundaries. Session callbacks update replication storage
on the owner's thread. FoundationBase, Input, Platform and GameplayWorld do not
acquire reverse dependencies on networking.

## Transport decision and alternatives

Prefer an established secure, congestion-controlled message transport over
maintaining a second UDP reliability, crypto, NAT, or pacing implementation.
[Valve's GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets)
is the native candidate: it exposes reliable/unreliable messages and supports
message lanes. Steam relay and account integrations require their own product setup. The
opt-in N2 profile exercises authenticated client/server operation over direct
UDP. [Native transport qualification](#native-transport-qualification) records
the dependency, authentication boundary and test commands.

[WebTransport](https://www.w3.org/TR/webtransport/) is the transport exercised by the
[N5 browser qualification](#n5-browser-interoperability-and-qualification).
Its datagrams and streams require a compatible server endpoint and browser
capability check. A native GNS server cannot directly accept WebTransport clients:
a server adapter or gateway must terminate the browser transport and deliver the
same application schemas. Datagrams may be unavailable on a particular connection;
capability negotiation must fail or select a declared reduced feature profile.
Browser availability is a deployment gate, not assumed from portable core builds.

[RFC 9221](https://www.rfc-editor.org/rfc/rfc9221.html) defines unreliable QUIC
datagrams; it does not make QUIC a turnkey game session or implement application
replication. WebSocket could support a deliberately separate turn-based profile;
TCP head-of-line behavior is unsuitable as an invisible fallback for real-time
snapshots. WebRTC is an alternative when browser peer connectivity is a product
requirement; raw UDP/ENet require additional security and service decisions.

The internal adapter exposes explicit connection and send outcomes.
`Receive` copies into caller-owned buffers and releases native messages
promptly. `Send` copies on acceptance and returns `WouldBlock` when the native
send limit is reached. One session owner drives the adapter. GNS services UDP
on its own worker and dispatches connection events on the polling owner
thread. Callbacks publish no world state.

## Tick ownership and bounded work

For each executed tick:

1. Poll at most the configured message and byte ingress budgets.
2. Check authenticated connection generation, frame, schema, sender authority,
   tick range, rate budget and application payload before committing sequence
   windows or changing simulation state.
3. Consume commands for the tick; simulate the authoritative world once.
4. Gather changed quantized replication state; filter and prioritize per peer.
5. Encode bounded batches and pump outbound messages under an explicit byte budget.

Rendering interpolates separately and never advances authoritative tick counters.
The session has one mutating thread. Ownership, clocks and all externally induced
state transitions are parameters rather than globals. IO threading can be added
only after a measured poll budget problem; an SPSC ingress/egress design must
retain the same limits and deterministic simulation boundary.

Limits include peers, ingress messages/bytes per tick, command age/future horizon,
per-peer send queue, snapshot history, object count, reliable bytes in flight, and
fragment/reassembly bytes. Full queues return explicit backpressure. Reliable
control overload has a bounded deadline and disconnect reason. Drop obsolete
snapshot work instead of growing memory; never silently discard accepted durable
operations. Diagnostic counters identify the exact admission/drop stage.

## Delivery semantics

| Lane | Future delivery policy | Application behavior |
| --- | --- | --- |
| Control | Reliable ordered | Negotiation, spawn/despawn, keyframes, required state and repair with a bounded timeout |
| Input | Unreliable | Tick-tagged commands with a small redundant history; server deduplicates |
| Snapshot | Unreliable sequenced | Newest complete snapshot replaces obsolete unsent work |
| Bulk | Reliable ordered, separate stream/lane | Low-priority join state; explicit quotas and cancellation |

These are session/backend requirements. The core queue and envelope alone provide
no reliability or security. Queue round-robin fairness is per message, not
bandwidth fairness or Internet congestion control. Callers supply remaining byte
budgets and retain dequeued messages until a backend accepts them. Give Input and
Control appropriate transport lane weights and deadlines, and measure the result.
Transport congestion control must include its own overhead; the core budget
counts application bytes only.

Snapshot replacement is safe only for a complete independently decodable update
for this peer, or a delta built from an acknowledged baseline that survives the
replacement. Do not enqueue separate per-entity deltas on the singleton Snapshot
lane and expect them all to survive. Coalescing happens before packetization. A
coherent snapshot larger than the negotiated bound needs an application assembly
contract with a tick, baseline and batch index/count. Replication can also send
independently applicable cosmetic batches. Those batches update disjoint objects
from their retained baselines and do not assemble into one atomic world state.

## N1 wire contract (implemented)

All integer bytes are little endian. No pointers, enum object representations,
ABI layouts, C++ padding or raw floating-point objects go on the wire. The
non-owning bit streams use LSB-first bits and explicit bit widths (0 through 32),
checked value ranges, transactional primitive failures, and checked zero padding.
Aligned byte copies avoid per-bit work for byte payloads. A failed operation
preserves its cursor, out-value and destination bytes. Buffers must outlive their
streams; copy ranges must not overlap. A whole application payload decoder must
stage its state and commit only after all fields validate.

| Offset | Bytes | Field |
| ---: | ---: | --- |
| 0 | 4 | ASCII `LNET` |
| 4 | 1 | Wire version, currently 1 |
| 5 | 1 | Channel, 0 Control / 1 Input / 2 Snapshot / 3 Bulk |
| 6 | 2 | Nonzero message kind, owned by game/schema registry |
| 8 | 8 | Nonzero session epoch |
| 16 | 4 | Sequence, independent per channel/direction |
| 20 | 2 | Payload byte length |
| 22 | 2 | Reserved zero |
| 24 | variable | Payload, at most 1,176 bytes |

The 1,200-byte total is a conservative application bound, **not** a path-MTU
promise: backend framing, crypto, UDP/IP and tunnel overhead are additional.
Session negotiation can lower the bound. The decoder requires exact total length,
rejects unsupported versions/invalid channels/zero IDs/nonzero reserved fields,
and publishes a borrowed payload view only on success. Message kind lookup and
payload semantics belong to the session/schema layer. There is no CRC masquerading
as authentication; the epoch only prevents accidental session mixing after the
session owner verifies it. Never expose the bare core over an Internet socket.

`SequenceWindow` keeps a 64-message history. It distinguishes newest, reordered,
duplicate, too old and exactly-half-range ambiguous serial values, including
32-bit wrap. The live sequence span must be below 2^31. Copy the window, observe
into the copy, validate payload/authorization, then commit. Use separate windows
for every session/channel/direction and reset on authenticated reconnect. This is
an application duplicate filter, not transport ACK generation or anti-replay crypto.

`SendQueue` owns bounded message copies: eight FIFO slots in Control/Input/Bulk
and one logically pending complete Snapshot. At present storage is embedded for
eight slots in all four lanes for a simple uniform implementation. Snapshot
replacement means last enqueued; the session producer must enqueue snapshots in
increasing simulation-tick order (monotonically increasing tick/sequence). There is
no session negotiation or stale-snapshot admission check inside this queue.

<a id="replication-and-latency-hiding-planned"></a>
## Replication and latency hiding

### N3 replication contract

Create a `ReplicationRegistry` with a contiguous range of seven application
kinds and a schema list sorted by type ID. Schemas explicitly specify a stable
type ID, version and up to eight unsigned quantized field widths from 1 to 32
bits. The game converts between simulation values and those fields and advances
the schema version when units, rounding or interpretation change. The registry
copies the descriptors and fingerprints the replication wire version, kind
range and schemas. Pass that fingerprint into Session negotiation, combined
with any other application schemas. The SDK/compiler identity is independent
of the network protocol identity.

The simulation owner updates the authoritative state of objects and peers
before sending a tick to any peer. On authenticated admission, start the peer's
server slot and reset the client replica. Partition and group membership come
from authored server state. Client camera and rendering state have no role in
selection. Gameplay-critical objects go to every active peer on reliable
Control. Cosmetic objects can be always relevant, selected by intersecting
authored memberships, or selected by an inclusive box around the accepted
peer coordinates. Each object/peer pair is checked against the same tick's fresh
positions. Overlapping memberships select the peer once and preserve the view as
long as any membership remains shared.

A server-allocated slot and generation name an object across local ECS changes.
Each relevance entry also has a view identifier, equal to the tick of its
reliable Spawn. A reliable Hide ends that view on relevance exit or despawn.
Slot reuse increments the generation. A retired view or generation cannot be
recreated by state messages. Run one strictly increasing nonzero 32-bit
simulation tick stream for the lifetime of the replication server and reset the
replication server and Sessions before its counter wraps.

Spawn declares the schema. The following Control keyframe gives the complete
current state. The client exposes an object only after it accepts that
keyframe. A state record names the generation, view, schema, baseline tick and
field mask. Before acknowledgement, the server includes all fields but the
receiver still requires the named baseline. After acknowledgement, the mask
contains fields that differ from that baseline. Every delta reconstructs from
the same frozen baseline and can survive an intervening lost or replaced
snapshot, including changes that return a field to its baseline value. Control
updates carry current required state. By default each peer queues one independently
reconstructable cosmetic batch to Snapshot per tick. A sender that handles all
accepted batches can set `ReplicationBudget::SnapshotBatches` above one, within
its existing per-tick message and byte budgets. Use a single batch with Session's
replaceable Snapshot queue. A packet with a malformed record is discarded before
it can change any replica.

A missing or newer unknown baseline prevents dependent state from publishing.
The client queues up to one acknowledgement and one keyframe request per
increasing local tick. A request can retry every three local ticks per
object/view. The server accepts at most one request per peer between server
ticks. The server repairs with a current keyframe on Control and leaves
unrelated peer baselines untouched. Route only authenticated feedback to the
server and never accept object state from clients. States and feedback for a
previous Session epoch are rejected by Session.

Use Session's negotiated application capacity for `ReplicationBudget::PayloadBytes`.
The default server budget is eight messages and 9,600 application bytes per peer
and tick, including LNET envelopes. Provide enough payload space for a full
record. One record with eight 32-bit fields needs 54 payload bytes in a cosmetic
batch. Reliable lifecycle and required state get queue space first. Failed reliable admission leaves the operation pending and later
ticks may gather newer state before it is queued. Per-peer cursors rotate
through budget-limited Control and Snapshot work. Allocate enough budget for
the offered load to leave space for cosmetic batches.

The default instances reserve inline space for 16 peers and 64 live object
slots without allocating. Before use, call `ReplicationServer::ReserveStorage`
and `ReplicationClient::ReserveStorage` to select up to 128 peers and 1,000
slots. Reserve compatible object capacities at both ends of the match. The
server allocates per-peer baseline rows during reservation and the client keeps
its capacity across Session resets. Reservation failure preserves existing
storage. Per-tick replication and wire decoding allocate nothing. There are
still 16 schemas and 64 authored groups. The wire already stores slots in
16 bits. Each receiver rejects a slot outside its configured range as invalid
for that receiver before it applies any part of the message.

Drive the headless fixture from a configured build tree:

```sh
cmake --build <build-directory> --target ludus_network_replication_tests
ctest --test-dir <build-directory> --output-on-failure -R '^ludus_network_replication_tests$'
```

The fixture traces the existing LNET envelopes through two Sessions. It compares
authored rooms with always-relevant delivery, checks proximity and overlapping
group recipients against independent results, and delays old snapshots through
reentry and slot reuse. It also withholds a peer's initial keyframe and first
repair reply, compares request bytes and convergence against a no-loss run,
and verifies the other peer's stream continues. A seeded Snapshot-only loss,
duplication and jitter replay exercises recovery without changing the reliable
Control contract. Run the fixture executable with `--success` to see the byte
counts and local timing observations. The installed SDK consumer checks
overlap, partial exit, reentry and slot reuse through the public codec
and replication APIs.

### N4 prediction, interpolation and rewind

Include `ludus/network/replication/latency.hpp` and link
`Ludus::NetworkReplication`. The game drives these allocation-free instances
on its existing tick owner. Each predictor simulates one explicitly registered
state. Each history tracks one replication slot.

1. Start an `InputPrediction` from an authoritative checkpoint with
   `Reset(tick, state)`. Pass a deterministic game transition that maps a
   previous quantized state and packed input to the state after one tick. Send
   tick-tagged intent through the game's Input schema and use `Predict` on each
   consecutive local simulation tick. Server admission validates the peer,
   input, tick window, deduplication and rate budget before deciding what input
   to apply. Snapshots, damage and other authoritative game outcomes originate
   at the server.
2. Publish the state after the last decided input tick to the owning client.
   A tick is decided even when the server substituted a command for missing
   input. Use an accepted replication sample's tick when it is also the input
   acknowledgement, or carry an explicit acknowledgement in the game's schema
   when it differs. Acknowledgement must progress even during stationary
   gameplay. Call `Reconcile` with the matching state and input tick from the
   authenticated server. It rejects duplicate or older acknowledgements,
   publishes the checkpoint and resimulates up to 32 later inputs. The game
   consumes predicted state separately from replication state and owns any
   presentation smoothing. The transition emits no external effects during
   either prediction or replay. Use authoritative event IDs for gameplay effects.
3. When a needed input has aged out, `Reconcile` reports `HistoryExpired`
   and exposes the checkpoint immediately. The client keeps sending its actual
   inputs and presents subsequent authoritative states. Local prediction resumes
   at the next consecutive tick once authority reaches the last predicted tick.
   Reset on a new session or ownership change and before tick wrap.

For remote objects, feed accepted `ReplicationClient::Read` samples into a
`ReplicationHistory` at the simulation/application boundary. `ReadPresentation`
returns two samples and a fraction in server tick units. The game blends
continuous fields in their decoded units and chooses how to display discrete
fields. It drives the requested playout time from its presentation clock and
jitter budget. Before the oldest available sample it holds that sample. On an
underflow it holds the newest with zero extrapolation. Track both the resulting
displayed age and underflow count when selecting a delay. The history keeps up
to 32 samples and drops old state on a new object generation or relevance view.
Clear it on disappearance, ownership change, teleport or Session reset.

For a server rewind query, record accepted world state after each server tick
in a separate `ReplicationHistory`. Use a nonzero view marker for the
server-owned lifetime, such as the spawn tick. The game authorizes the
authenticated request against its own peer, action and target rules. Give
`ReadRewind` that eligibility verdict, the current server tick, the requested
tick and the game's allowed age. The engine also caps age at 31 simulation
ticks. The query returns an exact sample of the current lifetime if retained.
The server uses historical geometry and any additional game-specific
eligibility checks to resolve the action against that state and commits the
outcome at the current authoritative tick. The lookup leaves the live world and
all simulation clocks untouched. Full-world rollback and deterministic
third-party physics across targets require their own game qualification.

#### N4 replay qualification

Run the headless driver with `--success` to print the per-event trace and the
summary metrics. The CTest entry also covers N3 replication and is part of the
quick integration suite.

```sh
cmake --build <build-directory> --target ludus_network_replication_tests
<build-directory>/modules/network/replication/ludus_network_replication_tests '[latency]' --success
```

The 96-tick owner route includes a hold, sudden stop, restart and direct
reversal. The two policies share every packet, server input decision and
history cap. The candidate uses the last acknowledged intent on the first
tick of a locally observed input change. The comparison adapts the baseline
method from Diler, Dalil and Mota's [Hybrid Prediction for Games’ Rollback Netcode](https://doi.org/10.1145/3532719.3543199).
The experiment uses a bounded game policy without a trained model. Both
predicted states must match the final acknowledged authority. The separate
history-exhaustion test checks the exact replay limit, snap, suspension and
resumption. The input error sums the difference between predicted and accepted
intent. Correction is the change in exposed position at the same tick, and
duration counts consecutive ticks with a correction.

| Owner input policy | Input error | Total / peak correction (position units) | Longest correction run (ticks) | Resimulated ticks | Local CPU p95 (ns) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Hold last locally observed intent | 1 | 1 / 1 | 1 | 43 | 84 |
| Confirm each input change for one tick | 5 | 5 / 2 | 1 | 43 | 83 |

CPU observations come from one ARM64 macOS Clang 23 Development run and time
one input selection, reconciliation and prediction per simulation tick. Keep hold-last for this
workload because the candidate adds input error and correction. Prediction
policy belongs to the game.

The 64-tick remote route solves a one-axis elastic rebound against a static
plane, then stops and reverses before settling. The headless Session harness
records server tick, packet dequeue, state application and presented frame on
one logical clock. A no-loss client deliberately receives an old snapshot after
a newer one. The other client uses asymmetric loss and jitter. A reduced-jitter
run repeats the same drops, and two frame phases replay the same accepted
applications. At matched authoritative ticks the hashes of accepted states must
match the server. The fixed nine-tick playout delay is qualified against at most
ten ticks of displayed age, four underflows and one position unit of
displayed-tick error and cross-client disagreement on this fixture. This applies
Anthony Steed's [playout discussion](https://history.siggraph.org/wp-content/uploads/2025/07/2011-SA_Courses_Steed_Introduction-to-Networked-Graphics.pdf#page=101)
and the separate position and timing measurements in Friston et al.,
[Quality of Service Impact on Edge Physics Simulations for VR](https://researchonline.ljmu.ac.uk/id/eprint/24555/).
The native SDK consumer replays the same route, seed and late-snapshot control
through the installed API.

| Remote case | Peak disagreement (position units) | Displayed age (ticks) | Underflows | Peak error at displayed / current tick (position units) | Peak correction (position units) | Visible settling (ticks) | Application to frame (ticks) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| No loss, stale control | 0 | 9 | 0 | 0 / 9 | 0 | 9.25 | 0.25 |
| Asymmetric loss and jitter | 0.75 | 9 | 0 | 0.75 / 9 | 0 | 9.25 | 0.25 |
| Same arrivals, earlier frame phase | 0.75 | 9 | 0 | 0.75 / 9 | 0 | 9.75 | 0.75 |
| Same drops, reduced jitter | 0 | 9 | 0 | 0 / 9 | 0 | 9.25 | 0.25 |

Correction compares presentation immediately before and after applying newly
available states at the same requested tick. The server-now error includes the
deliberate delay. Fixed playout meets this fixture's age and underflow budgets,
so an adaptive delay trial is conditional on a workload missing its budget.

## Session lifecycle and admission

The N2 session owns one peer. Its caller drives it from Idle through Connecting
and Negotiating to Active or Closed. Closed retains a terminal reason. A new
attempt increments the local generation and resets queues and sequence windows.
Each server owner supplies increasing epochs for its peer. Clients require an
epoch above the highest one previously accepted by that client session. A server
that persists client sessions across its own restart needs an epoch allocator
whose values continue to advance.

Negotiation runs on reliable Control after native transport authentication.
Hello carries the application protocol, schema and content fingerprints, a
proposed message bound and an opaque ticket. Welcome confirms compatibility,
selects the lower message bound and supplies the epoch. Ready confirms the
client received that choice. The server can hold a bounded amount of early
reliable Bulk until Ready arrives, since Bulk has independent ordering.
Application validation runs before sequence-window commit, and delivery follows
commit on the session's owner thread. Full reliable sends retain their bytes
until accepted or until the send-stall deadline closes the attempt.

The server's admission callback receives the transport-authenticated peer
identity and a borrowed ticket. The external issuer and admission policy own
ticket authenticity, expiry, audience, replay prevention and authorization.
The N2 fixture supplies a test issuer and a one-use ticket policy so it can
exercise that boundary without an account service.

The application still validates sender permissions and command budgets for
each kind. The session epoch separates connection lifetimes. GNS verifies
credentials and encrypts the channel. Account services, matchmaking, relays,
NAT and orchestration are separate adapters.

## Native transport qualification

Enable `LUDUS_BUILD_NETWORK_NATIVE_PROBE=ON` on a native Linux or macOS
development configuration with tests enabled, OpenSSL 3 Crypto, and a matching
Protobuf C++ library and `protoc`. The opt-in configuration fetches and verifies
[GameNetworkingSockets v1.6.1](https://github.com/ValveSoftware/GameNetworkingSockets/releases/tag/v1.6.1)
at revision `d534c19aa760df3fb75fd20db13ba1932b8a5463` (BSD-3-Clause).
The probe links the pinned static library privately and builds its C++ objects
with exceptions disabled. The transport and its certificate integration
remain private build-tree targets.

The native runtime uses one explicitly supplied trust root per process. An
external issuer signs the GNS certificate request for each endpoint. The
adapter requires an encrypted connection and matches the remote GNS
certificate identity to the peer configured by its caller. The narrowly scoped
bridge uses the pinned upstream trust store and certificate validation, with
certificate expiry checked against the host wall clock. GNS remains responsible
for encryption, retransmission and congestion control. The probe uses a single
connection per session, with separate reliable Control and Bulk lanes and
unreliable Input and Snapshot lanes.

From the configured build tree, run the two-endpoint gate and the deterministic
core and session tests:

```sh
cmake --build <build-directory> --target ludus_network_native_acceptance ludus_network_session_tests ludus_network_core_tests
ctest --test-dir <build-directory> --output-on-failure -R '^ludus_network_(native_acceptance|session_tests|core_tests)$'
```

The native gate uses a real loopback UDP listener and a separately credentialed
client interface. It rejects expired, wrong-audience and replayed tickets and
a peer with the wrong certificate identity. It forces packet loss and native
send-buffer saturation, then requires ordered reliable delivery after the
link recovers. A new connection must reject an old-epoch frame and accept the
first frame of its new generation. The deterministic session tests also drive
N1's fault simulator and check budget and failure behavior.

## Run the headless link session

From a native Linux checkout, build the sample and run the replay tests with

```bash
./init.sh --cli linux-clang-development --with-smoke-app --with-tests
./scripts/build linux-clang-development --target ludus_link_session ludus_link_session_tests
out/build/linux-clang-development/apps/link_session/ludus_link_session
out/host-tools/venv/bin/ctest --preset linux-clang-development -R '^ludus_link_session_tests$' --output-on-failure
```

Running this sample opts into two independent simulated links. It needs no
window, socket or transport service. The application owns both links and
advances one shared `TickDriver` for two seconds of synthetic frame time.
At tick `n` both links use `floor(n × 1,000,000 / 60)` microseconds, including
when several ticks run in one frame.

The first peer serves. Each peer returns the highest new volley in its inbox
and ignores stale or duplicate volleys. After each of the first 80 ticks the
peers send their current rally numbers and the sending tick. Even a zero-delay
message waits until the next BeginTick. The final 40 ticks drain the queues.

The control delivers each snapshot once. The adverse run uses seeds 1 and 2,
540 ms of delay, up to 100 ms of jitter, 10% loss and a 30% duplication chance.
Each direction can hold 32 messages. A full queue refuses the new snapshot
and the next tick sends fresh state. The sample reports each direction’s
counters and peak depth. The tests compare delivery order, tick numbers,
payloads and counters across 10 ms and 50 ms frames.

## Debuggability and performance gates

The implemented `LinkSimulator` owns 32 pending opaque messages in one direction.
It uses caller-driven monotonic microsecond time and a seeded integer generator
for uniform additional jitter, probabilistic loss and duplication. Jitter can
reorder arrivals; equal deadlines preserve admission order. Duplicate admission
is atomic. Overflow preserves queued packets/RNG and returns a status. Empty/Full
calls still advance time. Reset validates configuration before discarding history.
Its approximate distributions are test fixtures, not an empirical Internet model
or crypto RNG. Lost and duplicate sends have explicit counters. Reset + the same
seed + the same ordered Send/Receive/time inputs recreates the same trace.

Maintain per-peer counters and bounded structured records for epoch, lane, kind,
sequence, tick, sizes, queue age, drops, baseline misses and corrections. N5's
optional Session inspector records Active and Closed transitions, compatibility
field failures, accepted decoded application messages and transport-accepted
sends. Its per-session ring retains 64 records and counts overwritten records.
It stores no payload, ticket, key, peer identity or rejected wire bytes. The
qualification runner formats records after the exchange and records the schema
fingerprint with the trace. Replication timing and state evidence are collected
by the fixture at its application boundary.

N1 tests cover known wire vectors, all widths/bit offsets, truncation, malformed
fields, transactional failures, serial boundaries/wrap, byte budgets, fairness,
FIFO wrap, ownership, seeded faults and an integrated send/receive path. Installed
SDK tests exercise exported symbols and public headers. Native debug/development,
ASan/UBSan, pinned format/tidy, standalone headers and web compilation gate review.

N3 adds malformed snapshot and seeded headless replay coverage. Later slices
extend fuzz corpora, long adversarial soak tests, browser interop and load
measurements. Report p50/p95/p99 tick/poll/decode costs,
bytes per client/tick, queue age, correction rate and allocations under defined
loss/jitter/bandwidth profiles. Do not claim optimization from loopback throughput
alone. Embedded N1 storage allocates no heap on hot paths; memory footprint must
be measured before increasing peer/queue limits. Larger measured workloads can
move this storage behind explicit allocator-backed session ownership.

## N5 browser interoperability and qualification

The loopback fixture runs one native authority and joins it from a GNS UDP
client and a Chromium client. The native application links the installed SDK's
NetworkCore, NetworkReplication, FoundationTime and FoundationHash. The opt-in
test project builds the private Session and pinned GNS adapter from checkout
sources. The browser builds the same Session and fixture application with the
pinned Emscripten toolchain. Neither adapter is an installed SDK component.

The shared cooked fixture contains a format revision and a content version, both
1. Application protocol 1 uses replication schema type 1, schema version 1,
with three unsigned 8-bit fields for position, accepted-input serial and choice.
Required delivery features are reliable ordered Control and Bulk streams and
unreliable Input and Snapshot datagrams. Both clients declare the same schema
fingerprint, content fingerprint and 1,023-byte LNET frame ceiling. The one-byte lane selector brings a full
browser datagram to 1,024 bytes. The runner
records the actual fingerprints. The server keeps gameplay-critical state on
NetworkReplication and acknowledges the input by replicating its serial and
outcome. The native owner calls Session and Replication during the fixture's
simulation update. The browser polls Session and applies accepted replicas on
the page's event-loop thread.

The browser gateway uses TLS with an ephemeral certificate pinned by the
Chromium connection. It accepts the fixture's loopback HTTP origin. Each
connection uses a fresh expiring one-use admission ticket expected by its
native Session. The gateway and native subprocess share a private parent-owned
pipe. The qualification intentionally binds both HTTP and QUIC to loopback.
Public deployment, authentication services and production listen configuration
require separate work.

Control and Bulk each use a WebTransport bidirectional stream with a one-byte
lane selector and two-byte big-endian lengths. Input and Snapshot use a
datagram with a one-byte lane selector. There is no downgrade when the datagram
profile is unavailable. The LNET envelope and application bodies are identical
on both transports. The trace records LNET byte counts separately from browser
lane framing. UDP/IP, QUIC and GNS header sizes are outside those counts. The
reported wall and server-clock timings describe this fixture run.

### Reproduce the functional gate

Install a native SDK from the matching Ludus source and initialize the pinned
web preset. Use a native host with the OpenSSL 3 development files, Protobuf
development files and `protoc` installed. Run from the Ludus source root.

```sh
cmake -S tests/network_qualification -B out/network-native -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER=clang++-23 \
  -DCMAKE_PREFIX_PATH=/path/to/installed/native-sdk
cmake --build out/network-native

cmake --preset web-emscripten-development -B out/network-web \
  -DLUDUS_BUILD_NETWORK_QUALIFICATION=ON -DLUDUS_WARNINGS_AS_ERRORS=ON
cmake --build out/network-web --target ludus_network_browser

python3 -m venv out/network-venv
out/network-venv/bin/pip install -r tests/network_qualification/requirements.txt
out/network-venv/bin/playwright install chromium
out/network-venv/bin/python tests/network_qualification/run.py \
  --native out/network-native/ludus_network_interop \
  --web out/network-web/tests/network_qualification \
  --output out/network-interop.json
```

Pass `--chromium /path/to/chromium` when using an existing local Chromium
installation.

The runner exercises both input choices from each transport. It checks that the
actor's server trace contains Acknowledge, SpawnReady and one Input received,
with Spawn, Keyframe and Required sent. It compares the server's acknowledged
state with both clients' state. It then changes only the client's content
fingerprint for each transport, requiring the server's first inspector record
to be Closed with Incompatible and ContentFingerprint before any Active or
application record. The resulting JSON contains bounded inspector metadata and the authored fixture
outcomes.

On Linux x86-64, Chromium 159.0.8154.58 and the installed native SDK consumer
completed all four exchanges against the same server executable. Each choice was
accepted once and observed identically by both clients. The reported schema
fingerprint was `3555403351589328068` and the content fingerprint was
`6294774463056009471`. Both mismatch cases terminated before Active with the same
Incompatible outcome for ContentFingerprint.

For a human role exchange, give the observer a private card with a choice. Have
the observer request it aloud while the operator uses the input prompt, then
check the authority and both observed states in the result. Repeat with the
observer and operator on opposite transports. The runner's `--manual` prompts can
drive the exchange and record the observer's confirmation. Automated choice submissions exercise the same application
path. They provide no observation about how two people communicate the choice.

### Run the workload gates

Run each separately after the functional check. `initial-16` and `scale-128`
request 1,000 objects and use the expanded replication capacity. Every object
is relevant to every peer and changes at 20 Hz. The driver round-trips one input
through the production bit codec for each peer at the 60 Hz simulation rate.
It first publishes the initial baselines and allows time for acknowledgements,
then measures 600 ticks. The `current-limit` control exercises the original
inline capacity with the same rates. Exit status 2 indicates a capacity
rejection before measurement.

```sh
out/network-native/ludus_network_load initial-16
out/network-native/ludus_network_load scale-128
out/network-native/ludus_network_load current-limit
```

The headless sender decodes accepted batches immediately. This lets the large
profiles deliver multiple batches per peer while preserving a 1,024-byte
message bound. The driver validates the authoritative value at every observed
sample tick and requires every replica to be at most two snapshots old. The
server-side p99 budget is one 60 Hz tick (16.667 ms). It measures elapsed driver
time less the client update decoding and application performed inline by the
test callbacks. Input codec work and client feedback scheduling remain in
the timed interval. The report also includes the full elapsed driver time,
all client update work, the slowest client's update work per tick, outbound
application bytes, and input round trips. The workload uses in-process peers
with no network impairment.

On Linux x86-64 with Clang 23.1.4 on a Core i5-8265U, the recorded run passed
all three profiles. Times below are p99 milliseconds. Replica age is measured
at the 20 Hz snapshot ticks.

| Profile | Peers / objects | Server tick | Full driver | Aggregate decode | Max replica age | Input round trips | Application bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `initial-16` | 16 / 1,000 | 1.91 | 4.59 | 2.77 | 0 ticks | 9,600 | 59,364,928 |
| `scale-128` | 128 / 1,000 | 13.83 | 32.98 | 19.20 | 0 ticks | 76,800 | 474,919,424 |
| `current-limit` | 16 / 64 | 0.12 | 0.29 | 0.18 | 3 ticks | 9,600 | 3,260,800 |

The full driver serializes all clients on the same CPU. The scale run
qualifies the server-side headless gate. A colocated server and 128 clients on
one core exceed the full 60 Hz tick, and transport load over a real network
requires separate measurement.

These profiles establish capacity only for their uniform mix, in which every
object is relevant and changes at every snapshot. Before claiming capacity for
a game, record a representative playtest with the Session inspector. Compare
its message kinds, changed objects per snapshot and bytes per tick with the
profile, then adjust the load driver's mix until they agree within a stated
tolerance. Player actions drive the load, so a game whose players gather in
one place needs a profile that reproduces that pattern.

<!-- Thanks to Larry Mellon, "Metrics in MMP Development and Operations",
GDC 2004, slides 19-20, for calibrating automated load against measured live
load and for analysing which player actions drive server cost. Ludus applies
the calibration to its synthetic replication profiles; it does not adopt the
talk's always-on player telemetry. -->

The role prompts can be exercised with scripted responses to verify the control
assignment, acknowledgement and both replicas. To qualify the human role
exchange in #1211, record both directions with actual participants.

## Delivery sequence

| Slice | Deliverable | Exit gate | Status |
| --- | --- | --- | --- |
| N0 | Architecture, decision record, Gems review | Clear authority/ownership/budgets | Implemented |
| N1 | Portable codec/window/queue/fault simulator and SDK export | Native, sanitizers, static analysis, SDK and web core builds | Implemented; validation reported in PR |
| N2 | Session + pinned native transport spike | Two real endpoints, authenticated admission, reconnect, loss/backpressure | Opt-in qualification |
| N3 | Explicit schemas + spawn/despawn + relevance + keyframes | Multi-client headless demo, object generation and baseline tests | Implemented with validation recorded in the PR |
| N4 | Input prediction/reconciliation + interpolation + bounded rewind | Loss/jitter journeys with bounded history and correction measurements | Implemented |
| N5 | Browser transport/server interop + inspector/load tooling | Browser/native interop and defined 16/128-peer performance gates | Opt-in qualification; see [N5 evidence](#n5-browser-interoperability-and-qualification) |

Each slice is separately reviewable. N1 deliberately does not advertise sockets,
reliable delivery, encryption, matchmaking, live replication or playable online
multiplayer. Transport dependency adoption is a later measured decision.
