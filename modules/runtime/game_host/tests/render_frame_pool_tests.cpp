// Host-owned RenderFrame writer and snapshot slots (ADR 0028, "Snapshot interface and ownership",
// "Reload, acceptance and presentation" and "Capacity and pacing acceptance"). These cases drive the
// pool the way FramePresenter will, with explicit producer completions and consumer notifications,
// and check the ADR's reload and stalled-capacity traces at the pool boundary.
#include "internal/render_frame_pool.h"

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/runtime/game_api/render_frame.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

namespace ludus::runtime::game_host::tests
{
using namespace foundation;
using game_api::Status;

namespace
{
constexpr uint64 SESSION = 7;
constexpr uint64 GENERATION_A = 1;
constexpr uint64 GENERATION_B = 2;
constexpr uint64 CONTENT = 11;
constexpr uint32 SMALL_DRAW_LIMIT = 4;
constexpr uint64 MESH_KEY = 0x1000;
constexpr uint64 MATERIAL_KEY = 0x2000;
constexpr uint64 SURFACE_GENERATION = 1;

/// Lease sets the pool handed back, in order.
struct LeaseLog final
{
    Array<uint64> Released;
    Array<RenderFrameIdentity> Identities;
};

void RecordLease(void* contextOrNull,
                 const RenderFrameTicket& /*ticket*/,
                 const RenderFrameIdentity& identity,
                 uint64 leaseSet) noexcept
{
    LeaseLog* log = static_cast<LeaseLog*>(contextOrNull);
    static_cast<void>(log->Released.TryAdd(leaseSet));
    static_cast<void>(log->Identities.TryAdd(identity));
}

game_api::RenderFrameLimits MakeSmallLimits()
{
    game_api::RenderFrameLimits limits;
    limits.Draws = SMALL_DRAW_LIMIT;
    return limits;
}

game_api::RenderFrameCamera MakeCamera(float32 marker)
{
    game_api::RenderFrameCamera camera;
    for (uint32 i = 0; i < game_api::RENDER_FRAME_MATRIX_ELEMENTS; i += game_api::RENDER_FRAME_VECTOR_ELEMENTS + 1)
    {
        camera.WorldToClip[i] = 1;
    }
    camera.PositionWorld[0] = marker;
    camera.ForwardWorld[2] = -1;
    return camera;
}

/// Resource table indices one draw names.
struct DrawResources final
{
    uint32 Mesh = 0;
    uint32 Material = game_api::RENDER_FRAME_NO_RESOURCE;
};

game_api::RenderFrameDraw MakeDraw(uint64 objectId, const DrawResources& resources)
{
    game_api::RenderFrameDraw draw;
    draw.ObjectId = objectId;
    draw.MeshToWorld[0] = 1;
    draw.MeshToWorld[4] = 1;
    draw.MeshToWorld[8] = 1;
    draw.Mesh = resources.Mesh;
    draw.Material = resources.Material;
    return draw;
}

/// What a module's ExtractRenderFrame does in these cases.
struct Extraction final
{
    float32 Marker = 0;
    uint32 Draws = 1;
    bool ShouldSetCamera = true;
    bool ShouldMismatchDrawSize = false;
    Status Returned = Status::Ok;
};

/// Extract one snapshot as a module would, through the writer's function table only.
Status Extract(const game_api::RenderFrameWriter& writer, const Extraction& extraction)
{
    REQUIRE(writer.StructSize == sizeof(game_api::RenderFrameWriter));
    REQUIRE(writer.Version == game_api::RENDER_FRAME_VERSION);
    if (extraction.ShouldSetCamera == true)
    {
        const game_api::RenderFrameCamera camera = MakeCamera(extraction.Marker);
        static_cast<void>(writer.SetCamera(writer.SinkOrNull, writer.Token, &camera, sizeof(camera)));
    }
    const game_api::RenderFrameResource resources[] = {
        { .Key = MESH_KEY, .Kind = static_cast<uint32>(game_api::RenderFrameResourceKind::Mesh) },
        { .Key = MATERIAL_KEY, .Kind = static_cast<uint32>(game_api::RenderFrameResourceKind::Material) },
    };
    uint32 first = game_api::RENDER_FRAME_NO_RESOURCE;
    static_cast<void>(
        writer.AppendResources(writer.SinkOrNull, writer.Token, resources, 2, sizeof(resources[0]), &first));
    Array<game_api::RenderFrameDraw> draws;
    for (uint32 i = 0; i < extraction.Draws; ++i)
    {
        REQUIRE(draws.TryAdd(MakeDraw(i + 1, { .Mesh = first, .Material = first + 1 })));
    }
    const uint32 drawBytes = extraction.ShouldMismatchDrawSize == true ? sizeof(game_api::RenderFrameDraw) - 1
                                                                       : sizeof(game_api::RenderFrameDraw);
    static_cast<void>(
        writer.AppendDraws(writer.SinkOrNull, writer.Token, draws.GetData(), extraction.Draws, drawBytes));
    return extraction.Returned;
}

/// Run one extraction opportunity. Returns the offer; on Opened, outStatus and outFrame hold the outcome.
RenderFrameOffer Offer(RenderFramePool& inoutPool,
                       uint64 generation,
                       const Extraction& extraction,
                       Status& outStatus,
                       RenderFrameView& outFrame)
{
    game_api::RenderFrameWriter writer;
    const RenderFrameOffer offer = inoutPool.BeginExtraction(generation, CONTENT, writer);
    if (offer == RenderFrameOffer::Opened)
    {
        outStatus = inoutPool.EndExtraction(Extract(writer, extraction), outFrame);
    }
    return offer;
}

/// Extract, admit with leaseSet and return the admitted frame.
/// One snapshot to extract and admit: its module generation, camera marker and lease set.
struct Admission final
{
    uint64 Generation = 0;
    float32 Marker = 0;
    uint64 LeaseSet = 0;
};

RenderFrameView Admit(RenderFramePool& inoutPool, const Admission& admission)
{
    Status status = Status::Internal;
    RenderFrameView frame;
    REQUIRE(Offer(inoutPool, admission.Generation, { .Marker = admission.Marker }, status, frame) ==
            RenderFrameOffer::Opened);
    REQUIRE(status == Status::Ok);
    REQUIRE(inoutPool.AcceptSealed(frame.Ticket, admission.LeaseSet));
    return frame;
}

RenderFramePresentation MakeImage(uint64 sequence)
{
    return { .SurfaceGeneration = SURFACE_GENERATION, .FrameSequence = sequence };
}

float32 GetMarker(const RenderFramePool& pool, const RenderFrameTicket& ticket)
{
    RenderFrameView view;
    REQUIRE(pool.GetView(ticket, view));
    REQUIRE(view.CameraOrNull != nullptr);
    return view.CameraOrNull->PositionWorld[0];
}

bool IsPoisoned(const void* bytes, usize size)
{
    const uint8* data = static_cast<const uint8*>(bytes);
    for (usize i = 0; i < size; ++i)
    {
        if (data[i] != RENDER_FRAME_POISON_BYTE)
        {
            return false;
        }
    }
    return true;
}
} // namespace

TEST_CASE("the pool reserves three slots only for valid limits", "[render-frame][pool]")
{
    RenderFramePool pool;
    game_api::RenderFrameLimits zero;
    zero.Draws = 0;
    CHECK(pool.Reserve(zero, SESSION) == false);
    game_api::RenderFrameLimits oversized;
    oversized.PayloadBytes = game_api::MAX_RENDER_FRAME_PAYLOAD_BYTES + 1;
    CHECK(pool.Reserve(oversized, SESSION) == false);
    CHECK(pool.Reserve({}, 0) == false);
    CHECK(pool.IsReserved() == false);

    game_api::RenderFrameWriter writer;
    CHECK(pool.BeginExtraction(GENERATION_A, CONTENT, writer) == RenderFrameOffer::Closed);

    REQUIRE(pool.Reserve({}, SESSION));
    CHECK(pool.Reserve({}, SESSION) == false);
    CHECK(pool.GetLimits().Draws == game_api::MAX_RENDER_FRAME_DRAWS);
    CHECK(pool.IsDrained());
}

TEST_CASE("the writer copies records before each append returns", "[render-frame][writer]")
{
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION));
    game_api::RenderFrameWriter writer;
    REQUIRE(pool.BeginExtraction(GENERATION_A, CONTENT, writer) == RenderFrameOffer::Opened);
    CHECK(writer.ContentGeneration == CONTENT);
    CHECK(writer.Limits.Draws == game_api::MAX_RENDER_FRAME_DRAWS);

    game_api::RenderFrameCamera camera = MakeCamera(3);
    REQUIRE(writer.SetCamera(writer.SinkOrNull, writer.Token, &camera, sizeof(camera)) == Status::Ok);
    game_api::RenderFrameResource resource =
    {
        .Key = MESH_KEY,
        .Kind = static_cast<uint32>(game_api::RenderFrameResourceKind::Mesh),
    };
    uint32 first = game_api::RENDER_FRAME_NO_RESOURCE;
    REQUIRE(writer.AppendResources(writer.SinkOrNull, writer.Token, &resource, 1, sizeof(resource), &first) ==
            Status::Ok);
    CHECK(first == 0);
    game_api::RenderFrameDraw draw = MakeDraw(1, { .Mesh = first });
    REQUIRE(writer.AppendDraws(writer.SinkOrNull, writer.Token, &draw, 1, sizeof(draw)) == Status::Ok);
    game_api::RenderFrameLight light;
    light.SourceId = 9;
    REQUIRE(writer.AppendLights(writer.SinkOrNull, writer.Token, &light, 1, sizeof(light)) == Status::Ok);
    // Empty appends are valid and change nothing.
    REQUIRE(writer.AppendLights(writer.SinkOrNull, writer.Token, nullptr, 0, sizeof(light)) == Status::Ok);

    // The module may reuse its storage as soon as each append returns.
    camera.PositionWorld[0] = -1;
    draw.ObjectId = 0;
    light.SourceId = 0;
    resource.Key = 0;

    RenderFrameView frame;
    REQUIRE(pool.EndExtraction(Status::Ok, frame) == Status::Ok);
    CHECK(pool.GetState(frame.Ticket.Slot) == RenderFrameSlotState::Sealed);
    CHECK(frame.Identity == RenderFrameIdentity
    {
        .Session = SESSION,
        .ModuleGeneration = GENERATION_A,
        .ContentGeneration = CONTENT,
        .Sequence = 1,
    });
    REQUIRE(frame.CameraOrNull != nullptr);
    CHECK(frame.CameraOrNull->PositionWorld[0] == 3);
    REQUIRE(frame.DrawCount == 1);
    CHECK(frame.DrawsOrNull[0].ObjectId == 1);
    REQUIRE(frame.LightCount == 1);
    CHECK(frame.LightsOrNull[0].SourceId == 9);
    REQUIRE(frame.ResourceCount == 1);
    CHECK(frame.ResourcesOrNull[0].Key == MESH_KEY);
    CHECK(frame.PayloadBytes == sizeof(camera) + sizeof(resource) + sizeof(draw) + sizeof(light));

    // The writer closed on return: a retained copy reaches nothing and changes nothing.
    CHECK(writer.AppendDraws(writer.SinkOrNull, writer.Token, &draw, 1, sizeof(draw)) == Status::StaleRevision);
    CHECK(writer.SetCamera(writer.SinkOrNull, writer.Token, &camera, sizeof(camera)) == Status::StaleRevision);
    RenderFrameView after;
    REQUIRE(pool.GetView(frame.Ticket, after));
    CHECK(after.DrawCount == 1);
    CHECK(after.CameraOrNull->PositionWorld[0] == 3);
}

TEST_CASE("a writer call with a foreign token or sink touches nothing", "[render-frame][writer]")
{
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION));
    game_api::RenderFrameWriter writer;
    REQUIRE(pool.BeginExtraction(GENERATION_A, CONTENT, writer) == RenderFrameOffer::Opened);
    const game_api::RenderFrameDraw draw = MakeDraw(1, {});
    CHECK(writer.AppendDraws(writer.SinkOrNull, writer.Token + 1, &draw, 1, sizeof(draw)) == Status::StaleRevision);
    CHECK(writer.AppendDraws(nullptr, writer.Token, &draw, 1, sizeof(draw)) == Status::StaleRevision);
    game_api::RenderFrameSink detached;
    CHECK(writer.AppendDraws(&detached, writer.Token, &draw, 1, sizeof(draw)) == Status::StaleRevision);

    // A stale call is not the module's error: the open writer still works.
    const game_api::RenderFrameCamera camera = MakeCamera(1);
    REQUIRE(writer.SetCamera(writer.SinkOrNull, writer.Token, &camera, sizeof(camera)) == Status::Ok);
    RenderFrameView frame;
    REQUIRE(pool.EndExtraction(Status::Ok, frame) == Status::Ok);
    CHECK(frame.DrawCount == 0);
}

TEST_CASE("the first writer failure is latched and discards the snapshot", "[render-frame][writer]")
{
    RenderFramePool pool;
    REQUIRE(pool.Reserve(MakeSmallLimits(), SESSION));
    Status status = Status::Ok;
    RenderFrameView frame;

    SECTION("a draw count over the profile limit names the limit")
    {
        REQUIRE(Offer(pool,
                      GENERATION_A,
                      {
                          .Draws = SMALL_DRAW_LIMIT + 1,
                      },
                      status,
                      frame) == RenderFrameOffer::Opened);
        CHECK(status == Status::OutOfRange);
        const RenderFrameRejection& rejection = pool.GetLastRejection();
        CHECK(rejection.Status == Status::OutOfRange);
        CHECK(rejection.Limit == RenderFrameLimitKind::Draws);
        CHECK(rejection.Requested == SMALL_DRAW_LIMIT + 1);
        CHECK(rejection.Allowed == SMALL_DRAW_LIMIT);
        CHECK(rejection.Identity.Sequence == 1);
    }
    SECTION("a record size from another ABI is incompatible")
    {
        REQUIRE(Offer(pool,
                      GENERATION_A,
                      {
                          .ShouldMismatchDrawSize = true,
                      },
                      status,
                      frame) == RenderFrameOffer::Opened);
        CHECK(status == Status::IncompatibleAbi);
        CHECK(pool.GetLastRejection().Requested == sizeof(game_api::RenderFrameDraw) - 1);
    }
    SECTION("a snapshot without a camera is incomplete")
    {
        REQUIRE(Offer(pool, GENERATION_A, { .ShouldSetCamera = false }, status, frame) == RenderFrameOffer::Opened);
        CHECK(status == Status::InvalidArgument);
        CHECK(pool.GetLastRejection().Limit == RenderFrameLimitKind::Cameras);
    }
    SECTION("the module's own failure discards what it appended")
    {
        REQUIRE(Offer(pool, GENERATION_A, { .Returned = Status::NotPrepared }, status, frame) ==
                RenderFrameOffer::Opened);
        CHECK(status == Status::NotPrepared);
    }
    // Every rejection relinquishes the slot; nothing becomes the last accepted drawable.
    CHECK(pool.IsDrained());
    CHECK(pool.GetOccupancy().PayloadBytes == 0);
    CHECK(pool.GetLastAccepted() == RenderFrameIdentity{});
}

TEST_CASE("later writer calls return the latched failure", "[render-frame][writer]")
{
    RenderFramePool pool;
    REQUIRE(pool.Reserve(MakeSmallLimits(), SESSION));
    game_api::RenderFrameWriter writer;
    REQUIRE(pool.BeginExtraction(GENERATION_A, CONTENT, writer) == RenderFrameOffer::Opened);
    const game_api::RenderFrameDraw draw = MakeDraw(1, {});
    CHECK(writer.AppendDraws(writer.SinkOrNull, writer.Token, nullptr, 1, sizeof(draw)) == Status::InvalidArgument);
    CHECK(writer.AppendDraws(writer.SinkOrNull, writer.Token, &draw, 1, sizeof(draw)) == Status::InvalidArgument);
    const game_api::RenderFrameCamera camera = MakeCamera(1);
    CHECK(writer.SetCamera(writer.SinkOrNull, writer.Token, &camera, sizeof(camera)) == Status::InvalidArgument);
    RenderFrameView frame;
    CHECK(pool.EndExtraction(Status::Ok, frame) == Status::InvalidArgument);
    CHECK(pool.IsDrained());
}

TEST_CASE("the payload limit counts every record table", "[render-frame][writer]")
{
    game_api::RenderFrameLimits limits;
    // Room for the camera, two resources and one draw, but not a second draw.
    limits.PayloadBytes = sizeof(game_api::RenderFrameCamera) + (2 * sizeof(game_api::RenderFrameResource)) +
                          sizeof(game_api::RenderFrameDraw);
    RenderFramePool pool;
    REQUIRE(pool.Reserve(limits, SESSION));
    Status status = Status::Ok;
    RenderFrameView frame;
    REQUIRE(Offer(pool, GENERATION_A, { .Draws = 1 }, status, frame) == RenderFrameOffer::Opened);
    REQUIRE(status == Status::Ok);
    CHECK(frame.PayloadBytes == limits.PayloadBytes);
    REQUIRE(pool.DiscardSealed(frame.Ticket));

    REQUIRE(Offer(pool, GENERATION_A, { .Draws = 2 }, status, frame) == RenderFrameOffer::Opened);
    CHECK(status == Status::OutOfRange);
    CHECK(pool.GetLastRejection().Limit == RenderFrameLimitKind::PayloadBytes);
    CHECK(pool.GetLastRejection().Requested == limits.PayloadBytes + sizeof(game_api::RenderFrameDraw));
    CHECK(pool.GetLastRejection().Allowed == limits.PayloadBytes);
}

// ADR 0028, "Capacity and pacing acceptance": F0 displayed, F1 held in flight, F2 Ready, F3 deferred.
TEST_CASE("a stalled presenter defers extraction at capacity and recovers without reusing owned storage",
          "[render-frame][capacity]")
{
    LeaseLog leases;
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION, { .ContextOrNull = &leases, .ReleaseOrNull = &RecordLease }));

    // F0 is visible and its producer has completed.
    const RenderFrameView f0 = Admit(pool, { .Generation = GENERATION_A, .Marker = 0, .LeaseSet = 100 });
    REQUIRE(pool.CanSubmit());
    REQUIRE(pool.MarkSubmitted(f0.Ticket, MakeImage(1)));
    REQUIRE(pool.CompleteProducer(f0.Ticket) == RenderFrameNotice::Applied);
    REQUIRE(pool.AcknowledgePresentation(f0.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetLastPresented().Snapshot == f0.Identity);

    // F1 is submitted, and the test gate holds its presentation handoff.
    const RenderFrameView f1 = Admit(pool, { .Generation = GENERATION_A, .Marker = 1, .LeaseSet = 101 });
    REQUIRE(pool.MarkSubmitted(f1.Ticket, MakeImage(2)));
    CHECK(pool.GetOccupancy().Slots == 2);

    // F2 takes the last slot and waits Ready: the previous submission has no viewport decision.
    const RenderFrameView f2 = Admit(pool, { .Generation = GENERATION_A, .Marker = 2, .LeaseSet = 102 });
    CHECK(pool.CanSubmit() == false);
    CHECK(pool.MarkSubmitted(f2.Ticket, MakeImage(3)) == false);
    CHECK(pool.GetOccupancy().Slots == 3);
    CHECK(pool.GetOccupancy().LeaseSets == 3);

    // F3 is deferred before extraction: no slot, bytes or leases are taken.
    const RenderFrameOccupancy before = pool.GetOccupancy();
    game_api::RenderFrameWriter writer;
    writer.Token = 0;
    CHECK(pool.BeginExtraction(GENERATION_A, CONTENT, writer) == RenderFrameOffer::Deferred);
    CHECK(writer.Token == 0);
    CHECK(pool.GetLastDeferral() == RenderFrameDeferral::ReadyOccupied);
    CHECK(pool.GetOccupancy().Slots == before.Slots);
    CHECK(pool.GetOccupancy().PayloadBytes == before.PayloadBytes);
    CHECK(pool.GetLastPresented().Snapshot == f0.Identity);
    CHECK(GetMarker(pool, f0.Ticket) == 0);

    // Release the gate: F1 is composed, then F0's consumer return frees exactly one slot.
    REQUIRE(pool.CompleteProducer(f1.Ticket) == RenderFrameNotice::Applied);
    REQUIRE(pool.AcknowledgePresentation(f1.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetLastPresented().Snapshot == f1.Identity);
    // F0's return is held briefly after F1 appears: its slot stays occupied.
    CHECK(pool.GetState(f0.Ticket.Slot) == RenderFrameSlotState::Submitted);
    RenderFrameView f0View;
    REQUIRE(pool.GetView(f0.Ticket, f0View));
    const game_api::RenderFrameDraw* f0Draws = f0View.DrawsOrNull;
    REQUIRE(pool.ReturnConsumer(f0.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetState(f0.Ticket.Slot) == RenderFrameSlotState::Free);
    CHECK(IsPoisoned(f0Draws, sizeof(game_api::RenderFrameDraw)));
    REQUIRE(leases.Released.GetSize() == 1);
    CHECK(leases.Released[0] == 100);

    // Resume: F2 submits, and a fresh extraction uses only the freed slot.
    REQUIRE(pool.CanSubmit());
    REQUIRE(pool.MarkSubmitted(f2.Ticket, MakeImage(3)));
    const RenderFrameView f4 = Admit(pool, { .Generation = GENERATION_A, .Marker = 4, .LeaseSet = 104 });
    CHECK(f4.Ticket.Slot == f0.Ticket.Slot);
    CHECK(f4.Ticket.Incarnation != f0.Ticket.Incarnation);
    CHECK(GetMarker(pool, f1.Ticket) == 1);
    CHECK(GetMarker(pool, f2.Ticket) == 2);

    REQUIRE(pool.CompleteProducer(f2.Ticket) == RenderFrameNotice::Applied);
    REQUIRE(pool.AcknowledgePresentation(f2.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetLastPresented().Snapshot == f2.Identity);
    REQUIRE(pool.ReturnConsumer(f1.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetState(f1.Ticket.Slot) == RenderFrameSlotState::Free);

    const RenderFrameOccupancy& peak = pool.GetPeakOccupancy();
    CHECK(peak.Slots == RENDER_FRAME_SLOT_COUNT);
    CHECK(peak.LeaseSets == RENDER_FRAME_SLOT_COUNT);
    CHECK(pool.GetDeferredCount() == 1);
}

TEST_CASE("prompt completion never defers the same inputs", "[render-frame][capacity]")
{
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION));
    RenderFrameTicket displayed;
    for (uint64 frame = 1; frame <= uint64{2} * RENDER_FRAME_SLOT_COUNT; ++frame)
    {
        CAPTURE(frame);
        const RenderFrameView next =
            Admit(pool, { .Generation = GENERATION_A, .Marker = static_cast<float32>(frame), .LeaseSet = frame });
        REQUIRE(pool.MarkSubmitted(next.Ticket, MakeImage(frame)));
        REQUIRE(pool.CompleteProducer(next.Ticket) == RenderFrameNotice::Applied);
        REQUIRE(pool.AcknowledgePresentation(next.Ticket) == RenderFrameNotice::Applied);
        if (displayed.Slot != RENDER_FRAME_NO_SLOT)
        {
            REQUIRE(pool.ReturnConsumer(displayed) == RenderFrameNotice::Applied);
        }
        displayed = next.Ticket;
    }
    CHECK(pool.GetDeferredCount() == 0);
    CHECK(pool.GetPeakOccupancy().Slots == 2);
}

// ADR 0028, "Reload acceptance trace": A1 shown while B is pending, rejected and corrected, then B2 shown
// before A1's late consumer return.
TEST_CASE("reload keeps A's image through B's rejection and retires A only by its own return", "[render-frame][reload]")
{
    LeaseLog leases;
    RenderFramePool pool;
    REQUIRE(pool.Reserve(MakeSmallLimits(), SESSION, { .ContextOrNull = &leases, .ReleaseOrNull = &RecordLease }));

    // A0 was presented before the trace.
    const RenderFrameView a0 = Admit(pool, { .Generation = GENERATION_A, .Marker = 10, .LeaseSet = 200 });
    REQUIRE(pool.MarkSubmitted(a0.Ticket, MakeImage(1)));
    REQUIRE(pool.CompleteProducer(a0.Ticket) == RenderFrameNotice::Applied);
    REQUIRE(pool.AcknowledgePresentation(a0.Ticket) == RenderFrameNotice::Applied);

    // A1 submitted, then reload stages B.
    const RenderFrameView a1 = Admit(pool, { .Generation = GENERATION_A, .Marker = 11, .LeaseSet = 201 });
    REQUIRE(pool.MarkSubmitted(a1.Ticket, MakeImage(2)));
    CHECK(pool.GetLastAccepted() == a1.Identity);
    CHECK(pool.GetLastPresented().Snapshot == a0.Identity);

    // A1 is composed during staging; A0's final use and matching return reclaim its slot.
    REQUIRE(pool.CompleteProducer(a1.Ticket) == RenderFrameNotice::Applied);
    REQUIRE(pool.AcknowledgePresentation(a1.Ticket) == RenderFrameNotice::Applied);
    REQUIRE(pool.ReturnConsumer(a0.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetLastPresented().Snapshot == a1.Identity);

    // B commits. Its first drawable is pending: nothing of B is published.
    CHECK(pool.RevokeModule(GENERATION_B) == false);
    CHECK(pool.GetLastAccepted() == a1.Identity);

    // B offers an oversized snapshot: the writer rejects and relinquishes the slot.
    Status status = Status::Ok;
    RenderFrameView rejected;
    REQUIRE(Offer(pool, GENERATION_B, { .Marker = 20, .Draws = SMALL_DRAW_LIMIT + 1 }, status, rejected) ==
            RenderFrameOffer::Opened);
    CHECK(status == Status::OutOfRange);
    CHECK(pool.GetLastRejection().Identity.ModuleGeneration == GENERATION_B);
    CHECK(pool.GetLastAccepted() == a1.Identity);
    CHECK(pool.GetLastPresented().Snapshot == a1.Identity);
    CHECK(pool.GetOccupancy().Slots == 1);

    // B also names an unavailable resource: the admitter rejects after its own release.
    RenderFrameView unresolved;
    REQUIRE(Offer(pool, GENERATION_B, { .Marker = 21 }, status, unresolved) == RenderFrameOffer::Opened);
    REQUIRE(status == Status::Ok);
    REQUIRE(pool.DiscardSealed(unresolved.Ticket));
    CHECK(pool.GetLastAccepted() == a1.Identity);

    // The corrected B snapshot is accepted and submitted; A1 stays visible until B2 is composed.
    const RenderFrameView b2 = Admit(pool, { .Generation = GENERATION_B, .Marker = 22, .LeaseSet = 202 });
    CHECK(b2.Identity.Sequence > unresolved.Identity.Sequence);
    REQUIRE(pool.MarkSubmitted(b2.Ticket, MakeImage(3)));
    CHECK(pool.GetLastAccepted() == b2.Identity);
    CHECK(pool.GetLastPresented().Snapshot == a1.Identity);
    REQUIRE(pool.CompleteProducer(b2.Ticket) == RenderFrameNotice::Applied);
    REQUIRE(pool.AcknowledgePresentation(b2.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetLastPresented().Snapshot == b2.Identity);
    CHECK(pool.GetLastPresented().Frame.FrameSequence == 3);
    CHECK(pool.GetState(a1.Ticket.Slot) == RenderFrameSlotState::Submitted);

    // The late matching return for A1 retires A1's slot and leases only.
    REQUIRE(pool.ReturnConsumer(a1.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetState(a1.Ticket.Slot) == RenderFrameSlotState::Free);
    CHECK(pool.GetLastAccepted() == b2.Identity);
    CHECK(pool.GetLastPresented().Snapshot == b2.Identity);
    CHECK(GetMarker(pool, b2.Ticket) == 22);
    REQUIRE(leases.Released.GetSize() == 2);
    CHECK(leases.Released[1] == 201);
    CHECK(leases.Identities[1] == a1.Identity);

    // A duplicate A1 release after its slot is reused cannot touch the new occupant.
    const RenderFrameView b3 = Admit(pool, { .Generation = GENERATION_B, .Marker = 23, .LeaseSet = 203 });
    REQUIRE(b3.Ticket.Slot == a1.Ticket.Slot);
    CHECK(pool.ReturnConsumer(a1.Ticket) == RenderFrameNotice::Stale);
    CHECK(pool.CompleteProducer(a1.Ticket) == RenderFrameNotice::Stale);
    CHECK(pool.GetState(b3.Ticket.Slot) == RenderFrameSlotState::Ready);
    CHECK(GetMarker(pool, b3.Ticket) == 23);
    CHECK(leases.Released.GetSize() == 2);
}

TEST_CASE("reload commit discards the older generation's unsubmitted snapshot", "[render-frame][reload]")
{
    LeaseLog leases;
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION, { .ContextOrNull = &leases, .ReleaseOrNull = &RecordLease }));
    const RenderFrameView a1 = Admit(pool, { .Generation = GENERATION_A, .Marker = 1, .LeaseSet = 300 });
    REQUIRE(pool.MarkSubmitted(a1.Ticket, MakeImage(1)));
    const RenderFrameView a2 = Admit(pool, { .Generation = GENERATION_A, .Marker = 2, .LeaseSet = 301 });

    CHECK(pool.RevokeModule(GENERATION_B));
    CHECK(pool.GetState(a2.Ticket.Slot) == RenderFrameSlotState::Free);
    // The submitted A frame finishes its handoff.
    CHECK(pool.GetState(a1.Ticket.Slot) == RenderFrameSlotState::Submitted);
    REQUIRE(leases.Released.GetSize() == 1);
    CHECK(leases.Released[0] == 301);
    // The accepted identity is history; it does not retreat when the snapshot leaves.
    CHECK(pool.GetLastAccepted() == a2.Identity);
}

TEST_CASE("notifications apply once and only to their own incarnation", "[render-frame][notice]")
{
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION));
    const RenderFrameView frame = Admit(pool, { .Generation = GENERATION_A, .Marker = 1, .LeaseSet = 1 });
    // Nothing submitted yet.
    CHECK(pool.CompleteProducer(frame.Ticket) == RenderFrameNotice::Stale);
    CHECK(pool.AcknowledgePresentation(frame.Ticket) == RenderFrameNotice::Stale);
    REQUIRE(pool.MarkSubmitted(frame.Ticket, MakeImage(1)));
    CHECK(pool.MarkSubmitted(frame.Ticket, MakeImage(2)) == false);

    const RenderFrameTicket wrong = { .Slot = frame.Ticket.Slot, .Incarnation = frame.Ticket.Incarnation + 1 };
    CHECK(pool.CompleteProducer(wrong) == RenderFrameNotice::Stale);
    CHECK(pool.ReturnConsumer({ .Slot = RENDER_FRAME_SLOT_COUNT, .Incarnation = 1 }) == RenderFrameNotice::Stale);

    REQUIRE(pool.CompleteProducer(frame.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.CompleteProducer(frame.Ticket) == RenderFrameNotice::Duplicate);
    REQUIRE(pool.AcknowledgePresentation(frame.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.AcknowledgePresentation(frame.Ticket) == RenderFrameNotice::Duplicate);
    CHECK(pool.DiscardPresentation(frame.Ticket) == RenderFrameNotice::Duplicate);
    REQUIRE(pool.ReturnConsumer(frame.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.ReturnConsumer(frame.Ticket) == RenderFrameNotice::Stale);
    CHECK(pool.IsDrained());
}

TEST_CASE("a discarded image releases without advancing the presented frame", "[render-frame][notice]")
{
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION));
    const RenderFrameView frame = Admit(pool, { .Generation = GENERATION_A, .Marker = 1, .LeaseSet = 1 });
    REQUIRE(pool.MarkSubmitted(frame.Ticket, MakeImage(1)));
    // The consumer returns without presenting: that is also the terminal discard.
    REQUIRE(pool.ReturnConsumer(frame.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.GetLastPresented().IsValid == false);
    CHECK(pool.AcknowledgePresentation(frame.Ticket) == RenderFrameNotice::Stale);
    // The producer still owns the GPU work until it completes.
    CHECK(pool.GetState(frame.Ticket.Slot) == RenderFrameSlotState::Submitted);
    REQUIRE(pool.CompleteProducer(frame.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.IsDrained());

    // A later image may be submitted after a terminal discard.
    const RenderFrameView next = Admit(pool, { .Generation = GENERATION_A, .Marker = 2, .LeaseSet = 2 });
    CHECK(pool.CanSubmit());
    CHECK(pool.MarkSubmitted(next.Ticket, MakeImage(1)) == false); // Frame sequences never repeat.
    CHECK(pool.MarkSubmitted(next.Ticket, MakeImage(2)));
}

TEST_CASE("Stop closes admission and drains only through notifications", "[render-frame][stop]")
{
    LeaseLog leases;
    RenderFramePool pool;
    REQUIRE(pool.Reserve({}, SESSION, { .ContextOrNull = &leases, .ReleaseOrNull = &RecordLease }));
    const RenderFrameView shown = Admit(pool, { .Generation = GENERATION_A, .Marker = 1, .LeaseSet = 400 });
    REQUIRE(pool.MarkSubmitted(shown.Ticket, MakeImage(1)));
    REQUIRE(pool.AcknowledgePresentation(shown.Ticket) == RenderFrameNotice::Applied);
    const RenderFrameView ready = Admit(pool, { .Generation = GENERATION_A, .Marker = 2, .LeaseSet = 401 });

    // Stop during the stall: unsubmitted work is discarded, the shown image is not reclaimed.
    pool.CloseAdmission();
    CHECK(pool.GetState(ready.Ticket.Slot) == RenderFrameSlotState::Free);
    CHECK(pool.GetState(shown.Ticket.Slot) == RenderFrameSlotState::Submitted);
    CHECK(pool.CanSubmit() == false);
    game_api::RenderFrameWriter writer;
    CHECK(pool.BeginExtraction(GENERATION_A, CONTENT, writer) == RenderFrameOffer::Closed);
    CHECK(pool.IsDrained() == false);

    REQUIRE(pool.ReturnConsumer(shown.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.IsDrained() == false);
    REQUIRE(pool.CompleteProducer(shown.Ticket) == RenderFrameNotice::Applied);
    CHECK(pool.IsDrained());
    REQUIRE(leases.Released.GetSize() == 2);
    CHECK(leases.Released[0] == 401);
    CHECK(leases.Released[1] == 400);
}

TEST_CASE("releasing the pool returns every lease set still held", "[render-frame][stop]")
{
    LeaseLog leases;
    {
        RenderFramePool pool;
        REQUIRE(pool.Reserve({}, SESSION, { .ContextOrNull = &leases, .ReleaseOrNull = &RecordLease }));
        const RenderFrameView submitted = Admit(pool, { .Generation = GENERATION_A, .Marker = 1, .LeaseSet = 500 });
        REQUIRE(pool.MarkSubmitted(submitted.Ticket, MakeImage(1)));
        static_cast<void>(Admit(pool, { .Generation = GENERATION_A, .Marker = 2, .LeaseSet = 501 }));
    }
    CHECK(leases.Released.GetSize() == 2);
}
} // namespace ludus::runtime::game_host::tests
