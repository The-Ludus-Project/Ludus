// Writes a placed kit assembly as a default World document. The Editor owns that schema
// (apps/editor/resources/world/world.schema.json and WorldDocument); its tests open the documents written here.
#include "internal/kit_source.h"

#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <span>

namespace ludus::content::environment_pack
{
namespace
{
namespace math = foundation::math;
namespace identity = foundation::identity;

constexpr std::string_view DEFAULT_WORLD_SCHEMA = "ludus.world.default.v1";
constexpr float64 EYE_HEIGHT_METRES = 1.6;
constexpr float64 WALK_SPEED_METRES_PER_SECOND = 3.0;
/// Vertical field of view of the start view: 60 degrees.
constexpr float64 VIEW_DEGREES = 60.0;
/// Overview used by an assembly without a route.
constexpr math::Vector3d OVERVIEW_EYE_WORLD{20, 15, 30};
/// Midmorning sun: the light's -Z axis points this far below the horizon and to the side.
constexpr float64 SUN_PITCH_DEGREES = -50.0;
constexpr float64 SUN_YAW_DEGREES = 30.0;
constexpr float64 SUN_INTENSITY_LUX = 3.0;
/// Values the World schema requires of every light although a directional light ignores them.
constexpr float64 UNUSED_LIGHT_RANGE_METRES = 10.0;
constexpr float64 UNUSED_LIGHT_INNER_DEGREES = 25.0;
constexpr float64 UNUSED_LIGHT_OUTER_DEGREES = 30.0;

using UuidText = foundation::StaticArray<char, identity::UUID_TEXT_LENGTH>;

/// Pose a character starts from.
struct ViewPose final
{
    math::Vector3d EyeWorld{};
    math::Vector3d TargetWorld{};
};

[[nodiscard]] ViewPose MakeStartView(const KitLayout& layout) noexcept
{
    if (layout.Walk.IsEmpty() == true)
    {
        return { .EyeWorld = OVERVIEW_EYE_WORLD };
    }
    const math::Vector3d eyeOffset{0, EYE_HEIGHT_METRES, 0};
    ViewPose pose
    {
        .EyeWorld = layout.Walk[0] + eyeOffset,
        .TargetWorld = layout.Walk[0] + eyeOffset + math::Vector3d{0, 0, -1},
    };
    for (const math::Vector3d& point : layout.Walk)
    {
        const math::Vector3d step = point - layout.Walk[0];
        if (math::Abs(step.X) + math::Abs(step.Z) > KIT_JOINT_TOLERANCE_METRES)
        {
            pose.TargetWorld = {point.X, pose.EyeWorld.Y, point.Z};
            break;
        }
    }
    return pose;
}

/// What an ID identifies. Placement names are free, so a placement may be called "sun" beside the World's own Sun.
enum class IdentityKind : uint8
{
    Scene,
    Sun,
    Player,
    Piece,
};

/// Writes one World; every ID follows from the seed, the assembly, the kind of entity and its name.
class WorldWriter final
{
public:
    WorldWriter(const ConstructionKit& kit,
                const KitAssembly& assembly,
                const KitLayout& layout,
                const KitWorldOptions& options,
                CanonicalWriter& inoutWriter) noexcept
        : mKit(kit), mAssembly(assembly), mLayout(layout), mOptions(options), mWriter(inoutWriter)
    {
    }

    void Write() noexcept
    {
        mWriter.BeginObject();
        mWriter.Key("version");
        mWriter.Integer(1);
        mWriter.Member("schema", DEFAULT_WORLD_SCHEMA);
        writeScene();
        mWriter.Key("entities");
        mWriter.BeginArray();
        if (mOptions.HasSun == true)
        {
            writeSun();
        }
        if (mOptions.HasPlayer == true && mLayout.Walk.IsEmpty() == false)
        {
            writePlayer();
        }
        for (const KitPlacedPiece& placed : mLayout.Pieces)
        {
            writePiece(placed);
        }
        mWriter.EndArray();
        mWriter.EndObject();
    }

private:
    /// RFC 9562 version 8 UUID: the first bytes of a SHA-256 over the kind, the seed, the assembly, the name and the
    /// part. Only pieces have a name and parts.
    [[nodiscard]] UuidText makeId(IdentityKind kind, std::string_view name = {}, usize part = 0) const noexcept
    {
        constexpr uint8 VERSION_MASK = 0x0f;
        constexpr uint8 VERSION_BITS = 0x80;
        content::Hasher hasher;
        const UnsignedText kindText = FormatUnsigned(static_cast<usize>(kind));
        const UnsignedText partText = FormatUnsigned(part);
        for (const std::string_view text : {std::string_view("ludus.kit"),
                                            kindText.GetView(),
                                            mOptions.IdentitySeed,
                                            mAssembly.Id.GetView(),
                                            name,
                                            partText.GetView()})
        {
            static constexpr uint8 SEPARATOR = 0;
            // SHA-256 admits far more input than these bounded texts.
            static_cast<void>(hasher.Add({reinterpret_cast<const uint8*>(text.data()), text.size()}));
            static_cast<void>(hasher.Add({&SEPARATOR, 1}));
        }
        const content::Digest digest = hasher.Finish();
        identity::Uuid uuid{};
        for (usize i = 0; i < identity::UUID_BYTE_COUNT; ++i)
        {
            uuid.Bytes[i] = digest.Data[i];
        }
        uint8& version = uuid.Bytes[identity::UUID_VERSION_BYTE_INDEX];
        uint8& variant = uuid.Bytes[identity::UUID_VARIANT_BYTE_INDEX];
        version = static_cast<uint8>((version & VERSION_MASK) | VERSION_BITS);
        variant = static_cast<uint8>((variant & ~identity::UUID_VARIANT_MASK) | identity::UUID_STANDARD_VARIANT_BITS);
        UuidText text{};
        const identity::UuidStatus status = identity::FormatUuid(uuid, text.GetData(), text.GetSize());
        static_cast<void>(status);
        return text;
    }

    void writeId(std::string_view key, const UuidText& text) noexcept
    {
        mWriter.Member(key, std::string_view(text.GetData(), text.GetSize()));
    }

    void writeScene() noexcept
    {
        const ViewPose view = MakeStartView(mLayout);
        mWriter.Key("scene");
        mWriter.BeginObject();
        mWriter.Key("version");
        mWriter.Integer(1);
        writeId("id", makeId(IdentityKind::Scene));
        mWriter.Member("name", mAssembly.Id.GetView());
        mWriter.Member("profile", scene_cook::LEVEL_PROFILE);
        mWriter.Key("camera");
        mWriter.BeginObject();
        WriteVector(mWriter, "eye", view.EyeWorld);
        WriteVector(mWriter, "target", view.TargetWorld);
        WriteVector(mWriter, "up", {0, 1, 0});
        WriteNumber(mWriter, "fov", math::DegreesToRadians(VIEW_DEGREES));
        mWriter.EndObject();
        mWriter.Key("imports");
        mWriter.BeginArray();
        mWriter.EndArray();
        mWriter.EndObject();
    }

    void writeTransform(const math::Vector3d& positionWorld, float64 pitchDegrees, float64 yawDegrees) noexcept
    {
        mWriter.Key("transform");
        mWriter.BeginObject();
        WriteNumber(mWriter, "x", positionWorld.X);
        WriteNumber(mWriter, "y", positionWorld.Y);
        WriteNumber(mWriter, "z", positionWorld.Z);
        WriteNumber(mWriter, "rx", pitchDegrees);
        WriteNumber(mWriter, "ry", yawDegrees);
        WriteNumber(mWriter, "rz", 0);
        WriteNumber(mWriter, "sx", 1);
        WriteNumber(mWriter, "sy", 1);
        WriteNumber(mWriter, "sz", 1);
        mWriter.EndObject();
    }

    void writeFlag(std::string_view name, bool isSet) noexcept
    {
        mWriter.Key(name);
        mWriter.Boolean(isSet);
    }

    void writeSun() noexcept
    {
        mWriter.BeginObject();
        writeId("id", makeId(IdentityKind::Sun));
        mWriter.Member("name", "Sun");
        mWriter.Key("components");
        mWriter.BeginObject();
        writeTransform({}, SUN_PITCH_DEGREES, SUN_YAW_DEGREES);
        mWriter.Key("light");
        mWriter.BeginObject();
        mWriter.Member("kind", "directional");
        writeFlag("enabled", true);
        WriteNumber(mWriter, "r", 1);
        WriteNumber(mWriter, "g", 1);
        WriteNumber(mWriter, "b", 1);
        WriteNumber(mWriter, "intensity", SUN_INTENSITY_LUX);
        WriteNumber(mWriter, "range", UNUSED_LIGHT_RANGE_METRES);
        WriteNumber(mWriter, "innerAngle", UNUSED_LIGHT_INNER_DEGREES);
        WriteNumber(mWriter, "outerAngle", UNUSED_LIGHT_OUTER_DEGREES);
        mWriter.EndObject();
        mWriter.EndObject();
        mWriter.EndObject();
    }

    void writePlayer() noexcept
    {
        const ViewPose view = MakeStartView(mLayout);
        const math::Vector3d forward = view.TargetWorld - view.EyeWorld;
        mWriter.BeginObject();
        writeId("id", makeId(IdentityKind::Player));
        mWriter.Member("name", "First Person Player");
        mWriter.Key("components");
        mWriter.BeginObject();
        writeTransform(view.EyeWorld, 0, math::RadiansToDegrees(math::Atan2(-forward.X, -forward.Z)));
        mWriter.Key("firstPersonPlayer");
        mWriter.BeginObject();
        WriteNumber(mWriter, "speed", WALK_SPEED_METRES_PER_SECOND);
        mWriter.EndObject();
        mWriter.EndObject();
        mWriter.EndObject();
    }

    void writePiece(const KitPlacedPiece& placed) noexcept
    {
        const KitPlacement& placement = mAssembly.Placements[placed.Placement];
        const KitPiece& piece = mKit.Pieces[placed.Piece];
        // The parts after the first are placed relative to it.
        const KitPlacedPiece relative{};
        for (usize i = 0; i < piece.Parts.GetSize(); ++i)
        {
            const KitPart& part = piece.Parts[i];
            content::MessageText name{};
            const KitPlacedPiece& pose = i == 0 ? placed : relative;
            AssignParts(name, {placement.Id, i == 0 ? "" : " ", i == 0 ? std::string_view() : part.Surface.GetView()});
            mWriter.BeginObject();
            writeId("id", makeId(IdentityKind::Piece, placement.Id.GetView(), i));
            mWriter.Member("name", name.View());
            mWriter.Key("components");
            mWriter.BeginObject();
            mWriter.Key("renderable");
            mWriter.BeginObject();
            mWriter.Member("mesh", part.Mesh.View());
            mWriter.Member("material", mKit.Surfaces[FindById(mKit.Surfaces, part.Surface.GetView())].Material.View());
            writeFlag("visible", true);
            if (i == 0)
            {
                mWriter.Member("parent", "");
            }
            else
            {
                writeId("parent", makeId(IdentityKind::Piece, placement.Id.GetView()));
            }
            foundation::StaticArray<float64, KIT_BASIS_ELEMENTS> basis{};
            GetKitGradeBasis(pose, basis);
            mWriter.Key("basis");
            mWriter.BeginArray();
            for (const float64 element : basis)
            {
                mWriter.Number(element);
            }
            mWriter.EndArray();
            WriteVector(mWriter, "position", pose.PositionWorld);
            WriteVector(mWriter, "rotation", {0, pose.YawDegrees, 0});
            WriteVector(mWriter, "scale", {1, 1, 1});
            mWriter.EndObject();
            if (part.IsSolid == true)
            {
                mWriter.Key("staticCollider");
                mWriter.BeginObject();
                mWriter.EndObject();
            }
            mWriter.EndObject();
            mWriter.EndObject();
        }
    }

    const ConstructionKit& mKit;
    const KitAssembly& mAssembly;
    const KitLayout& mLayout;
    const KitWorldOptions& mOptions;
    CanonicalWriter& mWriter;
};

/// Whether every index and surface the writer follows exists.
[[nodiscard]] bool IsLayoutOf(const ConstructionKit& kit, const KitAssembly& assembly, const KitLayout& layout) noexcept
{
    bool isValid = layout.Pieces.GetSize() == assembly.Placements.GetSize();
    for (const KitPlacedPiece& placed : layout.Pieces)
    {
        isValid =
            isValid == true && placed.Placement < assembly.Placements.GetSize() && placed.Piece < kit.Pieces.GetSize();
        if (isValid == false)
        {
            return false;
        }
        for (const KitPart& part : kit.Pieces[placed.Piece].Parts)
        {
            isValid = isValid == true && FindById(kit.Surfaces, part.Surface.GetView()) < kit.Surfaces.GetSize();
        }
    }
    return isValid;
}
} // namespace

PackStatus TryWriteKitWorld(const ConstructionKit& kit,
                            const KitAssembly& assembly,
                            const KitLayout& layout,
                            const KitWorldOptions& options,
                            foundation::Array<uint8>& outBytes) noexcept
{
    if (IsLayoutOf(kit, assembly, layout) == false)
    {
        return PackStatus::InvalidArgument;
    }
    const auto write = [&](CanonicalWriter& inoutWriter) noexcept {
        WorldWriter writer(kit, assembly, layout, options, inoutWriter);
        writer.Write();
    };
    return TryWriteCanonical(write, outBytes);
}
} // namespace ludus::content::environment_pack
