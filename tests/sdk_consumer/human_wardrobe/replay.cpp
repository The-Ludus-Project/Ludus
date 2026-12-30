// Standalone H6 native consumer. Both phases run against public, installed headers.
#if defined(LUDUS_COMPILED_LOG_LEVEL)
#    undef LUDUS_COMPILED_LOG_LEVEL
#endif
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/animation/pose.hpp>
#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_motion.h>
#include <ludus/content/procedural/character/human_wardrobe.h>

#include <string_view>

namespace
{
using namespace ludus::content;
using namespace ludus::content::procedural;
using namespace ludus::foundation::logging;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::Move;
using ludus::foundation::math::Vector3;
namespace animation = ludus::animation;
using animation::AnimationStatus;
constexpr LogCategory LOG{"Wardrobe"};
constexpr GenerationCacheLimits CACHE{32, usize{1} << 21U};
constexpr usize RIG_STAGES = 6;
constexpr usize POSES = 3;
constexpr uint32 VEST = 11;
constexpr uint32 JACKET = 12;
constexpr uint32 LANTERN = 13;
constexpr uint32 INNER = 1;
constexpr uint32 OUTER = 2;
constexpr uint32 HAND = 3;
constexpr uint32 BELT = 103;
constexpr uint32 BACK = 102;
constexpr uint32 GRIP = 104;
constexpr uint32 SMALL = 21;
constexpr uint32 LARGE = 22;
constexpr uint32 TRAIL = 31;
constexpr uint32 WINTER = 32;
constexpr uint32 TEAL = 41;
constexpr uint32 RED = 42;
constexpr uint32 BRASS = 43;
constexpr uint32 WAIST = 48;
constexpr uint32 MIDRIFF = 72;
constexpr uint32 SEAM = 96;
constexpr uint32 ARMHOLE = 152;
constexpr uint32 COLLAR = 176;
constexpr std::string_view NARROW = "builds/held-out.json";
constexpr std::string_view BROAD = "builds/neutral.json";
constexpr int ARGUMENT_COUNT = 4;
constexpr int DIRECTORY_ARGUMENT = 3;
constexpr std::string_view SAVE = "outfit.bin";
constexpr usize SAVE_LIMIT = 4096;
constexpr uint32 SAVE_VERSION = 1;
constexpr uint32 HIP = 24;
constexpr uint32 UNDERARM = 101;
constexpr usize WINTER_SLOTS = 3;
struct FaceRange final
{
    uint32 First;
    uint32 Last;
};
constexpr usize ARMHOLE_RANGES = 6;
constexpr ludus::foundation::StaticArray<FaceRange, ARMHOLE_RANGES> OPENINGS{
    {{99, 105}, {111, 117}, {122, 125}, {130, 133}, {138, 141}, {146, 149}}};
constexpr usize EXCLUDED_FACES = 30;
constexpr uint32 VEST_VERTICES = 50;
constexpr uint32 JACKET_VERTICES = 80;
constexpr uint32 POSITION_COMPONENTS = 3;
constexpr uint32 TRIANGLE_CORNERS = 3;
constexpr usize VERTEX_BYTES = POSITION_COMPONENTS * sizeof(ludus::foundation::float32) + sizeof(uint32);
constexpr usize FACE_BYTES = TRIANGLE_CORNERS * sizeof(uint32);
constexpr ludus::foundation::float64 MINIMUM_GAP = 0.001;
constexpr ludus::foundation::float64 MAXIMUM_SEAM = 0.0005;
constexpr ludus::foundation::float64 OPEN_SEAM = 0.002;
constexpr ludus::foundation::float64 SMALL_JACKET_EASE = 0.015;
constexpr ludus::foundation::float64 SMALL_VEST_EASE = 0.006;
constexpr ludus::foundation::float64 LARGE_JACKET_EASE = 0.017;
constexpr ludus::foundation::float64 LARGE_VEST_EASE = 0.007;
constexpr uint32 SMALL_LIMIT_MM = 395;
constexpr uint32 LARGE_LIMIT_MM = 460;
constexpr ludus::foundation::float64 MM_PER_METRE = 1000;
constexpr ludus::foundation::float64 SMALL_LIMIT = SMALL_LIMIT_MM / MM_PER_METRE;
constexpr ludus::foundation::float64 LARGE_LIMIT = LARGE_LIMIT_MM / MM_PER_METRE;
constexpr GenerationDigest TOPOLOGY{{0x7b, 0xb8, 0x2c, 0x27, 0xa6, 0x3f, 0x39, 0xba, 0x16, 0x72, 0xf3,
                                     0xc0, 0xa0, 0x15, 0x07, 0x67, 0x62, 0x78, 0x62, 0xf8, 0xf6, 0xd3,
                                     0x79, 0x61, 0x30, 0x43, 0x70, 0x0b, 0x39, 0xcb, 0xd8, 0x13}};

BorrowedView<const uint8> Borrow(const Bytes& bytes) noexcept
{
    return {bytes.Data().data(), bytes.Data().size()};
}

struct Build final
{
    HumanRig Rig;
    Array<animation::ComponentPose> Poses;
    HumanWardrobeLibrary Library;
};

bool TryPose(std::string_view root, std::string_view motion, Build& inoutBuild)
{
    const HumanRig& rig = inoutBuild.Rig;
    animation::LocalPose local;
    animation::ComponentPose pose;
    if (animation::TryPrepareLocalPose(rig.Skeleton, local) != AnimationStatus::Success ||
        animation::TryPrepareComponentPose(rig.Skeleton, pose) != AnimationStatus::Success)
    {
        return false;
    }
    if (motion.empty() == false)
    {
        Bytes bytes;
        HumanClip clip;
        HumanClipOutcome outcome{};
        HumanMotionReport report;
        if (ReadFile(root, motion, MAX_HUMAN_MOTION_BYTES, bytes) != Status::Ok ||
            TryCookHumanClip(Borrow(bytes), rig, clip, outcome, report) != GenerationStatus::Success ||
            animation::TrySampleClip(clip.Clip, 1, local) != AnimationStatus::Success)
        {
            return false;
        }
    }
    return animation::TryEvaluateComponentPose(rig.Skeleton, local, pose) == AnimationStatus::Success &&
           inoutBuild.Poses.TryAdd(Move(pose)) == true;
}

struct PartDefinition final
{
    uint32 PartId;
    uint32 SlotId;
    uint32 SocketId;
    std::string_view Name;
};

bool TryAddPart(Build& inoutBuild, const PartDefinition& definition)
{
    SocketDescriptor socket;
    socket.SocketId = definition.SocketId;
    socket.TypeId = definition.SlotId;
    socket.CompatibilityMask = 1;
    WardrobePart part;
    part.PartId = definition.PartId;
    part.SlotId = definition.SlotId;
    part.SocketId = definition.SocketId;
    part.SocketTypeId = definition.SlotId;
    part.MeshId = definition.PartId;
    part.RigCompatibilityMask = 1;
    part.MaterialCompatibilityMask = 1;
    part.DefaultMaterialId = definition.SlotId == HAND ? BRASS : TEAL;
    if (definition.SlotId == HAND)
    {
        constexpr ludus::foundation::float32 DROP = -0.06F;
        socket.AllowedRange.MinimumOffset.Y = DROP;
        part.LocalOffset.Translation.Y = DROP;
    }
    else
    {
        part.VertexCount = definition.PartId == VEST ? VEST_VERTICES : JACKET_VERTICES;
        const usize faces = definition.PartId == VEST ? ARMHOLE - MIDRIFF : COLLAR - WAIST;
        part.GeometryBytes = part.VertexCount * VERTEX_BYTES + (faces - EXCLUDED_FACES) * FACE_BYTES;
    }
    return part.Name.Set(definition.Name) == true &&
           TryGetHumanSocketFrame(inoutBuild.Rig, definition.SocketId, socket.LocalFrame) == true &&
           inoutBuild.Library.Catalog.Sockets.TryAdd(socket) == true &&
           inoutBuild.Library.Catalog.Parts.TryAdd(part) == true;
}

HumanGarmentPanel MakePanel(uint32 first, uint32 end)
{
    HumanGarmentPanel panel;
    for (uint32 face = first; face < end; ++face)
    {
        bool isOpening = false;
        for (const FaceRange& range : OPENINGS)
        {
            if (face >= range.First && face <= range.Last)
            {
                isOpening = true;
                break;
            }
        }
        if (isOpening == false)
        {
            panel.Faces.Add(face);
        }
    }
    return panel;
}

HumanGarment MakeGarment(uint32 partId, bool isReordered)
{
    const bool isJacket = partId == JACKET;
    HumanGarment garment;
    garment.PartId = partId;
    garment.Layer = isJacket == true ? OUTER : INNER;
    const HumanGarmentSize small{SMALL, SMALL_LIMIT, isJacket == true ? SMALL_JACKET_EASE : SMALL_VEST_EASE};
    const HumanGarmentSize large{LARGE, LARGE_LIMIT, isJacket == true ? LARGE_JACKET_EASE : LARGE_VEST_EASE};
    garment.Sizes.Add(isReordered == true ? large : small);
    garment.Sizes.Add(isReordered == true ? small : large);
    garment.Panels.Add(MakePanel(isJacket == true ? WAIST : MIDRIFF, SEAM));
    garment.Panels.Add(MakePanel(SEAM, isJacket == true ? COLLAR : ARMHOLE));
    return garment;
}

OutfitChoice MakeChoice(uint32 id)
{
    OutfitChoice outfit;
    outfit.ChoiceId = id;
    outfit.SharedMaterialId = TEAL;
    outfit.RequiredRigMask = 1;
    outfit.Slots.Add({INNER, VEST, 0});
    if (id == WINTER)
    {
        outfit.Slots.Add({OUTER, JACKET, RED});
    }
    outfit.Slots.Add({HAND, LANTERN, BRASS});
    return outfit;
}

bool TryPrepareLibrary(Build& inoutBuild, bool isReordered)
{
    HumanWardrobeLibrary& library = inoutBuild.Library;
    library.Revision = 1;
    library.RigRevision = 1;
    library.Topology = TOPOLOGY;
    library.MinimumGap = MINIMUM_GAP;
    library.MaximumSeam = MAXIMUM_SEAM;
    library.AccessorySlot = HAND;
    if (library.Rig.Set("ludus/neutral-adult/rig") == false || library.AccessorySocket.Set("left-grip") == false ||
        TryAddPart(inoutBuild, { .PartId = VEST, .SlotId = INNER, .SocketId = BELT, .Name = "vest" }) == false ||
        TryAddPart(inoutBuild, { .PartId = JACKET, .SlotId = OUTER, .SocketId = BACK, .Name = "jacket" }) == false ||
        TryAddPart(inoutBuild, { .PartId = LANTERN, .SlotId = HAND, .SocketId = GRIP, .Name = "lantern" }) == false)
    {
        return false;
    }
    WardrobeCatalog& catalog = library.Catalog;
    catalog.RigCompatibilityMask = 1;
    WardrobeMaterial material;
    material.CompatibilityMask = 1;
    material.MaterialId = TEAL;
    catalog.Materials.Add(material);
    material.MaterialId = RED;
    catalog.Materials.Add(material);
    material.MaterialId = BRASS;
    catalog.Materials.Add(material);
    catalog.Outfits.Add(MakeChoice(isReordered == true ? WINTER : TRAIL));
    catalog.Outfits.Add(MakeChoice(isReordered == true ? TRAIL : WINTER));
    library.Garments.Add(MakeGarment(VEST, isReordered));
    library.Garments.Add(MakeGarment(JACKET, isReordered));
    if (isReordered == true)
    {
        const WardrobePart part = catalog.Parts[0];
        catalog.Parts[0] = catalog.Parts[2];
        catalog.Parts[2] = part;
        catalog.Materials[0].MaterialId = BRASS;
        catalog.Materials[2].MaterialId = TEAL;
    }
    return true;
}

bool TryBuild(std::string_view root, std::string_view recipePath, bool isReordered, Build& outBuild)
{
    Bytes family;
    Bytes mesh;
    Bytes body;
    Bytes targets;
    Bytes recipe;
    Bytes manifest;
    Bytes skin;
    if (ReadFile(root, "family.json", MAX_HUMAN_MANIFEST_BYTES, family) != Status::Ok ||
        ReadFile(root, "mesh.json", MAX_HUMAN_MESH_BYTES, mesh) != Status::Ok ||
        ReadFile(root, "body.json", MAX_HUMAN_BODY_BYTES, body) != Status::Ok ||
        ReadFile(root, "targets.json", MAX_HUMAN_TARGETS_BYTES, targets) != Status::Ok ||
        ReadFile(root, recipePath, MAX_HUMAN_RECIPE_BYTES, recipe) != Status::Ok ||
        ReadFile(root, "rig.json", MAX_HUMAN_RIG_BYTES, manifest) != Status::Ok ||
        ReadFile(root, "rig-skin.json", MAX_HUMAN_SKIN_BYTES, skin) != Status::Ok)
    {
        return false;
    }
    const HumanRigInputs inputs{{Borrow(family), Borrow(mesh), Borrow(body), Borrow(targets), Borrow(recipe)},
                                Borrow(manifest),
                                Borrow(skin)};
    MemoryGenerationCacheStore store{CACHE};
    GenerationCoordinator coordinator{store};
    GenerationTrace trace{RIG_STAGES};
    HumanRigReport report;
    return TryCookHumanRig(inputs, coordinator, trace, outBuild.Rig, report) == GenerationStatus::Success &&
           TryPose(root, {}, outBuild) == true && TryPose(root, "motions/reach.json", outBuild) == true &&
           TryPose(root, "motions/seated.json", outBuild) == true && TryPrepareLibrary(outBuild, isReordered) == true;
}

struct Session final
{
    MemoryGenerationCacheStore Cache{CACHE};
    HumanWardrobe Fit;
    HumanFitReport Report;
};

bool TryFit(const Build& build, const HumanWardrobeRequest& request, Session& inoutSession)
{
    const GenerationStatus status = TryFitHumanWardrobe(build.Rig,
                                                        build.Library,
                                                        request,
                                                        inoutSession.Cache,
                                                        inoutSession.Fit,
                                                        inoutSession.Report);
    const HumanFitReport& report = inoutSession.Report;
    if (status != GenerationStatus::Success)
    {
        LUDUS_LOG_ERROR(LOG,
                        "Fit issue {} P3 {} slot {} pose {} value {} limit {} gap {} seam {} drift {}",
                        static_cast<uint32>(report.Issue),
                        static_cast<uint32>(report.Assembly.Kind),
                        report.Requested.SlotId,
                        report.Pose,
                        report.Value,
                        report.Limit,
                        report.Sample.BodyGap,
                        report.Sample.Seam,
                        report.Sample.Drift);
        return false;
    }
    const HumanWardrobe& fit = inoutSession.Fit;
    usize pose = 0;
    for (const HumanFitSample& sample : fit.Samples)
    {
        LUDUS_LOG_INFO(LOG,
                       "Pose {} outfit {} breadth {} gap {} penetration {} layer {} seam {} drift {}",
                       pose,
                       request.ChoiceId,
                       build.Rig.Body.Measurements.ShoulderBreadth,
                       sample.BodyGap,
                       sample.Penetration,
                       sample.LayerGap,
                       sample.Seam,
                       sample.Drift);
        ++pose;
    }
    const bool isWinter = request.ChoiceId == WINTER;
    const usize covered = isWinter == true ? COLLAR - WAIST : ARMHOLE - MIDRIFF;
    if (fit.Samples.GetSize() != POSES || fit.Garments.GetSize() != (isWinter == true ? 2U : 1U) ||
        fit.HiddenFaces.GetSize() != covered - EXCLUDED_FACES ||
        fit.HiddenFaces[0] != (isWinter == true ? WAIST : MIDRIFF) ||
        fit.Assembly.Bindings.GetSize() != (isWinter == true ? WINTER_SLOTS : 2U) ||
        fit.Assembly.Bindings[0].IsSharedPart == false || fit.Assembly.Bindings[0].PartId != VEST)
    {
        return false;
    }
    for (usize i = 0; i < fit.Garments.GetSize(); ++i)
    {
        const HumanFittedGarment& garment = fit.Garments[i];
        const ResolvedSlotBinding& binding = fit.Assembly.Bindings[i];
        if (garment.Selection.SlotId != binding.SlotId || garment.Positions.GetSize() != binding.VertexCount ||
            garment.Positions.GetSize() * VERTEX_BYTES + garment.Indices.GetSize() * sizeof(uint32) !=
                binding.GeometryBytes)
        {
            return false;
        }
    }
    for (usize i = 0; i < fit.HiddenFaces.GetSize(); ++i)
    {
        if (fit.HiddenFaces[i] == UNDERARM || (i > 0 && fit.HiddenFaces[i] <= fit.HiddenFaces[i - 1]))
        {
            return false;
        }
    }
    for (const HumanFitSample& sample : fit.Samples)
    {
        if (sample.Penetration != 0 || sample.BodyGap < build.Library.MinimumGap ||
            sample.Drift > build.Rig.Tolerances.SocketDrift || sample.Seam > build.Library.MaximumSeam ||
            (isWinter == true && sample.LayerGap < build.Library.MinimumGap))
        {
            return false;
        }
    }
    return fit.Samples[0].AccessoryPosition != fit.Samples[1].AccessoryPosition;
}

bool IsRejected(const Build& build, const HumanWardrobeRequest& request, HumanFitIssue issue, Session& inoutSession)
{
    const GenerationDigest accepted = inoutSession.Fit.FitKey;
    const GenerationDigest bindings = inoutSession.Fit.Assembly.ManifestDigest;
    const Vector3* positions = inoutSession.Fit.Garments[0].Positions.GetData();
    const GenerationStatus status = TryFitHumanWardrobe(build.Rig,
                                                        build.Library,
                                                        request,
                                                        inoutSession.Cache,
                                                        inoutSession.Fit,
                                                        inoutSession.Report);
    if (status == GenerationStatus::Success || inoutSession.Report.Issue != issue)
    {
        LUDUS_LOG_ERROR(LOG,
                        "Expected rejection {} received {} at pose {}",
                        static_cast<uint32>(issue),
                        static_cast<uint32>(inoutSession.Report.Issue),
                        inoutSession.Report.Pose);
        return false;
    }
    return accepted == inoutSession.Fit.FitKey && bindings == inoutSession.Fit.Assembly.ManifestDigest &&
           positions == inoutSession.Fit.Garments[0].Positions.GetData();
}

bool CheckFailures(Build& inoutBuild, Session& inoutSession)
{
    const HumanWardrobeRequest request{WINTER, {}, {}, inoutBuild.Poses};
    HumanWardrobeLibrary& library = inoutBuild.Library;
    HumanGarment& jacket = library.Garments[1];
    jacket.Layer = INNER;
    if (IsRejected(inoutBuild, request, HumanFitIssue::InvalidPattern, inoutSession) == false)
    {
        return false;
    }
    jacket.Layer = OUTER;
    jacket.Sizes[0].Ease = SMALL_VEST_EASE;
    if (IsRejected(inoutBuild, request, HumanFitIssue::Clearance, inoutSession) == false ||
        inoutSession.Report.Sample.LayerGap != 0)
    {
        return false;
    }
    jacket.Sizes[0].Ease = SMALL_JACKET_EASE;
    jacket.Panels[0].Offset.Z = OPEN_SEAM;
    if (IsRejected(inoutBuild, request, HumanFitIssue::Seam, inoutSession) == false)
    {
        return false;
    }
    jacket.Panels[0].Offset = {};
    jacket.Panels[0] = MakePanel(HIP, SEAM);
    if (IsRejected(inoutBuild, request, HumanFitIssue::Clearance, inoutSession) == false ||
        inoutSession.Report.Pose != 2)
    {
        return false;
    }
    jacket.Panels[0] = MakePanel(WAIST, SEAM);
    jacket.Panels[1].Faces.Add(UNDERARM);
    if (IsRejected(inoutBuild, request, HumanFitIssue::Clearance, inoutSession) == false ||
        inoutSession.Report.Sample.Penetration <= 0)
    {
        return false;
    }
    jacket.Panels[1] = MakePanel(SEAM, COLLAR);
    jacket.Panels[1].Faces.Add(SEAM);
    if (IsRejected(inoutBuild, request, HumanFitIssue::InvalidPattern, inoutSession) == false)
    {
        return false;
    }
    jacket.Panels[1] = MakePanel(SEAM, COLLAR);
    library.RigRevision++;
    if (IsRejected(inoutBuild, request, HumanFitIssue::StaleRig, inoutSession) == false)
    {
        return false;
    }
    library.RigRevision--;
    const uint32 originalSocket = library.Catalog.Parts[2].SocketId;
    library.Catalog.Parts[2].SocketId = BACK;
    if (IsRejected(inoutBuild, request, HumanFitIssue::Assembly, inoutSession) == false)
    {
        return false;
    }
    library.Catalog.Parts[2].SocketId = originalSocket;
    const HumanSizeLock missing{OUTER, VEST};
    if (IsRejected(inoutBuild,
                   {WINTER, {}, {&missing, 1}, inoutBuild.Poses},
                   HumanFitIssue::IncompatibleSize,
                   inoutSession) == false ||
        inoutSession.Report.Alternatives.GetSize() != 2 || inoutSession.Report.Alternatives[0] != SMALL ||
        inoutSession.Report.Alternatives[1] != LARGE)
    {
        return false;
    }
    const WardrobeOverride missingMaterial{OUTER, JACKET};
    return IsRejected(inoutBuild,
                      {WINTER, {&missingMaterial, 1}, {}, inoutBuild.Poses},
                      HumanFitIssue::Assembly,
                      inoutSession) == true &&
           inoutSession.Report.Assembly.Kind == WardrobeIssueKind::MissingMaterial;
}

// Prefix the P3 payload with the project-owned build and selected size identities, then protect both together.
bool Save(std::string_view directory, const Build& build, const HumanWardrobe& fit)
{
    GenerationByteWriter assembly;
    if (TryWriteWardrobeBinary(fit.Assembly, assembly) != GenerationStatus::Success)
    {
        return false;
    }
    GenerationByteWriter writer;
    writer.WriteUInt32(SAVE_VERSION);
    writer.WriteDigest(build.Rig.Definition);
    writer.WriteUInt64(build.Library.Revision);
    writer.WriteDigest(fit.FitKey);
    writer.WriteUInt32(static_cast<uint32>(fit.Garments.GetSize()));
    for (const HumanFittedGarment& garment : fit.Garments)
    {
        writer.WriteUInt32(garment.Selection.SlotId);
        writer.WriteUInt32(garment.Selection.SizeId);
    }
    for (uint8 byte : assembly.GetBytes())
    {
        writer.WriteUInt8(byte);
    }
    if (writer.HasFailed() == true)
    {
        return false;
    }
    writer.WriteDigest(writer.ComputeDigest());
    Bytes old;
    const bool hasSave = ReadFile(directory, SAVE, SAVE_LIMIT, old) == Status::Ok;
    const Digest expected = Hash(old.Data());
    const BorrowedView<const uint8> bytes = writer.GetBytes();
    return writer.HasFailed() == false && bytes.GetSize() <= SAVE_LIMIT &&
           SaveFile(directory, SAVE, {bytes.GetDataOrNull(), bytes.GetSize()}, hasSave == true ? &expected : nullptr) ==
               Status::Ok;
}

struct ReplayPaths final
{
    std::string_view Family;
    std::string_view Directory;
};

bool Cook(const ReplayPaths& paths)
{
    Build narrow;
    Build broad;
    Session session;
    if (TryBuild(paths.Family, NARROW, false, narrow) == false ||
        TryBuild(paths.Family, BROAD, false, broad) == false ||
        TryFit(broad, {TRAIL, {}, {}, broad.Poses}, session) == false ||
        TryFit(narrow, {TRAIL, {}, {}, narrow.Poses}, session) == false)
    {
        return false;
    }
    const HumanSizeLock lock{OUTER, SMALL};
    const HumanWardrobeRequest original{WINTER, {}, {&lock, 1}, narrow.Poses};
    if (TryFit(narrow, original, session) == false || CheckFailures(narrow, session) == false ||
        IsRejected(broad, {WINTER, {}, {}, narrow.Poses}, HumanFitIssue::StaleRig, session) == false)
    {
        return false;
    }
    const GenerationDigest before = session.Fit.FitKey;
    const Vector3 rest = session.Fit.Garments[1].Positions[0];
    const HumanWardrobeRequest edit{WINTER, {}, {&lock, 1}, broad.Poses};
    if (IsRejected(broad, edit, HumanFitIssue::IncompatibleSize, session) == false ||
        session.Report.Part.View() != "jacket" || session.Report.Requested.SlotId != OUTER ||
        session.Report.Requested.SizeId != SMALL || session.Report.Limit != SMALL_LIMIT ||
        session.Report.Value != broad.Rig.Body.Measurements.ShoulderBreadth ||
        session.Report.Alternatives.GetSize() != 1 || session.Report.Alternatives[0] != LARGE)
    {
        return false;
    }
    LUDUS_LOG_INFO(LOG,
                   "{} slot {} locked Small at {} m exceeds {} m. Unlock and fit Large ({}).",
                   session.Report.Part.View(),
                   session.Report.Requested.SlotId,
                   session.Report.Value,
                   session.Report.Limit,
                   session.Report.Alternatives[0]);
    // Unlock and fit Large in one request. Replay the original locked recipe to undo both edits together.
    const HumanWardrobeRequest repair{WINTER, {}, {}, broad.Poses};
    if (TryFit(broad, repair, session) == false || session.Report.HasReusedFit == true ||
        session.Fit.Garments[1].Selection.SizeId != LARGE || session.Fit.Garments[1].Positions[0] == rest ||
        session.Fit.FitKey == before)
    {
        return false;
    }
    const GenerationDigest repaired = session.Fit.FitKey;
    if (TryFit(narrow, original, session) == false || session.Fit.FitKey != before ||
        session.Fit.Garments[1].Selection.SizeId != SMALL || session.Fit.Garments[1].Positions[0] != rest ||
        TryFit(broad, repair, session) == false || session.Fit.FitKey != repaired)
    {
        return false;
    }
    const Vector3* positions = session.Fit.Garments[1].Positions.GetData();
    const WardrobeOverride dye{OUTER, TEAL};
    const GenerationDigest material = session.Fit.Assembly.BindingDigest;
    return TryFit(broad, {WINTER, {&dye, 1}, {}, broad.Poses}, session) == true &&
           session.Report.HasReusedFit == true && session.Report.Stages.DidExecuteGeometry == false &&
           session.Report.Stages.DidExecuteBindings == true &&
           positions == session.Fit.Garments[1].Positions.GetData() && material != session.Fit.Assembly.BindingDigest &&
           session.Fit.FitKey == repaired && Save(paths.Directory, broad, session.Fit) == true;
}

bool Reopen(const ReplayPaths& paths)
{
    Build broad;
    Bytes saved;
    if (TryBuild(paths.Family, BROAD, true, broad) == false ||
        ReadFile(paths.Directory, SAVE, SAVE_LIMIT, saved) != Status::Ok ||
        saved.Data().size() <= GENERATION_DIGEST_BYTES)
    {
        return false;
    }
    const usize payload = saved.Data().size() - GENERATION_DIGEST_BYTES;
    GenerationByteReader digest({saved.Data().data() + payload, GENERATION_DIGEST_BYTES});
    GenerationByteReader reader({saved.Data().data(), payload});
    if (digest.ReadDigest() != ComputeGenerationDigest({saved.Data().data(), payload}) ||
        reader.ReadUInt32() != SAVE_VERSION || reader.ReadDigest() != broad.Rig.Definition ||
        reader.ReadUInt64() != broad.Library.Revision)
    {
        return false;
    }
    const GenerationDigest key = reader.ReadDigest();
    const uint32 count = reader.ReadUInt32();
    if (count != 2)
    {
        return false;
    }
    Array<HumanSizeLock> selections;
    for (uint32 i = 0; i < count; ++i)
    {
        selections.Add({reader.ReadUInt32(), reader.ReadUInt32()});
    }
    if (reader.HasFailed() == true || reader.IsAtEnd() == true)
    {
        return false;
    }
    ResolvedWardrobe stored;
    const usize offset = payload - reader.GetRemainingSize();
    if (TryReadWardrobeBinary({saved.Data().data() + offset, payload - offset}, stored) != GenerationStatus::Success ||
        stored.Bindings.GetSize() != WINTER_SLOTS || stored.ChoiceId != WINTER || stored.Bindings[1].PartId != JACKET ||
        stored.Bindings[1].MaterialId != TEAL || stored.Bindings[2].SocketId != GRIP ||
        stored.Bindings[2].PartId != LANTERN || stored.Bindings[2].MaterialId != BRASS)
    {
        return false;
    }
    Session session;
    const WardrobeOverride dye{stored.Bindings[1].SlotId, stored.Bindings[1].MaterialId};
    if (TryFit(broad, {stored.ChoiceId, {&dye, 1}, {}, broad.Poses}, session) == false || session.Fit.FitKey != key ||
        session.Fit.Assembly.ManifestDigest != stored.ManifestDigest)
    {
        return false;
    }
    for (usize i = 0; i < selections.GetSize(); ++i)
    {
        const HumanSizeLock selection = session.Fit.Garments[i].Selection;
        if (selection.SlotId != selections[i].SlotId || selection.SizeId != selections[i].SizeId ||
            selection.SizeId != LARGE)
        {
            return false;
        }
    }
    GenerationByteWriter replay;
    if (TryWriteWardrobeBinary(session.Fit.Assembly, replay) != GenerationStatus::Success ||
        replay.GetBytes().GetSize() != payload - offset)
    {
        return false;
    }
    for (usize i = 0; i < replay.GetBytes().GetSize(); ++i)
    {
        if (saved.Data()[offset + i] != replay.GetBytes()[i])
        {
            return false;
        }
    }
    saved.Data()[offset] ^= 1;
    return TryReadWardrobeBinary({saved.Data().data() + offset, payload - offset}, stored) ==
               GenerationStatus::InvalidInput &&
           stored.ManifestDigest == session.Fit.Assembly.ManifestDigest;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != ARGUMENT_COUNT)
    {
        return 1;
    }
    LogConfig config{};
    config.EnableConsole = true;
    config.EnableFile = false;
    (void)LogSystem::Initialize(config);
    const std::string_view phase = arguments[1];
    const ReplayPaths paths{ .Family = arguments[2], .Directory = arguments[DIRECTORY_ARGUMENT] };
    const bool isOk = phase == "cook" ? Cook(paths) : phase == "reopen" && Reopen(paths) == true;
    (void)LogSystem::Shutdown();
    return isOk == true ? 0 : 1;
}
