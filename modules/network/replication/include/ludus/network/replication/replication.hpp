#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/network/core/wire.h>

namespace ludus::network
{
using foundation::BorrowedView;
using foundation::int32;
using foundation::StaticArray;

/// Inline storage capacity for simultaneous objects and retained generation slots.
inline constexpr usize MAX_REPLICATION_OBJECTS = 64;
/// Inline storage capacity for distinct server connections.
inline constexpr usize MAX_REPLICATION_PEERS = 16;
/// Maximum object capacity callers can reserve at startup.
inline constexpr usize MAX_CONFIGURED_REPLICATION_OBJECTS = 1000;
/// Maximum server peer capacity callers can reserve at startup.
inline constexpr usize MAX_CONFIGURED_REPLICATION_PEERS = 128;
/// Explicit schema registry limit.
inline constexpr usize MAX_REPLICATION_SCHEMAS = 16;
/// Maximum unsigned quantized values in one schema.
inline constexpr usize MAX_REPLICATION_FIELDS = 8;
/// Number of axes in the server's proximity test.
inline constexpr usize RELEVANCE_AXIS_COUNT = 3;
/// Minimum ticks between requests from a client for the same object and view.
inline constexpr uint32 REPLICATION_RETRY_TICKS = 3;
/// Application kind values are offsets from the first kind reserved by the caller.
enum class ReplicationKind : uint8
{
    Spawn,       ///< Reliable declaration of an object generation, schema and relevance view.
    Hide,        ///< Reliable end of the view, including authoritative despawn.
    Keyframe,    ///< Reliable complete state for a view.
    Required,    ///< Reliable update for a gameplay-critical object.
    Snapshot,    ///< Replaceable cosmetic state batch.
    Acknowledge, ///< Reliable acknowledgement of an accepted keyframe.
    Request,     ///< Reliable request for a current keyframe.
};

/// Generation zero is invalid. Slot reuse advances the generation independently of ECS IDs.
struct ReplicationId final
{
    uint16 Slot = 0;       ///< Index into the replication slot table.
    uint32 Generation = 0; ///< Nonzero server-allocated lifetime.
    /// Compare both slot and lifetime.
    [[nodiscard]] constexpr bool operator==(const ReplicationId&) const noexcept = default;
};

/// Fixed bit widths in field order; the game owns conversion to and from quantized values.
struct ReplicationSchema final
{
    uint16 Type = 0;      ///< Stable nonzero application type identifier.
    uint16 Version = 0;   ///< Nonzero application version, advanced when field semantics change.
    uint8 FieldCount = 0; ///< Number of leading entries in FieldBits in use.
    StaticArray<uint8, MAX_REPLICATION_FIELDS> FieldBits{}; ///< Widths from 1 to 32; unused entries must be zero.
};

/// Quantized values in schema order. Unused entries must be zero.
using ReplicationState = StaticArray<uint32, MAX_REPLICATION_FIELDS>;

/// Replication wire configuration copied at initialization.
class ReplicationRegistry final
{
public:
    /// Copy a nonempty list ordered by strictly increasing Type. Reserve seven nonzero
    /// application kinds starting at firstKind. Failure preserves an existing registry.
    bool Initialize(uint16 firstKind, BorrowedView<const ReplicationSchema> schemas) noexcept;
    /// Include the wire revision, kind base and schema layout in Session's schema fingerprint.
    /// Returns zero before initialization.
    [[nodiscard]] uint64 GetFingerprint() const noexcept;
    /// Return a descriptor owned by the registry or null for an unknown type.
    [[nodiscard]] const ReplicationSchema* FindSchemaOrNull(uint16 type) const noexcept;
    /// Get the negotiated application kind for a replication role.
    [[nodiscard]] uint16 GetKind(ReplicationKind kind) const noexcept;

private:
    StaticArray<ReplicationSchema, MAX_REPLICATION_SCHEMAS> mSchemas{};
    usize mSchemaCount = 0;
    uint16 mFirstKind = 0;
    uint64 mFingerprint = 0;
};

/// Server-side delivery rules assigned at spawn and fixed until despawn.
enum class ReplicationPolicy : uint8
{
    GameplayCritical,  ///< Always selected and sent on reliable Control.
    CosmeticAlways,    ///< Always selected, with state on Snapshot.
    CosmeticGroups,    ///< Selected whenever the peer and object share any authored group.
    CosmeticProximity, ///< Selected inside an inclusive axis-aligned extent around the peer.
};

/// One accepted authoritative view of a peer or object. Coordinates use game-defined integer units.
struct ReplicationRelevance final
{
    uint64 Groups = 0;                                        ///< Authored membership mask; each bit names one group.
    StaticArray<int32, RELEVANCE_AXIS_COUNT> PositionWorld{}; ///< Tick-boundary world coordinates.
};

/// Fixed relevance rule for a replicated object's lifetime.
struct ReplicationRule final
{
    ReplicationPolicy Policy = ReplicationPolicy::GameplayCritical; ///< Selection and delivery class.
    uint32 ProximityExtent = 0; ///< Inclusive distance on each axis, in coordinate units.
};

/// Exact selection for one pair of accepted views. The server uses this each tick.
[[nodiscard]] bool IsReplicationRelevant(const ReplicationRule& rule,
                                         const ReplicationRelevance& object,
                                         const ReplicationRelevance& peer) noexcept;

/// Sender invoked synchronously on the owning tick thread. The callback copies bytes
/// before returning true; false retains the operation for a later tick where applicable.
/// The callback and its context must outlive the call and must not reenter replication.
struct ReplicationSender final
{
    void* ContextOrNull = nullptr; ///< Opaque callback context.
    bool (*SendOrNull)(void* contextOrNull, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept =
        nullptr; ///< Accept one message into its designated Session lane.
};

/// Default queue count budget for one server peer and tick.
inline constexpr usize DEFAULT_REPLICATION_MESSAGES_PER_TICK = 8;

/// Queue bounds for one server peer and tick. Counts include the existing LNET envelope;
/// the negotiated payload bound excludes the envelope.
struct ReplicationBudget final
{
    usize Messages = DEFAULT_REPLICATION_MESSAGES_PER_TICK; ///< Maximum messages to queue, including cosmetic batches.
    usize Bytes = Messages * MAX_MESSAGE_BYTES;             ///< Maximum encoded bytes to queue.
    usize PayloadBytes = MAX_MESSAGE_BYTES - MESSAGE_HEADER_BYTES; ///< Negotiated payload capacity.
    /// Maximum independent cosmetic batches per tick. Leave at one when a Session
    /// replaces unsent Snapshot messages on its singleton lane. Zero disables cosmetic output.
    usize SnapshotBatches = 1;
};

/// Number of messages and enveloped bytes accepted by a sender during one call.
struct ReplicationTraffic final
{
    usize Messages = 0; ///< Accepted message count.
    usize Bytes = 0;    ///< Accepted application envelope and payload bytes.
};

/// Authoritative replication state, driven synchronously by one simulation owner.
/// Gather accepted game changes for a tick before sending it to any peer.
class ReplicationServer final
{
public:
    /// Construct with a copy of the initialized registry. Empty registries cannot spawn objects.
    explicit ReplicationServer(const ReplicationRegistry& registry) noexcept;
    /// Reserve at least the inline capacities before the first successful Spawn or StartPeer.
    /// A successful expanded reservation is fixed for this instance. Failure preserves existing
    /// capacity and state. Reserve on the owning thread. Per-tick replication allocates nothing.
    [[nodiscard]] bool ReserveStorage(usize peers, usize objects) noexcept;
    /// Allocate the first reusable slot and copy its initial state. Failure preserves outId.
    bool Spawn(uint16 type,
               const ReplicationRule& rule,
               const ReplicationRelevance& relevance,
               const ReplicationState& state,
               ReplicationId& outId) noexcept;
    /// Update an existing lifetime. Failure preserves the previous game view and values.
    bool SetObject(ReplicationId id, const ReplicationRelevance& relevance, const ReplicationState& state) noexcept;
    /// Retire one lifetime. Its announced views end on the next available reliable send.
    bool Despawn(ReplicationId id) noexcept;
    /// Start or reset a connection slot. Call on admission/reconnect before using the peer index.
    bool StartPeer(usize peerIndex, const ReplicationRelevance& relevance) noexcept;
    /// Update an admitted peer's accepted simulation state.
    bool SetPeer(usize peerIndex, const ReplicationRelevance& relevance) noexcept;
    /// Forget peer baselines and pending operations. Call when its Session closes.
    void StopPeer(usize peerIndex) noexcept;
    /// Structurally validate a client-to-server application message before Session sequence commit.
    [[nodiscard]] bool ValidateFeedback(Channel lane, uint16 kind, BorrowedView<const uint8> payload) const noexcept;
    /// Apply a valid feedback message for the authenticated peer. Stale or over-budget feedback has no effect.
    void ReceiveFeedback(usize peerIndex, Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept;
    /// Queue a peer's work once per strictly increasing nonzero simulation tick.
    /// Backpressure retains unsent durable work. Returns the traffic accepted by sender.
    [[nodiscard]] ReplicationTraffic
    SendTick(usize peerIndex, const ReplicationBudget& budget, uint32 tick, const ReplicationSender& sender) noexcept;

private:
    /// @cond INTERNAL
    struct Object final
    {
        uint32 Generation = 0;
        uint16 Type = 0;
        ReplicationRule Rule;
        ReplicationRelevance Relevance;
        ReplicationState State{};
    };

    struct ObjectView final
    {
        uint32 Generation = 0;
        uint32 View = 0;
        uint32 BaselineTick = 0;
        ReplicationState Baseline{};
        ReplicationState LastRequired{};
        bool hasAcknowledgement = false;
        bool shouldHide = false;
        bool shouldRepair = false;
    };

    struct Peer final
    {
        ReplicationRelevance Relevance;
        uint32 LastTick = 0;
        usize ControlCursor = 0;
        usize SnapshotCursor = 0;
        bool isActive = false;
        bool hasAcceptedRequest = false;
    };
    /// @endcond

    [[nodiscard]] BorrowedView<Object> getObjects() noexcept;
    [[nodiscard]] BorrowedView<const Object> getObjects() const noexcept;
    [[nodiscard]] BorrowedView<Peer> getPeers() noexcept;
    [[nodiscard]] BorrowedView<ObjectView> getViews(usize peerIndex) noexcept;
    [[nodiscard]] Object* findObjectOrNull(ReplicationId id) noexcept;
    void sendControl(Peer& inoutPeer,
                     BorrowedView<ObjectView> views,
                     uint32 tick,
                     const ReplicationBudget& budget,
                     const ReplicationSender& sender,
                     ReplicationTraffic& inoutTraffic) noexcept;
    void sendSnapshot(Peer& inoutPeer,
                      BorrowedView<const ObjectView> views,
                      uint32 tick,
                      const ReplicationBudget& budget,
                      const ReplicationSender& sender,
                      ReplicationTraffic& inoutTraffic) const noexcept;

    ReplicationRegistry mRegistry;
    StaticArray<Object, MAX_REPLICATION_OBJECTS> mObjects{};
    StaticArray<Peer, MAX_REPLICATION_PEERS> mPeers{};
    static constexpr usize INLINE_VIEW_COUNT = MAX_REPLICATION_PEERS * MAX_REPLICATION_OBJECTS;
    StaticArray<ObjectView, INLINE_VIEW_COUNT> mViews{};
    foundation::Array<Object> mExpandedObjects;
    foundation::Array<Peer> mExpandedPeers;
    foundation::Array<ObjectView> mExpandedViews;
    bool mHasStarted = false;
};

/// The last fully accepted state of a visible object.
struct ReplicationSample final
{
    ReplicationId Id;         ///< Server object lifetime.
    uint16 Type = 0;          ///< Registered schema type.
    uint32 BaselineTick = 0;  ///< Baseline used for reconstruction.
    uint32 Tick = 0;          ///< Authoritative simulation tick of the sample.
    ReplicationState State{}; ///< Complete quantized state at Tick.
    uint32 View = 0;          ///< Nonzero Spawn tick. Relevance reentry starts a new view of the same lifetime.
};

/// The replica for one admitted Session. Drive it on the session/simulation owner thread.
class ReplicationClient final
{
public:
    /// Copy the initialized registry shared with the server.
    explicit ReplicationClient(const ReplicationRegistry& registry) noexcept;
    /// Reserve at least the inline object capacity before receiving an update or sending feedback.
    /// An expanded reservation is fixed for this instance and survives Reset. On the owning thread,
    /// allocation failure preserves existing capacity and state. Receiving and sending allocate nothing.
    [[nodiscard]] bool ReserveStorage(usize objects) noexcept;
    /// Clear states, view tombstones and request scheduling for a new authenticated Session.
    void Reset() noexcept;
    /// Validate the complete server payload before Session sequence commit.
    [[nodiscard]] bool ValidateUpdate(Channel lane, uint16 kind, BorrowedView<const uint8> payload) const noexcept;
    /// Apply a structurally valid server payload. Stale views, old generations and
    /// deltas without their complete baseline never publish a sample.
    void ReceiveUpdate(Channel lane, uint16 kind, BorrowedView<const uint8> payload) noexcept;
    /// Queue a keyframe acknowledgement and at most one request for this peer per
    /// increasing local tick. Undelivered requests retry after REPLICATION_RETRY_TICKS.
    [[nodiscard]] ReplicationTraffic SendFeedback(uint32 tick, const ReplicationSender& sender) noexcept;
    /// Write the latest usable sample for an exact object lifetime, preserving output if absent.
    [[nodiscard]] bool Read(ReplicationId id, ReplicationSample& outSample) const noexcept;

private:
    /// @cond INTERNAL
    struct ObjectView final
    {
        ReplicationSample Sample;
        ReplicationState Baseline{};
        uint32 RequiredBaseline = 0;
        uint32 LastRequest = 0;
        bool isVisible = false;
        bool shouldAcknowledge = false;
    };
    /// @endcond

    [[nodiscard]] BorrowedView<ObjectView> getObjects() noexcept;
    [[nodiscard]] BorrowedView<const ObjectView> getObjects() const noexcept;

    ReplicationRegistry mRegistry;
    StaticArray<ObjectView, MAX_REPLICATION_OBJECTS> mObjects{};
    foundation::Array<ObjectView> mExpandedObjects;
    bool mHasReceivedUpdate = false;
    uint32 mLastFeedbackTick = 0;
    usize mAcknowledgementCursor = 0;
    usize mRequestCursor = 0;
};
} // namespace ludus::network
