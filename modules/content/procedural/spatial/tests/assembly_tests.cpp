#include <ludus/content/procedural/spatial/chassis_assembly.h>
#include <ludus/content/procedural/spatial/socket_assembly.h>
#include <ludus/content/procedural/spatial/wardrobe_assembly.h>

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

namespace
{
using namespace ludus::content::procedural;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::math::Quaternion;
using ludus::foundation::math::TryFromAxisAngle;
using ludus::foundation::math::Vector3;
using ludus::foundation::math::Vector3d;

constexpr uint64 RIG_AQUATIC = 1ULL << 0;
constexpr uint64 RIG_HUMAN = 1ULL << 1;
constexpr uint64 MAT_CLOTH = 1ULL << 0;
constexpr uint64 MAT_PLATE = 1ULL << 1;
constexpr uint32 SOCKET_TYPE_TORSO = 10;
constexpr uint32 SOCKET_TYPE_HARNESS = 11;
constexpr uint32 SOCKET_TYPE_CREST = 12;
constexpr uint32 SOCKET_TYPE_WHEEL = 20;
constexpr uint32 SOCKET_TYPE_FRAME = 21;
constexpr uint32 SOCKET_TYPE_TRIM = 22;

struct SocketSpec final
{
    uint32 Id = 0;
    uint32 TypeId = 0;
    Vector3 Position{};
    float64 Radius = 0.0;
    uint64 Mask = 0;
};

SocketDescriptor MakeSocket(const SocketSpec& spec)
{
    SocketDescriptor socket;
    socket.SocketId = spec.Id;
    socket.TypeId = spec.TypeId;
    socket.LocalFrame.Translation = spec.Position;
    socket.AllowedRange.MinimumOffset = {-0.2F, -0.2F, -0.2F};
    socket.AllowedRange.MaximumOffset = {0.2F, 0.2F, 0.2F};
    socket.AllowedRange.MaxAngleRadians = 1.0;
    socket.ClearanceRadiusMetres = spec.Radius;
    socket.CompatibilityMask = spec.Mask;
    return socket;
}

WardrobeCatalog MakeTwoOutfitCatalog(bool isPartsReversed)
{
    WardrobeCatalog catalog;
    catalog.RigCompatibilityMask = RIG_AQUATIC;
    catalog.FallbackChoiceId = 1;

    REQUIRE(catalog.Sockets.TryAdd(MakeSocket({100, SOCKET_TYPE_TORSO, {0.0F, 0.0F, 0.0F}, 0.1, RIG_AQUATIC})));
    REQUIRE(catalog.Sockets.TryAdd(MakeSocket({101, SOCKET_TYPE_HARNESS, {0.0F, 0.25F, 0.0F}, 0.08, RIG_AQUATIC})));
    REQUIRE(catalog.Sockets.TryAdd(MakeSocket({102, SOCKET_TYPE_CREST, {0.0F, 0.50F, 0.0F}, 0.06, RIG_AQUATIC})));

    WardrobeTexture sharedAlbedo;
    sharedAlbedo.TextureId = 1;
    sharedAlbedo.ByteSize = 65536;
    sharedAlbedo.Width = 256;
    sharedAlbedo.Height = 256;
    WardrobeTexture crestAlbedo;
    crestAlbedo.TextureId = 2;
    crestAlbedo.ByteSize = 131072;
    crestAlbedo.Width = 512;
    crestAlbedo.Height = 256;
    REQUIRE(catalog.Textures.TryAdd(sharedAlbedo));
    REQUIRE(catalog.Textures.TryAdd(crestAlbedo));

    WardrobeMaterial slateShared;
    slateShared.MaterialId = 10;
    REQUIRE(slateShared.Name.Set("slate-shared"));
    slateShared.ColorRgba = 0x4A6B82FFU;
    slateShared.CompatibilityMask = MAT_CLOTH | MAT_PLATE;
    slateShared.TextureCount = 1;
    slateShared.TextureIds[0] = 1;

    WardrobeMaterial amberOverride;
    amberOverride.MaterialId = 20;
    REQUIRE(amberOverride.Name.Set("amber-override"));
    amberOverride.ColorRgba = 0xD89A3CFFU;
    amberOverride.CompatibilityMask = MAT_CLOTH | MAT_PLATE;
    amberOverride.TextureCount = 2;
    amberOverride.TextureIds[0] = 1;
    amberOverride.TextureIds[1] = 2;

    WardrobeMaterial plateOnly;
    plateOnly.MaterialId = 30;
    REQUIRE(plateOnly.Name.Set("steel-plate"));
    plateOnly.ColorRgba = 0x9CA4ACFFU;
    plateOnly.CompatibilityMask = MAT_PLATE;
    plateOnly.TextureCount = 1;
    plateOnly.TextureIds[0] = 1;

    REQUIRE(catalog.Materials.TryAdd(slateShared));
    REQUIRE(catalog.Materials.TryAdd(amberOverride));
    REQUIRE(catalog.Materials.TryAdd(plateOnly));

    WardrobePart torsoLight;
    torsoLight.PartId = 1001;
    REQUIRE(torsoLight.Name.Set("torso-light"));
    torsoLight.SlotId = 1;
    torsoLight.SocketId = 100;
    torsoLight.SocketTypeId = SOCKET_TYPE_TORSO;
    torsoLight.MeshId = 5001;
    torsoLight.VertexCount = 420;
    torsoLight.GeometryBytes = 20160;
    torsoLight.RigCompatibilityMask = RIG_AQUATIC;
    torsoLight.MaterialCompatibilityMask = MAT_CLOTH;
    torsoLight.DefaultMaterialId = 10;
    torsoLight.ClearanceRadiusMetres = 0.08;

    WardrobePart torsoHeavy;
    torsoHeavy.PartId = 1002;
    REQUIRE(torsoHeavy.Name.Set("torso-heavy"));
    torsoHeavy.SlotId = 1;
    torsoHeavy.SocketId = 100;
    torsoHeavy.SocketTypeId = SOCKET_TYPE_TORSO;
    torsoHeavy.MeshId = 5002;
    torsoHeavy.VertexCount = 960;
    torsoHeavy.GeometryBytes = 46080;
    torsoHeavy.RigCompatibilityMask = RIG_AQUATIC;
    torsoHeavy.MaterialCompatibilityMask = MAT_CLOTH | MAT_PLATE;
    torsoHeavy.DefaultMaterialId = 10;
    torsoHeavy.ClearanceRadiusMetres = 0.08;

    WardrobePart harnessShared;
    harnessShared.PartId = 2001;
    REQUIRE(harnessShared.Name.Set("harness-core"));
    harnessShared.SlotId = 2;
    harnessShared.SocketId = 101;
    harnessShared.SocketTypeId = SOCKET_TYPE_HARNESS;
    harnessShared.MeshId = 6001;
    harnessShared.VertexCount = 310;
    harnessShared.GeometryBytes = 14880;
    harnessShared.RigCompatibilityMask = RIG_AQUATIC;
    harnessShared.MaterialCompatibilityMask = MAT_CLOTH;
    harnessShared.DefaultMaterialId = 10;
    harnessShared.ClearanceRadiusMetres = 0.06;

    WardrobePart crestFin;
    crestFin.PartId = 3001;
    REQUIRE(crestFin.Name.Set("crest-fin"));
    crestFin.SlotId = 3;
    crestFin.SocketId = 102;
    crestFin.SocketTypeId = SOCKET_TYPE_CREST;
    crestFin.MeshId = 7001;
    crestFin.VertexCount = 240;
    crestFin.GeometryBytes = 11520;
    crestFin.RigCompatibilityMask = RIG_AQUATIC;
    crestFin.MaterialCompatibilityMask = MAT_CLOTH | MAT_PLATE;
    crestFin.DefaultMaterialId = 10;
    crestFin.ClearanceRadiusMetres = 0.05;

    if (isPartsReversed == true)
    {
        REQUIRE(catalog.Parts.TryAdd(crestFin));
        REQUIRE(catalog.Parts.TryAdd(harnessShared));
        REQUIRE(catalog.Parts.TryAdd(torsoHeavy));
        REQUIRE(catalog.Parts.TryAdd(torsoLight));
    }
    else
    {
        REQUIRE(catalog.Parts.TryAdd(torsoLight));
        REQUIRE(catalog.Parts.TryAdd(torsoHeavy));
        REQUIRE(catalog.Parts.TryAdd(harnessShared));
        REQUIRE(catalog.Parts.TryAdd(crestFin));
    }

    // One player choice selects multiple internal slots and reuses part 2001 across both outfits.
    OutfitChoice coastal;
    coastal.ChoiceId = 1;
    REQUIRE(coastal.Name.Set("coastal-scout"));
    coastal.SharedMaterialId = 10;
    coastal.RequiredRigMask = RIG_AQUATIC;
    REQUIRE(coastal.Slots.TryAdd({1, 1001, 0}));
    REQUIRE(coastal.Slots.TryAdd({2, 2001, 0}));

    OutfitChoice deepSea;
    deepSea.ChoiceId = 2;
    REQUIRE(deepSea.Name.Set("deep-sea-guard"));
    deepSea.SharedMaterialId = 10;
    deepSea.RequiredRigMask = RIG_AQUATIC;
    REQUIRE(deepSea.Slots.TryAdd({3, 3001, 20}));
    REQUIRE(deepSea.Slots.TryAdd({2, 2001, 20}));
    REQUIRE(deepSea.Slots.TryAdd({1, 1002, 0}));

    const bool isCoastalAdded = catalog.Outfits.TryAdd(std::move(coastal));
    const bool isDeepSeaAdded = catalog.Outfits.TryAdd(std::move(deepSea));
    REQUIRE(isCoastalAdded == true);
    REQUIRE(isDeepSeaAdded == true);
    return catalog;
}

ChassisFamilySpec MakeRoverChassis()
{
    ChassisFamilySpec spec;
    spec.FamilyId = 77;
    spec.MinWheelbaseMetres = 1.8;
    spec.MaxWheelbaseMetres = 3.0;
    spec.MinGroundClearanceMetres = 0.25;
    spec.FrameHeightMetres = 0.55;

    REQUIRE(spec.Sockets.TryAdd(MakeSocket({1, SOCKET_TYPE_FRAME, {0.0F, 0.55F, 0.0F}, 0.1, RIG_AQUATIC})));
    REQUIRE(spec.Sockets.TryAdd(MakeSocket({2, SOCKET_TYPE_WHEEL, {-0.8F, 0.35F, 1.1F}, 0.35, RIG_AQUATIC})));
    REQUIRE(spec.Sockets.TryAdd(MakeSocket({3, SOCKET_TYPE_WHEEL, {0.8F, 0.35F, 1.1F}, 0.35, RIG_AQUATIC})));
    REQUIRE(spec.Sockets.TryAdd(MakeSocket({4, SOCKET_TYPE_WHEEL, {-0.8F, 0.35F, -1.1F}, 0.35, RIG_AQUATIC})));
    REQUIRE(spec.Sockets.TryAdd(MakeSocket({5, SOCKET_TYPE_WHEEL, {0.8F, 0.35F, -1.1F}, 0.35, RIG_AQUATIC})));
    REQUIRE(spec.Sockets.TryAdd(MakeSocket({6, SOCKET_TYPE_TRIM, {0.0F, 1.1F, 0.0F}, 0.1, RIG_AQUATIC})));

    REQUIRE(spec.Axles.TryAdd({1, 2, 3, 1.2, 2.0, 0.25, 0.5}));
    REQUIRE(spec.Axles.TryAdd({2, 4, 5, 1.2, 2.0, 0.25, 0.5}));

    ChassisPartDescriptor frame;
    frame.PartId = 10;
    REQUIRE(frame.Name.Set("frame-core"));
    frame.Kind = ChassisPartKind::Frame;
    frame.SocketId = 1;
    frame.SocketTypeId = SOCKET_TYPE_FRAME;
    frame.VisualMeshId = 100;
    frame.VisualMaterialId = 200;
    frame.Mass = {200.0, {0.0, 0.0, 0.0}, {40.0, 60.0, 50.0}};
    frame.SweepRadiusMetres = 0.25;
    frame.CompatibilityMask = RIG_AQUATIC;

    struct WheelSpec final
    {
        uint32 PartId = 0;
        uint32 SocketId = 0;
        ChassisPartKind Kind = ChassisPartKind::Wheel;
    };

    auto makeWheel = [](const WheelSpec& wheelSpec) {
        ChassisPartDescriptor wheel;
        wheel.PartId = wheelSpec.PartId;
        (void)wheel.Name.Set("wheel");
        wheel.Kind = wheelSpec.Kind;
        wheel.SocketId = wheelSpec.SocketId;
        wheel.SocketTypeId = SOCKET_TYPE_WHEEL;
        wheel.VisualMeshId = 101;
        wheel.VisualMaterialId = 201;
        wheel.Mass = {20.0, {0.0, 0.0, 0.0}, {1.2, 2.0, 1.2}};
        wheel.WheelRadiusMetres = 0.35;
        wheel.SuspensionTravelMetres = 0.18;
        wheel.MaxSteerAngleRadians = wheelSpec.Kind == ChassisPartKind::SteeringWheel ? 0.5 : 0.0;
        wheel.SweepRadiusMetres = 0.36;
        wheel.CompatibilityMask = RIG_AQUATIC;
        return wheel;
    };

    ChassisPartDescriptor trim;
    trim.PartId = 30;
    REQUIRE(trim.Name.Set("roof-beacon"));
    trim.Kind = ChassisPartKind::Decorative;
    trim.SocketId = 6;
    trim.SocketTypeId = SOCKET_TYPE_TRIM;
    trim.VisualMeshId = 102;
    trim.VisualMaterialId = 202;
    trim.Mass = {5.0, {0.0, 0.1, 0.0}, {0.2, 0.2, 0.2}};
    trim.SweepRadiusMetres = 0.12;
    trim.CompatibilityMask = RIG_AQUATIC;

    REQUIRE(spec.Parts.TryAdd(frame));
    REQUIRE(spec.Parts.TryAdd(makeWheel({20, 2, ChassisPartKind::SteeringWheel})));
    REQUIRE(spec.Parts.TryAdd(makeWheel({21, 3, ChassisPartKind::SteeringWheel})));
    REQUIRE(spec.Parts.TryAdd(makeWheel({22, 4, ChassisPartKind::Wheel})));
    REQUIRE(spec.Parts.TryAdd(makeWheel({23, 5, ChassisPartKind::Wheel})));
    REQUIRE(spec.Parts.TryAdd(trim));
    return spec;
}
} // namespace

TEST_CASE("Socket layout validates order independence, masks, ranges and clearance", "[procedural][spatial]")
{
    const SocketDescriptor first = MakeSocket({1, SOCKET_TYPE_TORSO, {0.0F, 0.0F, 0.0F}, 0.1, RIG_AQUATIC});
    const SocketDescriptor second = MakeSocket({2, SOCKET_TYPE_HARNESS, {0.0F, 0.1F, 0.0F}, 0.1, RIG_AQUATIC});
    const SocketDescriptor socketsForward[2]{first, second};
    const SocketDescriptor socketsReversed[2]{second, first};

    PartSocketAttachment attachA{10, 1, SOCKET_TYPE_TORSO, {}, 0.08, RIG_AQUATIC};
    PartSocketAttachment attachB{11, 2, SOCKET_TYPE_HARNESS, {}, 0.08, RIG_AQUATIC};
    PartSocketAttachment overlap[2]{attachA, attachB};

    SocketDiagnostic diagA;
    SocketDiagnostic diagB;
    REQUIRE(TryValidateSocketAttachments({socketsForward, 2}, {overlap, 2}, true, diagA) == false);
    REQUIRE(TryValidateSocketAttachments({socketsReversed, 2}, {overlap, 2}, true, diagB) == false);
    CHECK(diagA.Issue == SocketIssue::ClearanceOverlap);
    CHECK(diagB.Issue == SocketIssue::ClearanceOverlap);
    CHECK(diagA.PartId == diagB.PartId);
    CHECK(diagA.OtherPartId == diagB.OtherPartId);

    overlap[1].CompatibilityMask = RIG_HUMAN;
    REQUIRE(TryValidateSocketAttachments({socketsForward, 2}, {overlap, 2}, false, diagA) == false);
    CHECK(diagA.Issue == SocketIssue::IncompatibleMask);

    overlap[1].CompatibilityMask = RIG_AQUATIC;
    overlap[1].LocalOffset.Translation.X = 0.5F;
    REQUIRE(TryValidateSocketAttachments({socketsForward, 2}, {overlap, 2}, false, diagA) == false);
    CHECK(diagA.Issue == SocketIssue::OutOfRangeOffset);
}

TEST_CASE("Wardrobe assembly is order-independent, caches geometry on recolour, and reports missing materials",
          "[procedural][spatial]")
{
    const WardrobeCatalog forward = MakeTwoOutfitCatalog(false);
    const WardrobeCatalog reversed = MakeTwoOutfitCatalog(true);
    MemoryGenerationCacheStore cache({64, usize{1} << 20U});

    ResolvedWardrobe resolvedForward;
    ResolvedWardrobe resolvedReversed;
    WardrobeDiagnostic diagnostic;
    WardrobeCookStats stats;
    REQUIRE(TryResolveWardrobeChoice(forward, 2, {}, cache, resolvedForward, diagnostic, &stats) ==
            GenerationStatus::Success);
    CHECK(stats.DidExecuteGeometry == true);
    CHECK(stats.DidExecuteBindings == true);
    REQUIRE(resolvedForward.Bindings.GetSize() == 3);
    CHECK(resolvedForward.Bindings[0].MaterialSource == MaterialSourceKind::InheritedShared);
    CHECK(resolvedForward.Bindings[1].IsSharedPart == true);
    CHECK(resolvedForward.Bindings[1].MaterialSource == MaterialSourceKind::ExplicitOverride);

    // Reordering catalog parts yields the exact same bindings and digests and hits both cached stages.
    REQUIRE(TryResolveWardrobeChoice(reversed, 2, {}, cache, resolvedReversed, diagnostic, &stats) ==
            GenerationStatus::Success);
    CHECK(stats.DidExecuteGeometry == false);
    CHECK(stats.DidExecuteBindings == false);
    CHECK(resolvedForward.GeometryDigest == resolvedReversed.GeometryDigest);
    CHECK(resolvedForward.BindingDigest == resolvedReversed.BindingDigest);
    CHECK(resolvedForward.ManifestDigest == resolvedReversed.ManifestDigest);

    // Recolouring a slot reuses the geometry stage (no new mesh cooked).
    const WardrobeOverride recolor[1]{{2, 10}};
    ResolvedWardrobe recolored;
    REQUIRE(TryResolveWardrobeChoice(forward, 2, {recolor, 1}, cache, recolored, diagnostic, &stats) ==
            GenerationStatus::Success);
    CHECK(stats.DidExecuteGeometry == false);
    CHECK(stats.DidExecuteBindings == true);
    CHECK(recolored.GeometryDigest == resolvedForward.GeometryDigest);
    CHECK(recolored.BindingDigest != resolvedForward.BindingDigest);

    // Cost evaluation highlights the most expensive outfit combination.
    ludus::foundation::Array<WardrobeCostSummary> costs;
    uint32 worstChoiceId = 0;
    REQUIRE(TryEvaluateAllOutfitCosts(forward, costs, worstChoiceId, diagnostic) == GenerationStatus::Success);
    REQUIRE(costs.GetSize() == 2);
    CHECK(worstChoiceId == 2);
    CHECK(costs[1].UniqueTextureBytes == 65536 + 131072);
    CHECK(costs[0].UniqueTextureBytes == 65536);

    // Broken material binding names slot, part, missing material and offers compatible repairs.
    const WardrobeOverride broken[1]{{2, 999}};
    ResolvedWardrobe rejected;
    REQUIRE(TryResolveWardrobeChoice(forward, 2, {broken, 1}, cache, rejected, diagnostic, nullptr) ==
            GenerationStatus::InvalidInput);
    CHECK(diagnostic.Kind == WardrobeIssueKind::MissingMaterial);
    CHECK(diagnostic.SlotId == 2);
    CHECK(diagnostic.PartId == 2001);
    CHECK(diagnostic.MaterialId == 999);
    REQUIRE(diagnostic.CompatibleMaterialCount >= 2);
    CHECK(diagnostic.CompatibleMaterials[0] == 10);
    CHECK(diagnostic.CompatibleMaterials[1] == 20);

    // Missing choice resolves through authored fallback when present, or errors explicitly without one.
    ResolvedWardrobe fallback;
    REQUIRE(TryResolveWardrobeChoice(forward, 404, {}, cache, fallback, diagnostic, nullptr) ==
            GenerationStatus::Success);
    CHECK(fallback.HasUsedFallback == true);
    CHECK(fallback.RequestedChoiceId == 404);
    CHECK(fallback.ChoiceId == 1);

    WardrobeCatalog noFallback = MakeTwoOutfitCatalog(false);
    noFallback.FallbackChoiceId = 0;
    REQUIRE(TryResolveWardrobeChoice(noFallback, 404, {}, cache, fallback, diagnostic, nullptr) ==
            GenerationStatus::InvalidInput);
    CHECK(diagnostic.Kind == WardrobeIssueKind::MissingChoice);

    // Binary round-trip preserves exact IDs, costs and digests.
    GenerationByteWriter writer;
    REQUIRE(TryWriteWardrobeBinary(resolvedForward, writer) == GenerationStatus::Success);
    ResolvedWardrobe loaded;
    REQUIRE(TryReadWardrobeBinary(writer.GetBytes(), loaded) == GenerationStatus::Success);
    CHECK(loaded.ManifestDigest == resolvedForward.ManifestDigest);
    CHECK(loaded.Cost.TotalUniqueBytes == resolvedForward.Cost.TotalUniqueBytes);
    REQUIRE(loaded.Bindings.GetSize() == resolvedForward.Bindings.GetSize());

    // Tampering with a binding field (PartId, MeshId, MaterialId) must be rejected without mutating outResolved.
    ludus::foundation::Array<uint8> tampered;
    const ludus::foundation::BorrowedView<const uint8> originalBytes = writer.GetBytes();
    REQUIRE(tampered.TryEnsureCapacity(originalBytes.GetSize()) == true);
    for (usize i = 0; i < originalBytes.GetSize(); ++i)
    {
        REQUIRE(tampered.TryAdd(originalBytes[i]) == true);
    }
    // Header (20B) + cost (48B) + 3 digests (96B) + binding count (4B) = offset 168; binding[0].PartId is at +4.
    const usize bindingStart = 20 + 48 + 3 * GENERATION_DIGEST_BYTES + 4;
    const GenerationDigest previousLoadedDigest = loaded.ManifestDigest;
    tampered[bindingStart + 4] ^= 0x01U;
    REQUIRE(TryReadWardrobeBinary({tampered.GetData(), tampered.GetSize()}, loaded) == GenerationStatus::InvalidInput);
    CHECK(loaded.ManifestDigest == previousLoadedDigest);

    // Invalid borrowed override view {nullptr, 1} returns InvalidInput cleanly instead of asserting.
    const ludus::foundation::BorrowedView<const WardrobeOverride> invalidOverrides(nullptr, 1);
    REQUIRE(TryResolveWardrobeChoice(forward, 2, invalidOverrides, cache, rejected, diagnostic, nullptr) ==
            GenerationStatus::InvalidInput);

    // Changing a referenced socket's LocalFrame invalidates geometry cache and changes digests.
    WardrobeCatalog movedSocket = MakeTwoOutfitCatalog(false);
    movedSocket.Sockets[1].LocalFrame.Translation.Y += 0.05F;
    ResolvedWardrobe movedResolved;
    REQUIRE(TryResolveWardrobeChoice(movedSocket, 2, {}, cache, movedResolved, diagnostic, &stats) ==
            GenerationStatus::Success);
    CHECK(stats.DidExecuteGeometry == true);
    CHECK(movedResolved.GeometryDigest != resolvedForward.GeometryDigest);
    CHECK(movedResolved.ManifestDigest != resolvedForward.ManifestDigest);
}

TEST_CASE("Chassis assembly validates clearance, aggregates physics and ignores decorative edits",
          "[procedural][spatial]")
{
    const ChassisFamilySpec base = MakeRoverChassis();
    CookedChassisAssembly assembled;
    ChassisDiagnostic diagnostic;
    REQUIRE(TryAssembleChassis(base, assembled, diagnostic) == GenerationStatus::Success);
    CHECK(assembled.WheelbaseMetres == Catch::Approx(2.2));
    CHECK(assembled.MinGroundClearanceMetres == Catch::Approx(0.37));
    CHECK(assembled.Physics.TotalMassKg == Catch::Approx(285.0));
    // Symmetry about X=0 keeps center of mass on the centerline.
    CHECK(assembled.Physics.CenterOfMassChassis.X == Catch::Approx(0.0).margin(1e-6));
    CHECK(assembled.Physics.InertiaTensorChassis[0] > 0.0);
    CHECK(assembled.Physics.InertiaTensorChassis[4] > 0.0);
    CHECK(assembled.Physics.InertiaTensorChassis[8] > 0.0);

    // Decorative visual edit leaves handling/physics digest unchanged.
    ChassisFamilySpec recolored = MakeRoverChassis();
    recolored.Parts[5].VisualMeshId = 999;
    recolored.Parts[5].VisualMaterialId = 888;
    CookedChassisAssembly recoloredOut;
    REQUIRE(TryAssembleChassis(recolored, recoloredOut, diagnostic) == GenerationStatus::Success);
    CHECK(recoloredOut.PhysicsDigest == assembled.PhysicsDigest);

    // Invalid inertia triangle inequality rejected.
    ChassisFamilySpec badInertia = MakeRoverChassis();
    badInertia.Parts[0].Mass.PrincipalInertiaLocal = {1.0, 1.0, 100.0};
    REQUIRE(TryAssembleChassis(badInertia, recoloredOut, diagnostic) == GenerationStatus::InvalidInput);
    CHECK(diagnostic.Issue == ChassisIssue::InvalidInertia);

    // Nonfinite mass rejected.
    ChassisFamilySpec badMass = MakeRoverChassis();
    badMass.Parts[0].Mass.MassKg = std::numeric_limits<float64>::quiet_NaN();
    REQUIRE(TryAssembleChassis(badMass, recoloredOut, diagnostic) == GenerationStatus::InvalidInput);
    CHECK(diagnostic.Issue == ChassisIssue::InvalidMass);

    // Insufficient ground clearance rejected.
    ChassisFamilySpec lowRide = MakeRoverChassis();
    lowRide.FrameHeightMetres = 0.30;
    REQUIRE(TryAssembleChassis(lowRide, recoloredOut, diagnostic) == GenerationStatus::ConstraintFailed);
    CHECK(diagnostic.Issue == ChassisIssue::GroundClearance);

    // Binary round-trip verifies digest.
    GenerationByteWriter writer;
    REQUIRE(TryWriteChassisBinary(assembled, writer) == GenerationStatus::Success);
    CookedChassisAssembly loaded;
    REQUIRE(TryReadChassisBinary(writer.GetBytes(), loaded) == GenerationStatus::Success);
    CHECK(loaded.PhysicsDigest == assembled.PhysicsDigest);
    CHECK(loaded.Physics.TotalMassKg == Catch::Approx(assembled.Physics.TotalMassKg));
}
