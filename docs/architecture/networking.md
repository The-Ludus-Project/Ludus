# Networking architecture

N0 and N1 provide the portable protocol core. N2 adds a build-tree session
and an opt-in native transport qualification. N3 adds portable replication and
headless multi-client qualification. Prediction and browser transport interop
have separate acceptance gates.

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
1,000 relevant network objects. These are proposed benchmark inputs, not proven
capacity or fixed protocol constraints. Games can select different frequencies.
A 128-peer load test gates any later scalability claim. MMO sharding and migrating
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
    Backend --> WT[WebTransport candidate]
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

[WebTransport](https://www.w3.org/TR/webtransport/) is the browser candidate.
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
snapshot larger than the negotiated bound needs application batches with a tick,
baseline, batch index/count and bounded assembly; that machinery is not N1.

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
updates carry current required state, and each peer queues at most one
independently reconstructable cosmetic batch to Snapshot per tick. A packet
with a malformed record is discarded before it can change any replica.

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
the offered load to leave space for cosmetic batches. The fixed implementation
supports at most 16 peers, 64 live objects, 16 schemas and 64 authored groups.
Workload qualification and browser transport interoperability have separate
acceptance gates.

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

### Prediction and interpolation (planned)

Clients send intent and tick IDs, never authoritative transforms, damage or money.
Predict only explicitly registered local simulation. Keep bounded input/state
history; the server acknowledges the last processed input tick in snapshots.
Reconcile to that state, replay remaining commands, and smooth presentation
separately. Gameplay events carry idempotent IDs to suppress effects during replay.
Full rollback is an opt-in mode for deterministic games; the engine does not
promise deterministic third-party physics across CPU/toolchain/browser targets.

Remote objects use timestamped snapshot interpolation with a measured jitter
buffer and bounded extrapolation. Teleports/ownership changes reset interpolation.
[Fiedler's interpolation](https://www.gafferongames.com/post/snapshot_interpolation/)
and [state synchronization](https://www.gafferongames.com/post/state_synchronization/)
provide useful distinct tradeoffs; select per game instead of combining modes
implicitly. Server rewind for hits is bounded by server
history and authoritative eligibility; client timestamps never choose unlimited
rewind or advance simulation time.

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
sequence, tick, sizes, queue age, drops, baseline misses and corrections. A future
inspector reuses `DecodeMessage` and schema decoders. Capture at the authenticated
application boundary while keeping transport encryption enabled; exclude tokens,
keys and payload capture by default. Save explicit opt-in traces with a schema
hash and seed. Trace buffers overwrite old records and count dropped records;
formatting/log/file IO happens after the tick, never in the packet hot loop.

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

## Delivery sequence

| Slice | Deliverable | Exit gate | Status |
| --- | --- | --- | --- |
| N0 | Architecture, decision record, Gems review | Clear authority/ownership/budgets | Implemented |
| N1 | Portable codec/window/queue/fault simulator and SDK export | Native, sanitizers, static analysis, SDK and web core builds | Implemented; validation reported in PR |
| N2 | Session + pinned native transport spike | Two real endpoints, authenticated admission, reconnect, loss/backpressure | Opt-in qualification |
| N3 | Explicit schemas + spawn/despawn + relevance + keyframes | Multi-client headless demo, object generation and baseline tests | Implemented with validation recorded in the PR |
| N4 | Input prediction/reconciliation + interpolation + bounded rewind | Loss/jitter journeys with bounded history and correction measurements | Planned |
| N5 | Browser transport/server interop + inspector/load tooling | Browser/native interop and defined 16/128-peer performance gates | Planned |

Each slice is separately reviewable. N1 deliberately does not advertise sockets,
reliable delivery, encryption, matchmaking, live replication or playable online
multiplayer. Transport dependency adoption is a later measured decision.
