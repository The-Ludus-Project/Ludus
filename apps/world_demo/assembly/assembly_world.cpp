#include "assembly/assembly_world.h"

#include <ludus/content/content.h>

namespace ludus::world_demo::assembly
{
namespace
{
namespace content = ludus::content;
constexpr uint32 SOCKET_TORSO = 100;
constexpr uint32 SOCKET_HARNESS = 101;
constexpr uint32 SOCKET_CREST = 102;
constexpr uint32 SOCKET_TYPE_TORSO = 10;
constexpr uint32 SOCKET_TYPE_HARNESS = 11;
constexpr uint32 SOCKET_TYPE_CREST = 12;

constexpr uint32 PART_TORSO_LIGHT = 1001;
constexpr uint32 PART_TORSO_HEAVY = 1002;
constexpr uint32 PART_CREST_FIN = 3001;

constexpr uint32 MESH_TORSO_LIGHT = 5001;
constexpr uint32 MESH_TORSO_HEAVY = 5002;
constexpr uint32 MESH_HARNESS_CORE = 6001;
constexpr uint32 MESH_CREST_FIN = 7001;

constexpr uint64 MAT_FAMILY_CLOTH = 1ULL << 0;
constexpr uint64 MAT_FAMILY_PLATE = 1ULL << 1;

constexpr uint32 TEXTURE_BASE_ID = 1;
constexpr uint32 TEXTURE_CREST_ID = 2;
constexpr uint64 TEXTURE_BASE_BYTES = 65536;
constexpr uint64 TEXTURE_CREST_BYTES = 131072;
constexpr uint32 TEXTURE_BASE_SIZE = 256;
constexpr uint32 TEXTURE_CREST_WIDTH = 512;

constexpr uint32 TORSO_LIGHT_VERTS = 420;
constexpr uint64 TORSO_LIGHT_BYTES = 20160;
constexpr uint32 TORSO_HEAVY_VERTS = 960;
constexpr uint64 TORSO_HEAVY_BYTES = 46080;
constexpr uint32 HARNESS_VERTS = 310;
constexpr uint64 HARNESS_BYTES = 14880;
constexpr uint32 CREST_VERTS = 240;
constexpr uint64 CREST_BYTES = 11520;

constexpr uint32 CHOICE_STATE_MAGIC = 0x4C503343; // LP3C
constexpr uint32 CHOICE_STATE_VERSION = 1;
constexpr usize MAX_ASSEMBLY_FILE_BYTES = usize{64} * 1024;
constexpr uint32 SWIM_EVALUATION_SAMPLES = 24;

constexpr std::string_view FILE_OUTFIT_STATE = "outfit-state.bin";
constexpr std::string_view FILE_WARDROBE = "wardrobe-choice.bin";
constexpr std::string_view FILE_AQUATIC = "aquatic-variant.bin";
constexpr std::string_view FILE_CHASSIS = "chassis.bin";

constexpr uint32 CHASSIS_FAMILY_ID = 1205;
constexpr uint32 CHASSIS_SOCKET_TYPE_FRAME = 20;
constexpr uint32 CHASSIS_SOCKET_TYPE_WHEEL = 21;
constexpr uint32 CHASSIS_SOCKET_TYPE_TRIM = 22;

constexpr foundation::float32 SOCKET_OFFSET_LIMIT = 0.2F;
constexpr foundation::float64 SOCKET_MAX_ANGLE_RAD = 1.0;
constexpr foundation::float64 TORSO_CLEARANCE_METRES = 0.08;
constexpr foundation::float64 HARNESS_CLEARANCE_METRES = 0.06;
constexpr foundation::float64 CREST_CLEARANCE_METRES = 0.05;
constexpr foundation::float32 HARNESS_SOCKET_Y = 0.22F;
constexpr foundation::float32 CREST_SOCKET_Y = 0.46F;
constexpr uint32 COLOR_SLATE_RGBA = 0x4A6B82FFU;
constexpr uint32 COLOR_AMBER_RGBA = 0xD89A3CFFU;
constexpr uint32 COLOR_KELP_RGBA = 0x4C8C57FFU;

constexpr foundation::float64 REEF_RUNNER_LENGTH_M = 0.78;
constexpr foundation::float64 REEF_RUNNER_DEPTH_M = 0.18;
constexpr foundation::float64 REEF_RUNNER_WIDTH_M = 0.12;
constexpr foundation::float64 REEF_RUNNER_DORSAL_M = 0.11;
constexpr foundation::float64 REEF_RUNNER_PECTORAL_M = 0.15;
constexpr foundation::float64 REEF_RUNNER_TAIL_M = 0.24;

constexpr foundation::float64 DEEP_KEEL_LENGTH_M = 0.92;
constexpr foundation::float64 DEEP_KEEL_DEPTH_M = 0.36;
constexpr foundation::float64 DEEP_KEEL_WIDTH_M = 0.20;
constexpr foundation::float64 DEEP_KEEL_DORSAL_M = 0.22;
constexpr foundation::float64 DEEP_KEEL_PECTORAL_M = 0.25;
constexpr foundation::float64 DEEP_KEEL_TAIL_M = 0.40;

constexpr foundation::float64 OVERSIZED_LENGTH_M = 0.82;
constexpr foundation::float64 OVERSIZED_DEPTH_M = 0.62;
constexpr foundation::float64 OVERSIZED_WIDTH_M = 0.15;
constexpr foundation::float64 OVERSIZED_DORSAL_M = 0.14;
constexpr foundation::float64 OVERSIZED_PECTORAL_M = 0.17;
constexpr foundation::float64 OVERSIZED_TAIL_M = 0.28;

constexpr foundation::float64 CHASSIS_MIN_WHEELBASE_M = 1.8;
constexpr foundation::float64 CHASSIS_MAX_WHEELBASE_M = 3.0;
constexpr foundation::float64 CHASSIS_MIN_CLEARANCE_M = 0.25;
constexpr foundation::float64 CHASSIS_VALID_HEIGHT_M = 0.55;
constexpr foundation::float64 CHASSIS_LOW_HEIGHT_M = 0.30;
constexpr foundation::float64 CHASSIS_MIN_TRACK_M = 1.2;
constexpr foundation::float64 CHASSIS_MAX_TRACK_M = 2.0;
constexpr foundation::float64 CHASSIS_MIN_WHEEL_RADIUS_M = 0.25;
constexpr foundation::float64 CHASSIS_MAX_WHEEL_RADIUS_M = 0.50;
constexpr foundation::float32 CHASSIS_HALF_TRACK_M = 0.8F;
constexpr foundation::float32 CHASSIS_HALF_WHEELBASE_M = 1.1F;
constexpr foundation::float32 CHASSIS_WHEEL_Y_M = 0.35F;
constexpr foundation::float32 CHASSIS_FRAME_Y_M = 0.55F;
constexpr foundation::float32 CHASSIS_TRIM_Y_M = 1.10F;
constexpr foundation::float64 CHASSIS_FRAME_SWEEP_M = 0.25;
constexpr foundation::float64 CHASSIS_WHEEL_SWEEP_M = 0.36;
constexpr foundation::float64 CHASSIS_TRIM_SWEEP_M = 0.12;
constexpr foundation::float64 CHASSIS_FRAME_MASS_KG = 210.0;
constexpr foundation::float64 CHASSIS_FRAME_IXX = 42.0;
constexpr foundation::float64 CHASSIS_FRAME_IYY = 64.0;
constexpr foundation::float64 CHASSIS_FRAME_IZZ = 52.0;
constexpr foundation::float64 CHASSIS_WHEEL_MASS_KG = 22.0;
constexpr foundation::float64 CHASSIS_WHEEL_IXZ = 1.3;
constexpr foundation::float64 CHASSIS_WHEEL_IYY = 2.1;
constexpr foundation::float64 CHASSIS_WHEEL_RADIUS_M = 0.35;
constexpr foundation::float64 CHASSIS_SUSPENSION_TRAVEL_M = 0.18;
constexpr foundation::float64 CHASSIS_MAX_STEER_RAD = 0.48;
constexpr foundation::float64 CHASSIS_TRIM_MASS_KG = 4.0;
constexpr foundation::float64 CHASSIS_TRIM_COM_Y_M = 0.10;
constexpr foundation::float64 CHASSIS_TRIM_INERTIA = 0.2;
constexpr uint32 CHASSIS_SOCKET_FRAME = 1;
constexpr uint32 CHASSIS_SOCKET_FL = 2;
constexpr uint32 CHASSIS_SOCKET_FR = 3;
constexpr uint32 CHASSIS_SOCKET_RL = 4;
constexpr uint32 CHASSIS_SOCKET_RR = 5;
constexpr uint32 CHASSIS_SOCKET_TRIM = 6;
constexpr uint32 CHASSIS_PART_FRAME = 10;
constexpr uint32 CHASSIS_PART_FL = 20;
constexpr uint32 CHASSIS_PART_FR = 21;
constexpr uint32 CHASSIS_PART_RL = 22;
constexpr uint32 CHASSIS_PART_RR = 23;
constexpr uint32 CHASSIS_PART_TRIM = 30;
constexpr uint32 CHASSIS_MESH_FRAME = 100;
constexpr uint32 CHASSIS_MAT_FRAME = 200;
constexpr uint32 CHASSIS_MESH_WHEEL = 101;
constexpr uint32 CHASSIS_MAT_WHEEL = 201;
constexpr uint32 CHASSIS_MESH_TRIM = 102;
constexpr uint32 CHASSIS_MAT_TRIM = 202;
constexpr uint32 CHASSIS_MESH_TRIM_SWAP = 999;
constexpr uint32 CHASSIS_MAT_TRIM_SWAP = 888;
constexpr foundation::float64 FRAME_SOCKET_RADIUS_M = 0.10;

[[nodiscard]] SocketDescriptor MakeSocket(uint32 id,
                                          uint32 typeId,
                                          foundation::math::Vector3 translation,
                                          foundation::float64 clearance,
                                          uint64 mask) noexcept
{
    SocketDescriptor socket;
    socket.SocketId = id;
    socket.TypeId = typeId;
    socket.LocalFrame.Translation = translation;
    socket.AllowedRange.MinimumOffset = {-SOCKET_OFFSET_LIMIT, -SOCKET_OFFSET_LIMIT, -SOCKET_OFFSET_LIMIT};
    socket.AllowedRange.MaximumOffset = {SOCKET_OFFSET_LIMIT, SOCKET_OFFSET_LIMIT, SOCKET_OFFSET_LIMIT};
    socket.AllowedRange.MaxAngleRadians = SOCKET_MAX_ANGLE_RAD;
    socket.ClearanceRadiusMetres = clearance;
    socket.CompatibilityMask = mask;
    return socket;
}

[[nodiscard]] bool
SaveBytes(std::string_view directory, std::string_view fileName, foundation::BorrowedView<const uint8> bytes) noexcept
{
    content::Bytes existing;
    const content::Status readStatus = content::ReadFile(directory, fileName, MAX_ASSEMBLY_FILE_BYTES, existing);
    const GenerationDigest expectedDigest = content::Hash(existing.Data());
    return content::SaveFile(directory,
                             fileName,
                             {bytes.GetDataOrNull(), bytes.GetSize()},
                             readStatus == content::Status::Ok ? &expectedDigest : nullptr) == content::Status::Ok;
}
} // namespace

AquaticShapeParameters MakeAquaticParameters(AquaticPreset preset) noexcept
{
    switch (preset)
    {
        case AquaticPreset::ReefRunner:
            return {REEF_RUNNER_LENGTH_M,
                    REEF_RUNNER_DEPTH_M,
                    REEF_RUNNER_WIDTH_M,
                    REEF_RUNNER_DORSAL_M,
                    REEF_RUNNER_PECTORAL_M,
                    REEF_RUNNER_TAIL_M};
        case AquaticPreset::DeepKeel:
            return {DEEP_KEEL_LENGTH_M,
                    DEEP_KEEL_DEPTH_M,
                    DEEP_KEEL_WIDTH_M,
                    DEEP_KEEL_DORSAL_M,
                    DEEP_KEEL_PECTORAL_M,
                    DEEP_KEEL_TAIL_M};
        case AquaticPreset::OversizedDepth:
            return {OVERSIZED_LENGTH_M,
                    OVERSIZED_DEPTH_M,
                    OVERSIZED_WIDTH_M,
                    OVERSIZED_DORSAL_M,
                    OVERSIZED_PECTORAL_M,
                    OVERSIZED_TAIL_M};
    }
    return {};
}

WardrobeCatalog MakeWardrobeCatalog(bool isPartsReversed, bool hasFallback) noexcept
{
    WardrobeCatalog catalog;
    catalog.RigCompatibilityMask = RIG_MASK_AQUATIC;
    catalog.FallbackChoiceId = hasFallback ? OUTFIT_COASTAL_SCOUT : 0;

    (void)catalog.Sockets.TryAdd(
        MakeSocket(SOCKET_TORSO, SOCKET_TYPE_TORSO, {0.0F, 0.0F, 0.0F}, TORSO_CLEARANCE_METRES, RIG_MASK_AQUATIC));
    (void)catalog.Sockets.TryAdd(MakeSocket(SOCKET_HARNESS,
                                            SOCKET_TYPE_HARNESS,
                                            {0.0F, HARNESS_SOCKET_Y, 0.0F},
                                            HARNESS_CLEARANCE_METRES,
                                            RIG_MASK_AQUATIC));
    (void)catalog.Sockets.TryAdd(MakeSocket(SOCKET_CREST,
                                            SOCKET_TYPE_CREST,
                                            {0.0F, CREST_SOCKET_Y, 0.0F},
                                            CREST_CLEARANCE_METRES,
                                            RIG_MASK_AQUATIC));

    (void)catalog.Textures.TryAdd({TEXTURE_BASE_ID, TEXTURE_BASE_BYTES, TEXTURE_BASE_SIZE, TEXTURE_BASE_SIZE});
    (void)catalog.Textures.TryAdd({TEXTURE_CREST_ID, TEXTURE_CREST_BYTES, TEXTURE_CREST_WIDTH, TEXTURE_BASE_SIZE});

    WardrobeMaterial slate;
    slate.MaterialId = MATERIAL_SLATE_SHARED;
    (void)slate.Name.Set("slate-shared");
    slate.ColorRgba = COLOR_SLATE_RGBA;
    slate.CompatibilityMask = MAT_FAMILY_CLOTH | MAT_FAMILY_PLATE;
    slate.TextureCount = 1;
    slate.TextureIds[0] = TEXTURE_BASE_ID;

    WardrobeMaterial amber;
    amber.MaterialId = MATERIAL_AMBER_OVERRIDE;
    (void)amber.Name.Set("amber-override");
    amber.ColorRgba = COLOR_AMBER_RGBA;
    amber.CompatibilityMask = MAT_FAMILY_CLOTH | MAT_FAMILY_PLATE;
    amber.TextureCount = 2;
    amber.TextureIds[0] = TEXTURE_BASE_ID;
    amber.TextureIds[1] = TEXTURE_CREST_ID;

    WardrobeMaterial kelp;
    kelp.MaterialId = MATERIAL_KELP_OVERRIDE;
    (void)kelp.Name.Set("kelp-override");
    kelp.ColorRgba = COLOR_KELP_RGBA;
    kelp.CompatibilityMask = MAT_FAMILY_CLOTH | MAT_FAMILY_PLATE;
    kelp.TextureCount = 1;
    kelp.TextureIds[0] = TEXTURE_BASE_ID;

    (void)catalog.Materials.TryAdd(slate);
    (void)catalog.Materials.TryAdd(amber);
    (void)catalog.Materials.TryAdd(kelp);

    WardrobePart torsoLight;
    torsoLight.PartId = PART_TORSO_LIGHT;
    (void)torsoLight.Name.Set("torso-light");
    torsoLight.SlotId = SLOT_TORSO;
    torsoLight.SocketId = SOCKET_TORSO;
    torsoLight.SocketTypeId = SOCKET_TYPE_TORSO;
    torsoLight.MeshId = MESH_TORSO_LIGHT;
    torsoLight.VertexCount = TORSO_LIGHT_VERTS;
    torsoLight.GeometryBytes = TORSO_LIGHT_BYTES;
    torsoLight.RigCompatibilityMask = RIG_MASK_AQUATIC;
    torsoLight.MaterialCompatibilityMask = MAT_FAMILY_CLOTH;
    torsoLight.DefaultMaterialId = MATERIAL_SLATE_SHARED;
    torsoLight.ClearanceRadiusMetres = TORSO_CLEARANCE_METRES;

    WardrobePart torsoHeavy;
    torsoHeavy.PartId = PART_TORSO_HEAVY;
    (void)torsoHeavy.Name.Set("torso-heavy");
    torsoHeavy.SlotId = SLOT_TORSO;
    torsoHeavy.SocketId = SOCKET_TORSO;
    torsoHeavy.SocketTypeId = SOCKET_TYPE_TORSO;
    torsoHeavy.MeshId = MESH_TORSO_HEAVY;
    torsoHeavy.VertexCount = TORSO_HEAVY_VERTS;
    torsoHeavy.GeometryBytes = TORSO_HEAVY_BYTES;
    torsoHeavy.RigCompatibilityMask = RIG_MASK_AQUATIC;
    torsoHeavy.MaterialCompatibilityMask = MAT_FAMILY_CLOTH | MAT_FAMILY_PLATE;
    torsoHeavy.DefaultMaterialId = MATERIAL_SLATE_SHARED;
    torsoHeavy.ClearanceRadiusMetres = TORSO_CLEARANCE_METRES;

    WardrobePart harness;
    harness.PartId = PART_HARNESS_CORE;
    (void)harness.Name.Set("harness-core");
    harness.SlotId = SLOT_HARNESS;
    harness.SocketId = SOCKET_HARNESS;
    harness.SocketTypeId = SOCKET_TYPE_HARNESS;
    harness.MeshId = MESH_HARNESS_CORE;
    harness.VertexCount = HARNESS_VERTS;
    harness.GeometryBytes = HARNESS_BYTES;
    harness.RigCompatibilityMask = RIG_MASK_AQUATIC;
    harness.MaterialCompatibilityMask = MAT_FAMILY_CLOTH;
    harness.DefaultMaterialId = MATERIAL_SLATE_SHARED;
    harness.ClearanceRadiusMetres = HARNESS_CLEARANCE_METRES;

    WardrobePart crest;
    crest.PartId = PART_CREST_FIN;
    (void)crest.Name.Set("crest-fin");
    crest.SlotId = SLOT_CREST;
    crest.SocketId = SOCKET_CREST;
    crest.SocketTypeId = SOCKET_TYPE_CREST;
    crest.MeshId = MESH_CREST_FIN;
    crest.VertexCount = CREST_VERTS;
    crest.GeometryBytes = CREST_BYTES;
    crest.RigCompatibilityMask = RIG_MASK_AQUATIC;
    crest.MaterialCompatibilityMask = MAT_FAMILY_CLOTH | MAT_FAMILY_PLATE;
    crest.DefaultMaterialId = MATERIAL_SLATE_SHARED;
    crest.ClearanceRadiusMetres = CREST_CLEARANCE_METRES;

    if (isPartsReversed == true)
    {
        (void)catalog.Parts.TryAdd(crest);
        (void)catalog.Parts.TryAdd(harness);
        (void)catalog.Parts.TryAdd(torsoHeavy);
        (void)catalog.Parts.TryAdd(torsoLight);
    }
    else
    {
        (void)catalog.Parts.TryAdd(torsoLight);
        (void)catalog.Parts.TryAdd(torsoHeavy);
        (void)catalog.Parts.TryAdd(harness);
        (void)catalog.Parts.TryAdd(crest);
    }

    OutfitChoice coastal;
    coastal.ChoiceId = OUTFIT_COASTAL_SCOUT;
    (void)coastal.Name.Set("coastal-scout");
    coastal.SharedMaterialId = MATERIAL_SLATE_SHARED;
    coastal.RequiredRigMask = RIG_MASK_AQUATIC;
    (void)coastal.Slots.TryAdd({SLOT_TORSO, PART_TORSO_LIGHT, 0});
    (void)coastal.Slots.TryAdd({SLOT_HARNESS, PART_HARNESS_CORE, 0});

    OutfitChoice deepSea;
    deepSea.ChoiceId = OUTFIT_DEEP_SEA_GUARD;
    (void)deepSea.Name.Set("deep-sea-guard");
    deepSea.SharedMaterialId = MATERIAL_SLATE_SHARED;
    deepSea.RequiredRigMask = RIG_MASK_AQUATIC;
    (void)deepSea.Slots.TryAdd({SLOT_CREST, PART_CREST_FIN, MATERIAL_AMBER_OVERRIDE});
    (void)deepSea.Slots.TryAdd({SLOT_HARNESS, PART_HARNESS_CORE, MATERIAL_AMBER_OVERRIDE});
    (void)deepSea.Slots.TryAdd({SLOT_TORSO, PART_TORSO_HEAVY, 0});

    (void)catalog.Outfits.TryAdd(static_cast<OutfitChoice&&>(coastal));
    (void)catalog.Outfits.TryAdd(static_cast<OutfitChoice&&>(deepSea));
    return catalog;
}

ChassisFamilySpec MakeChassisSpec(bool hasDecorativeEdit, bool shouldViolateGroundClearance) noexcept
{
    ChassisFamilySpec spec;
    spec.FamilyId = CHASSIS_FAMILY_ID;
    spec.MinWheelbaseMetres = CHASSIS_MIN_WHEELBASE_M;
    spec.MaxWheelbaseMetres = CHASSIS_MAX_WHEELBASE_M;
    spec.MinGroundClearanceMetres = CHASSIS_MIN_CLEARANCE_M;
    spec.FrameHeightMetres = shouldViolateGroundClearance ? CHASSIS_LOW_HEIGHT_M : CHASSIS_VALID_HEIGHT_M;

    (void)spec.Sockets.TryAdd(MakeSocket(CHASSIS_SOCKET_FRAME,
                                         CHASSIS_SOCKET_TYPE_FRAME,
                                         {0.0F, CHASSIS_FRAME_Y_M, 0.0F},
                                         FRAME_SOCKET_RADIUS_M,
                                         RIG_MASK_AQUATIC));
    (void)spec.Sockets.TryAdd(MakeSocket(CHASSIS_SOCKET_FL,
                                         CHASSIS_SOCKET_TYPE_WHEEL,
                                         {-CHASSIS_HALF_TRACK_M, CHASSIS_WHEEL_Y_M, CHASSIS_HALF_WHEELBASE_M},
                                         CHASSIS_WHEEL_RADIUS_M,
                                         RIG_MASK_AQUATIC));
    (void)spec.Sockets.TryAdd(MakeSocket(CHASSIS_SOCKET_FR,
                                         CHASSIS_SOCKET_TYPE_WHEEL,
                                         {CHASSIS_HALF_TRACK_M, CHASSIS_WHEEL_Y_M, CHASSIS_HALF_WHEELBASE_M},
                                         CHASSIS_WHEEL_RADIUS_M,
                                         RIG_MASK_AQUATIC));
    (void)spec.Sockets.TryAdd(MakeSocket(CHASSIS_SOCKET_RL,
                                         CHASSIS_SOCKET_TYPE_WHEEL,
                                         {-CHASSIS_HALF_TRACK_M, CHASSIS_WHEEL_Y_M, -CHASSIS_HALF_WHEELBASE_M},
                                         CHASSIS_WHEEL_RADIUS_M,
                                         RIG_MASK_AQUATIC));
    (void)spec.Sockets.TryAdd(MakeSocket(CHASSIS_SOCKET_RR,
                                         CHASSIS_SOCKET_TYPE_WHEEL,
                                         {CHASSIS_HALF_TRACK_M, CHASSIS_WHEEL_Y_M, -CHASSIS_HALF_WHEELBASE_M},
                                         CHASSIS_WHEEL_RADIUS_M,
                                         RIG_MASK_AQUATIC));
    (void)spec.Sockets.TryAdd(MakeSocket(CHASSIS_SOCKET_TRIM,
                                         CHASSIS_SOCKET_TYPE_TRIM,
                                         {0.0F, CHASSIS_TRIM_Y_M, 0.0F},
                                         FRAME_SOCKET_RADIUS_M,
                                         RIG_MASK_AQUATIC));

    (void)spec.Axles.TryAdd({1,
                             CHASSIS_SOCKET_FL,
                             CHASSIS_SOCKET_FR,
                             CHASSIS_MIN_TRACK_M,
                             CHASSIS_MAX_TRACK_M,
                             CHASSIS_MIN_WHEEL_RADIUS_M,
                             CHASSIS_MAX_WHEEL_RADIUS_M});
    (void)spec.Axles.TryAdd({2,
                             CHASSIS_SOCKET_RL,
                             CHASSIS_SOCKET_RR,
                             CHASSIS_MIN_TRACK_M,
                             CHASSIS_MAX_TRACK_M,
                             CHASSIS_MIN_WHEEL_RADIUS_M,
                             CHASSIS_MAX_WHEEL_RADIUS_M});

    ChassisPartDescriptor frame;
    frame.PartId = CHASSIS_PART_FRAME;
    (void)frame.Name.Set("chassis-frame");
    frame.Kind = ChassisPartKind::Frame;
    frame.SocketId = CHASSIS_SOCKET_FRAME;
    frame.SocketTypeId = CHASSIS_SOCKET_TYPE_FRAME;
    frame.VisualMeshId = CHASSIS_MESH_FRAME;
    frame.VisualMaterialId = CHASSIS_MAT_FRAME;
    frame.Mass = {CHASSIS_FRAME_MASS_KG, {0.0, 0.0, 0.0}, {CHASSIS_FRAME_IXX, CHASSIS_FRAME_IYY, CHASSIS_FRAME_IZZ}};
    frame.SweepRadiusMetres = CHASSIS_FRAME_SWEEP_M;
    frame.CompatibilityMask = RIG_MASK_AQUATIC;

    const auto makeWheel = [](uint32 partId, uint32 socketId, ChassisPartKind kind) noexcept {
        ChassisPartDescriptor wheel;
        wheel.PartId = partId;
        (void)wheel.Name.Set("wheel-unit");
        wheel.Kind = kind;
        wheel.SocketId = socketId;
        wheel.SocketTypeId = CHASSIS_SOCKET_TYPE_WHEEL;
        wheel.VisualMeshId = CHASSIS_MESH_WHEEL;
        wheel.VisualMaterialId = CHASSIS_MAT_WHEEL;
        wheel.Mass = {CHASSIS_WHEEL_MASS_KG,
                      {0.0, 0.0, 0.0},
                      {CHASSIS_WHEEL_IXZ, CHASSIS_WHEEL_IYY, CHASSIS_WHEEL_IXZ}};
        wheel.WheelRadiusMetres = CHASSIS_WHEEL_RADIUS_M;
        wheel.SuspensionTravelMetres = CHASSIS_SUSPENSION_TRAVEL_M;
        wheel.MaxSteerAngleRadians = kind == ChassisPartKind::SteeringWheel ? CHASSIS_MAX_STEER_RAD : 0.0;
        wheel.SweepRadiusMetres = CHASSIS_WHEEL_SWEEP_M;
        wheel.CompatibilityMask = RIG_MASK_AQUATIC;
        return wheel;
    };

    ChassisPartDescriptor trim;
    trim.PartId = CHASSIS_PART_TRIM;
    (void)trim.Name.Set("beacon-trim");
    trim.Kind = ChassisPartKind::Decorative;
    trim.SocketId = CHASSIS_SOCKET_TRIM;
    trim.SocketTypeId = CHASSIS_SOCKET_TYPE_TRIM;
    trim.VisualMeshId = hasDecorativeEdit ? CHASSIS_MESH_TRIM_SWAP : CHASSIS_MESH_TRIM;
    trim.VisualMaterialId = hasDecorativeEdit ? CHASSIS_MAT_TRIM_SWAP : CHASSIS_MAT_TRIM;
    trim.Mass = {CHASSIS_TRIM_MASS_KG,
                 {0.0, CHASSIS_TRIM_COM_Y_M, 0.0},
                 {CHASSIS_TRIM_INERTIA, CHASSIS_TRIM_INERTIA, CHASSIS_TRIM_INERTIA}};
    trim.SweepRadiusMetres = CHASSIS_TRIM_SWEEP_M;
    trim.CompatibilityMask = RIG_MASK_AQUATIC;

    (void)spec.Parts.TryAdd(frame);
    (void)spec.Parts.TryAdd(makeWheel(CHASSIS_PART_FL, CHASSIS_SOCKET_FL, ChassisPartKind::SteeringWheel));
    (void)spec.Parts.TryAdd(makeWheel(CHASSIS_PART_FR, CHASSIS_SOCKET_FR, ChassisPartKind::SteeringWheel));
    (void)spec.Parts.TryAdd(makeWheel(CHASSIS_PART_RL, CHASSIS_SOCKET_RL, ChassisPartKind::Wheel));
    (void)spec.Parts.TryAdd(makeWheel(CHASSIS_PART_RR, CHASSIS_SOCKET_RR, ChassisPartKind::Wheel));
    (void)spec.Parts.TryAdd(trim);
    return spec;
}

std::string_view GetMaterialDisplayName(uint32 materialId) noexcept
{
    switch (materialId)
    {
        case MATERIAL_SLATE_SHARED:
            return "Slate (shared)";
        case MATERIAL_AMBER_OVERRIDE:
            return "Amber (override)";
        case MATERIAL_KELP_OVERRIDE:
            return "Kelp (override)";
        case MATERIAL_MISSING:
            return "Missing (999)";
        default:
            return "Unknown";
    }
}

std::string_view GetSlotDisplayName(uint32 slotId) noexcept
{
    switch (slotId)
    {
        case SLOT_TORSO:
            return "Torso";
        case SLOT_HARNESS:
            return "Harness (shared part)";
        case SLOT_CREST:
            return "Dorsal Crest";
        default:
            return "Slot";
    }
}

std::string_view GetPartDisplayName(uint32 partId) noexcept
{
    switch (partId)
    {
        case PART_TORSO_LIGHT:
            return "torso-light";
        case PART_TORSO_HEAVY:
            return "torso-heavy";
        case PART_HARNESS_CORE:
            return "harness-core";
        case PART_CREST_FIN:
            return "crest-fin";
        default:
            return "part";
    }
}

constexpr usize WARDROBE_CACHE_MAX_ENTRIES = 64;
constexpr usize WARDROBE_CACHE_MAX_BYTES = usize{256} * 1024;

AssemblySession::AssemblySession() noexcept : mWardrobeCache({WARDROBE_CACHE_MAX_ENTRIES, WARDROBE_CACHE_MAX_BYTES}) {}

GenerationStatus AssemblySession::Initialize() noexcept
{
    mUndoStack.Clear();
    mRedoStack.Clear();
    mHasPendingWardrobe = false;
    mHasWardrobeError = false;
    mHasAquaticError = false;
    mHasChassisError = false;

    const WardrobeCatalog catalog = MakeWardrobeCatalog(false, true);
    GenerationStatus status =
        TryEvaluateAllOutfitCosts(catalog, mOutfitCosts, mWorstOutfitChoiceId, mWardrobeDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    mAcceptedOutfitState = {OUTFIT_COASTAL_SCOUT, 0};
    status = TryResolveWardrobeChoice(catalog,
                                      mAcceptedOutfitState.ChoiceId,
                                      {},
                                      mWardrobeCache,
                                      mAcceptedWardrobe,
                                      mWardrobeDiagnostic,
                                      &mLastWardrobeStats);
    if (status != GenerationStatus::Success)
    {
        return status;
    }

    status = TryCookAquaticVariant(1,
                                   "reef-runner",
                                   MakeAquaticParameters(AquaticPreset::ReefRunner),
                                   mBaselineAquatic,
                                   mAquaticDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = TryCookAquaticVariant(1,
                                   "reef-runner",
                                   MakeAquaticParameters(AquaticPreset::ReefRunner),
                                   mAcceptedAquatic,
                                   mAquaticDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = TryCookAquaticSwimClip(mAcceptedAquatic.Skeleton, mSwimClip, mAquaticDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = TryEvaluateAquaticSwimLoop(mAcceptedAquatic,
                                        mSwimClip,
                                        SWIM_EVALUATION_SAMPLES,
                                        mAcceptedSwim,
                                        mAquaticDiagnostic);
    if (status != GenerationStatus::Success)
    {
        return status;
    }

    status = TryAssembleChassis(MakeChassisSpec(false, false), mAcceptedChassis, mChassisDiagnostic);
    return status;
}

GenerationStatus AssemblySession::StageWardrobe(uint32 choiceId,
                                                uint32 harnessOverrideMaterialId,
                                                bool isPartsReversed,
                                                bool shouldRecordUndo) noexcept
{
    const WardrobeCatalog catalog = MakeWardrobeCatalog(isPartsReversed, true);
    WardrobeOverride overrideRecord{SLOT_HARNESS, harnessOverrideMaterialId};
    const foundation::BorrowedView<const WardrobeOverride> overridesView =
        harnessOverrideMaterialId != 0 ? foundation::BorrowedView<const WardrobeOverride>(&overrideRecord, 1)
                                       : foundation::BorrowedView<const WardrobeOverride>{};
    ResolvedWardrobe candidate;
    WardrobeDiagnostic diagnostic;
    WardrobeCookStats stats;
    const GenerationStatus status =
        TryResolveWardrobeChoice(catalog, choiceId, overridesView, mWardrobeCache, candidate, diagnostic, &stats);
    mLastWardrobeStats = stats;
    if (status != GenerationStatus::Success)
    {
        mWardrobeDiagnostic = diagnostic;
        mHasWardrobeError = true;
        mHasPendingWardrobe = false;
        return status;
    }
    if (shouldRecordUndo == true && (choiceId != mAcceptedOutfitState.ChoiceId ||
                                     harnessOverrideMaterialId != mAcceptedOutfitState.HarnessOverrideMaterialId))
    {
        (void)mUndoStack.TryAdd(mAcceptedOutfitState);
        mRedoStack.Clear();
    }
    mCandidateOutfitState = {choiceId, harnessOverrideMaterialId};
    mCandidateWardrobe = static_cast<ResolvedWardrobe&&>(candidate);
    mWardrobeDiagnostic = {};
    mHasWardrobeError = false;
    mHasPendingWardrobe = true;
    return GenerationStatus::Success;
}

GenerationStatus AssemblySession::AcceptWardrobeCandidate() noexcept
{
    if (mHasPendingWardrobe == false)
    {
        return GenerationStatus::NotReady;
    }
    mAcceptedOutfitState = mCandidateOutfitState;
    mAcceptedWardrobe = static_cast<ResolvedWardrobe&&>(mCandidateWardrobe);
    mHasPendingWardrobe = false;
    mHasWardrobeError = false;
    mWardrobeDiagnostic = {};
    return GenerationStatus::Success;
}

void AssemblySession::DiscardWardrobeCandidate() noexcept
{
    mHasPendingWardrobe = false;
    mHasWardrobeError = false;
    mWardrobeDiagnostic = {};
}

GenerationStatus AssemblySession::RepairAndAcceptHarnessMaterial(uint32 compatibleMaterialId) noexcept
{
    const GenerationStatus status = StageWardrobe(mAcceptedOutfitState.ChoiceId, compatibleMaterialId, false, true);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    return AcceptWardrobeCandidate();
}

bool AssemblySession::TryUndoWardrobe() noexcept
{
    if (mUndoStack.IsEmpty())
    {
        return false;
    }
    const SavedOutfitState previous = mUndoStack[mUndoStack.GetSize() - 1];
    mUndoStack.RemoveLast();
    (void)mRedoStack.TryAdd(mAcceptedOutfitState);
    if (StageWardrobe(previous.ChoiceId, previous.HarnessOverrideMaterialId, false, false) != GenerationStatus::Success)
    {
        return false;
    }
    return AcceptWardrobeCandidate() == GenerationStatus::Success;
}

bool AssemblySession::TryRedoWardrobe() noexcept
{
    if (mRedoStack.IsEmpty())
    {
        return false;
    }
    const SavedOutfitState next = mRedoStack[mRedoStack.GetSize() - 1];
    mRedoStack.RemoveLast();
    (void)mUndoStack.TryAdd(mAcceptedOutfitState);
    if (StageWardrobe(next.ChoiceId, next.HarnessOverrideMaterialId, false, false) != GenerationStatus::Success)
    {
        return false;
    }
    return AcceptWardrobeCandidate() == GenerationStatus::Success;
}

GenerationStatus AssemblySession::ProbeMissingChoice(bool hasFallback,
                                                     ResolvedWardrobe& outResolved,
                                                     WardrobeDiagnostic& outDiagnostic) noexcept
{
    const WardrobeCatalog catalog = MakeWardrobeCatalog(false, hasFallback);
    return TryResolveWardrobeChoice(catalog,
                                    OUTFIT_MISSING_CHOICE,
                                    {},
                                    mWardrobeCache,
                                    outResolved,
                                    outDiagnostic,
                                    nullptr);
}

GenerationStatus AssemblySession::StageAquaticVariant(AquaticPreset preset) noexcept
{
    const uint32 variantId = preset == AquaticPreset::ReefRunner ? 1U : (preset == AquaticPreset::DeepKeel ? 2U : 3U);
    const std::string_view label = preset == AquaticPreset::ReefRunner
                                       ? "reef-runner"
                                       : (preset == AquaticPreset::DeepKeel ? "deep-keel" : "oversized-depth");
    AquaticVariantCook candidate;
    AquaticDiagnostic diagnostic;
    const GenerationStatus cookStatus =
        TryCookAquaticVariant(variantId, label, MakeAquaticParameters(preset), candidate, diagnostic);
    if (cookStatus != GenerationStatus::Success)
    {
        mAquaticDiagnostic = diagnostic;
        mHasAquaticError = true;
        return cookStatus;
    }
    AquaticSwimEvaluation evaluation;
    const GenerationStatus swimStatus =
        TryEvaluateAquaticSwimLoop(candidate, mSwimClip, SWIM_EVALUATION_SAMPLES, evaluation, diagnostic);
    if (swimStatus != GenerationStatus::Success)
    {
        mAquaticDiagnostic = diagnostic;
        mHasAquaticError = true;
        return swimStatus;
    }
    mAcceptedAquatic = static_cast<AquaticVariantCook&&>(candidate);
    mAcceptedSwim = static_cast<AquaticSwimEvaluation&&>(evaluation);
    mAquaticDiagnostic = {};
    mHasAquaticError = false;
    return GenerationStatus::Success;
}

GenerationStatus AssemblySession::StageChassis(bool hasDecorativeEdit, bool shouldViolateGroundClearance) noexcept
{
    CookedChassisAssembly candidate;
    ChassisDiagnostic diagnostic;
    const GenerationStatus status =
        TryAssembleChassis(MakeChassisSpec(hasDecorativeEdit, shouldViolateGroundClearance), candidate, diagnostic);
    if (status != GenerationStatus::Success)
    {
        mChassisDiagnostic = diagnostic;
        mHasChassisError = true;
        return status;
    }
    mAcceptedChassis = static_cast<CookedChassisAssembly&&>(candidate);
    mChassisDiagnostic = {};
    mHasChassisError = false;
    return GenerationStatus::Success;
}

bool AssemblySession::TrySave(std::string_view directory) const noexcept
{
    GenerationByteWriter stateWriter;
    stateWriter.WriteUInt32(CHOICE_STATE_MAGIC);
    stateWriter.WriteUInt32(CHOICE_STATE_VERSION);
    stateWriter.WriteUInt32(mAcceptedOutfitState.ChoiceId);
    stateWriter.WriteUInt32(mAcceptedOutfitState.HarnessOverrideMaterialId);
    if (stateWriter.HasFailed())
    {
        return false;
    }

    GenerationByteWriter wardrobeWriter;
    GenerationByteWriter aquaticWriter;
    GenerationByteWriter chassisWriter;
    if (TryWriteWardrobeBinary(mAcceptedWardrobe, wardrobeWriter) != GenerationStatus::Success ||
        TryWriteAquaticVariantBinary(mAcceptedAquatic, aquaticWriter) != GenerationStatus::Success ||
        TryWriteChassisBinary(mAcceptedChassis, chassisWriter) != GenerationStatus::Success)
    {
        return false;
    }

    return SaveBytes(directory, FILE_OUTFIT_STATE, stateWriter.GetBytes()) &&
           SaveBytes(directory, FILE_WARDROBE, wardrobeWriter.GetBytes()) &&
           SaveBytes(directory, FILE_AQUATIC, aquaticWriter.GetBytes()) &&
           SaveBytes(directory, FILE_CHASSIS, chassisWriter.GetBytes());
}

bool AssemblySession::TryLoad(std::string_view directory) noexcept
{
    content::Bytes stateBytes;
    content::Bytes wardrobeBytes;
    content::Bytes aquaticBytes;
    content::Bytes chassisBytes;
    if (content::ReadFile(directory, FILE_OUTFIT_STATE, MAX_ASSEMBLY_FILE_BYTES, stateBytes) != content::Status::Ok ||
        content::ReadFile(directory, FILE_WARDROBE, MAX_ASSEMBLY_FILE_BYTES, wardrobeBytes) != content::Status::Ok ||
        content::ReadFile(directory, FILE_AQUATIC, MAX_ASSEMBLY_FILE_BYTES, aquaticBytes) != content::Status::Ok ||
        content::ReadFile(directory, FILE_CHASSIS, MAX_ASSEMBLY_FILE_BYTES, chassisBytes) != content::Status::Ok)
    {
        return false;
    }

    GenerationByteReader stateReader({stateBytes.Data().data(), stateBytes.Data().size()});
    const uint32 magic = stateReader.ReadUInt32();
    const uint32 version = stateReader.ReadUInt32();
    const uint32 choiceId = stateReader.ReadUInt32();
    const uint32 harnessOverride = stateReader.ReadUInt32();
    if (stateReader.HasFailed() || stateReader.IsAtEnd() == false || magic != CHOICE_STATE_MAGIC ||
        version != CHOICE_STATE_VERSION)
    {
        return false;
    }

    ResolvedWardrobe loadedWardrobe;
    AquaticVariantCook loadedAquatic;
    AquaticDiagnostic aquaticDiagnostic;
    CookedChassisAssembly loadedChassis;
    if (TryReadWardrobeBinary({wardrobeBytes.Data().data(), wardrobeBytes.Data().size()}, loadedWardrobe) !=
            GenerationStatus::Success ||
        TryReadAquaticVariantBinary({aquaticBytes.Data().data(), aquaticBytes.Data().size()},
                                    loadedAquatic,
                                    aquaticDiagnostic) != GenerationStatus::Success ||
        TryReadChassisBinary({chassisBytes.Data().data(), chassisBytes.Data().size()}, loadedChassis) !=
            GenerationStatus::Success)
    {
        return false;
    }

    // Re-resolve the saved choice against the catalog so stale/incompatible files are caught explicitly.
    if (StageWardrobe(choiceId, harnessOverride, false, false) != GenerationStatus::Success)
    {
        return false;
    }
    if (mCandidateWardrobe.ManifestDigest != loadedWardrobe.ManifestDigest)
    {
        mHasPendingWardrobe = false;
        return false;
    }
    AquaticSwimEvaluation loadedSwim;
    if (TryEvaluateAquaticSwimLoop(loadedAquatic, mSwimClip, SWIM_EVALUATION_SAMPLES, loadedSwim, aquaticDiagnostic) !=
        GenerationStatus::Success)
    {
        return false;
    }
    if (AcceptWardrobeCandidate() != GenerationStatus::Success)
    {
        return false;
    }
    mAcceptedAquatic = static_cast<AquaticVariantCook&&>(loadedAquatic);
    mAcceptedSwim = static_cast<AquaticSwimEvaluation&&>(loadedSwim);
    mAcceptedChassis = static_cast<CookedChassisAssembly&&>(loadedChassis);
    mHasAquaticError = false;
    mHasChassisError = false;
    return true;
}
} // namespace ludus::world_demo::assembly
