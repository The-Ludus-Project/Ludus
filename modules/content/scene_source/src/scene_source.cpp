#include <ludus/content/scene_source/scene_source.h>

#include "internal/material_program_compiler.h"

#include <ludus/content/camera_source/physical_camera_source.h>
#include <ludus/content/scene_format/luscn.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <initializer_list>

namespace ludus::content::scene_source
{
namespace
{
using foundation::Array;
using foundation::StaticArray;
using foundation::String;
using foundation::StringStatus;
using foundation::parsing::JsonDocument;
using foundation::parsing::JsonLimits;
using foundation::parsing::JsonValue;
using foundation::parsing::ParseError;
using foundation::parsing::ParseStatus;
namespace math = foundation::math;

/// Components of a JSON position, colour or direction array.
constexpr usize VECTOR_COMPONENT_COUNT = 3;
/// Fewest corners of a polygon.
constexpr usize MIN_POLYGON_VERTICES = 3;
/// Deepest container nesting a valid document uses: root, objects, object, positions, position.
constexpr usize MAX_DOCUMENT_DEPTH = 8;
/// Most members of any object the format defines.
constexpr usize MAX_DOCUMENT_MEMBERS = 16;
/// Every JSON value takes at least two bytes of text ("0,"), which bounds the value count.
constexpr usize MAX_DOCUMENT_VALUES = MAX_SCENE_SOURCE_BYTES / 2;
/// yyjson stores about 16 bytes per value besides its copy of the input.
constexpr usize MAX_DOCUMENT_WORKSPACE_BYTES = MAX_DOCUMENT_VALUES * 16 + MAX_SCENE_SOURCE_BYTES * 2;
/// A polygon is planar when every corner lies within this fraction of its longest edge
/// of the plane through its first corner; dimensionless.
constexpr float64 PLANARITY_TOLERANCE = 1e-9;
/// A polygon is strictly convex when, for every edge, the sine of the angle at which each
/// other corner lies to its left exceeds this; dimensionless. Rejects collinear corners.
constexpr float64 CONVEXITY_SINE_TOLERANCE = 1e-9;
/// The camera's up direction must leave at least this sine with its view direction.
constexpr float64 CAMERA_UP_SINE_TOLERANCE = 1e-6;
/// An aperture's up and normal directions are perpendicular when the cosine between
/// them is at most this; dimensionless.
constexpr float64 APERTURE_AXIS_COSINE_TOLERANCE = 1e-9;
/// Exclusive upper bound of the vertical field of view, in degrees.
constexpr float64 MAX_VERTICAL_FOV_DEGREES = 180.0;
/// Largest finite binary64 value: the open upper bound of emitted radiance.
constexpr float64 MAX_FINITE_FLOAT64 = 1.7976931348623157e308;
/// Longest JSON path kept for a diagnostic; half a message, leaving room for its text.
constexpr usize MAX_PATH_BYTES = MAX_MESSAGE_BYTES / 2;
constexpr std::string_view DIFFUSE_MODEL = "diffuse";
constexpr std::string_view METALLIC_ROUGHNESS_MODEL = "metallic_roughness";
constexpr std::string_view MEDIUM_INTERFACE_MODEL = "medium_interface";
constexpr std::string_view HAIR_CARD_MODEL = "hair_card";
constexpr std::string_view SKIN_MODEL = "skin";
constexpr std::string_view COATED_CONDUCTOR_MODEL = "coated_conductor";
/// The one supported medium type: constant absorption without scattering or emission.
constexpr std::string_view HOMOGENEOUS_MEDIUM_TYPE = "homogeneous";
/// The one supported light type: an isotropic point emitter.
constexpr std::string_view POINT_LIGHT_TYPE = "point";

/// @brief Bounded JSON path of the member being read, for diagnostics.
class JsonPath final
{
public:
    JsonPath() noexcept = default;
    JsonPath(const JsonPath& parent, std::string_view member) noexcept : JsonPath(parent)
    {
        if (mLength != 0)
        {
            append(".");
        }
        append(member);
    }
    JsonPath(const JsonPath& parent, usize index) noexcept : JsonPath(parent)
    {
        append("[");
        StaticArray<char, MAX_INDEX_DIGITS> digits{};
        usize count = 0;
        do
        {
            digits[count] = static_cast<char>('0' + index % DECIMAL_BASE);
            index /= DECIMAL_BASE;
            ++count;
        } while (index != 0 && count < MAX_INDEX_DIGITS);
        while (count != 0)
        {
            --count;
            append(std::string_view(&digits[count], 1));
        }
        append("]");
    }

    [[nodiscard]] LUDUS_INLINE std::string_view GetView() const noexcept
    {
        return std::string_view(mText.GetData(), mLength);
    }

private:
    static constexpr usize MAX_INDEX_DIGITS = 20;
    static constexpr usize DECIMAL_BASE = 10;

    void append(std::string_view text) noexcept
    {
        for (const char item : text)
        {
            if (mLength == mText.GetSize())
            {
                return;
            }
            mText[mLength] = item;
            ++mLength;
        }
    }

    StaticArray<char, MAX_PATH_BYTES> mText{};
    usize mLength = 0;
};

/// @brief Records the first failure of one parse.
class Failure final
{
public:
    explicit Failure(SceneSourceError& outError) noexcept : mError(outError) {}

    /// Record `what` at `path` and return `status`.
    SceneSourceStatus Fail(SceneSourceStatus status, std::string_view what, const JsonPath& path) noexcept
    {
        mError.Status = status;
        StaticArray<char, MAX_MESSAGE_BYTES> text{};
        usize size = 0;
        const std::string_view location = path.GetView();
        for (const std::string_view part :
             {location, location.empty() == true ? std::string_view{} : std::string_view(": "), what})
        {
            for (const char item : part)
            {
                if (size == text.GetSize())
                {
                    break;
                }
                text[size] = item;
                ++size;
            }
        }
        // The bounded copy above never exceeds MessageText's capacity.
        [[maybe_unused]] const bool isSet = mError.Message.Set(std::string_view(text.GetData(), size));
        LUDUS_ASSERT(isSet == true);
        return status;
    }

private:
    SceneSourceError& mError;
};

/// Reject members outside `allowed` and report the first of `required` that is missing.
[[nodiscard]] SceneSourceStatus CheckMembers(JsonValue value,
                                             std::initializer_list<std::string_view> required,
                                             std::initializer_list<std::string_view> optional,
                                             const JsonPath& path,
                                             Failure& inoutFailure) noexcept
{
    if (value.Object() == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be an object", path);
    }
    for (usize i = 0; i < value.MemberCount(); ++i)
    {
        std::string_view key;
        JsonValue member;
        [[maybe_unused]] const bool isMember = value.MemberAt(i, key, member);
        LUDUS_ASSERT(isMember == true);
        bool isKnown = false;
        for (const std::initializer_list<std::string_view>& names : {required, optional})
        {
            for (const std::string_view name : names)
            {
                isKnown = isKnown == true || name == key;
            }
        }
        if (isKnown == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed, "unknown member", JsonPath(path, key));
        }
    }
    for (const std::string_view name : required)
    {
        if (value.Get(name).Valid() == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed, "missing member", JsonPath(path, name));
        }
    }
    return SceneSourceStatus::Success;
}

[[nodiscard]] SceneSourceStatus
ReadNumber(JsonValue value, const JsonPath& path, Failure& inoutFailure, float64& outNumber) noexcept
{
    float64 number = 0.0;
    if (value.Number(number) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a number", path);
    }
    if (math::IsFinite(number) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "must be finite", path);
    }
    outNumber = number;
    return SceneSourceStatus::Success;
}

/// Failure message of a number outside its range, for fields whose repair needs no explanation.
constexpr std::string_view OUT_OF_RANGE = "is out of range";

/// Read a number in [minimum, maximum]; outOfRangeMessage names the range and its repair.
[[nodiscard]] SceneSourceStatus ReadBoundedNumber(JsonValue value,
                                                  float64 minimum,
                                                  float64 maximum,
                                                  const JsonPath& path,
                                                  Failure& inoutFailure,
                                                  float64& outNumber,
                                                  std::string_view outOfRangeMessage = OUT_OF_RANGE) noexcept
{
    float64 number = 0.0;
    const SceneSourceStatus status = ReadNumber(value, path, inoutFailure, number);
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    if (number < minimum || number > maximum)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, outOfRangeMessage, path);
    }
    outNumber = number;
    return SceneSourceStatus::Success;
}

/// Read an array of three numbers, each in [minimum, maximum]; outOfRangeMessage names the range and its repair.
[[nodiscard]] SceneSourceStatus ReadVector(JsonValue value,
                                           float64 minimum,
                                           float64 maximum,
                                           const JsonPath& path,
                                           Failure& inoutFailure,
                                           math::Vector3d& outVector,
                                           std::string_view outOfRangeMessage = OUT_OF_RANGE) noexcept
{
    if (value.Array() == false || value.Count() != VECTOR_COMPONENT_COUNT)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be an array of three numbers", path);
    }
    StaticArray<float64, VECTOR_COMPONENT_COUNT> components{};
    for (usize i = 0; i < VECTOR_COMPONENT_COUNT; ++i)
    {
        const SceneSourceStatus status = ReadBoundedNumber(value.At(i),
                                                           minimum,
                                                           maximum,
                                                           JsonPath(path, i),
                                                           inoutFailure,
                                                           components[i],
                                                           outOfRangeMessage);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
    }
    outVector = {components[0], components[1], components[2]};
    return SceneSourceStatus::Success;
}

/// Read a string of at most MAX_SCENE_SOURCE_TEXT_BYTES; empty strings are rejected unless allowed.
[[nodiscard]] SceneSourceStatus
ReadText(JsonValue value, bool canBeEmpty, const JsonPath& path, Failure& inoutFailure, String& outText) noexcept
{
    std::string_view text;
    if (value.String(text) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a string", path);
    }
    if (text.empty() == true && canBeEmpty == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "must not be empty", path);
    }
    if (text.size() > MAX_SCENE_SOURCE_TEXT_BYTES)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit, "is too long", path);
    }
    if (outText.TryAssign(text) != StringStatus::Ok)
    {
        return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the text", path);
    }
    return SceneSourceStatus::Success;
}

/// Read the camera's `vertical_fov_degrees` and optional `physical` block; one of them supplies the field of view.
[[nodiscard]] SceneSourceStatus
ReadFieldOfView(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceCamera& inoutCamera) noexcept
{
    const JsonPath fovPath(path, "vertical_fov_degrees");
    const JsonValue fov = value.Get("vertical_fov_degrees");
    const JsonValue physical = value.Get(camera_source::PHYSICAL_CAMERA_MEMBER);
    camera_source::CameraVerticalFov verticalFov;
    if (fov.Valid() == true)
    {
        float64 degrees = 0.0;
        const SceneSourceStatus status = ReadNumber(fov, fovPath, inoutFailure, degrees);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
        if (degrees <= 0.0 || degrees >= MAX_VERTICAL_FOV_DEGREES)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "must be in (0, 180)", fovPath);
        }
        inoutCamera.VerticalFovRadians = math::DegreesToRadians(degrees);
        verticalFov =
        {
            .Role = camera_source::VerticalFovRole::Authored,
            .Radians = static_cast<float32>(inoutCamera.VerticalFovRadians),
        };
    }
    if (physical.Valid() == false)
    {
        return fov.Valid() == true ? SceneSourceStatus::Success
                                   : inoutFailure.Fail(SceneSourceStatus::Malformed, "missing member", fovPath);
    }
    camera_source::PhysicalCameraSourceError error;
    const camera_source::PhysicalCameraSourceStatus status =
        camera_source::ReadPhysicalCamera(physical, verticalFov, inoutCamera.Physical, error);
    if (status != camera_source::PhysicalCameraSourceStatus::Success)
    {
        const JsonPath physicalPath(path, camera_source::PHYSICAL_CAMERA_MEMBER);
        return inoutFailure.Fail(
            status == camera_source::PhysicalCameraSourceStatus::Malformed ? SceneSourceStatus::Malformed
                                                                           : SceneSourceStatus::InvalidValue,
            error.Message.GetView(),
            error.Member.IsEmpty() == true ? physicalPath : JsonPath(physicalPath, error.Member.GetView()));
    }
    inoutCamera.HasPhysicalSettings = true;
    if (fov.Valid() == false)
    {
        inoutCamera.VerticalFovRadians =
            static_cast<float64>(camera_source::ComputeStoredVerticalFov(inoutCamera.Physical));
    }
    return SceneSourceStatus::Success;
}

[[nodiscard]] SceneSourceStatus
ReadCamera(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceCamera& outCamera) noexcept
{
    SceneSourceStatus status = CheckMembers(value,
                                            {"eye", "target", "up"},
                                            {"vertical_fov_degrees", camera_source::PHYSICAL_CAMERA_MEMBER},
                                            path,
                                            inoutFailure);
    SourceCamera camera;
    camera.IsPresent = true;
    const float64 limit = MAX_SCENE_SOURCE_COORDINATE_METRES;
    if (status == SceneSourceStatus::Success)
    {
        status = ReadVector(value.Get("eye"), -limit, limit, JsonPath(path, "eye"), inoutFailure, camera.EyeWorld);
    }
    if (status == SceneSourceStatus::Success)
    {
        status =
            ReadVector(value.Get("target"), -limit, limit, JsonPath(path, "target"), inoutFailure, camera.TargetWorld);
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadVector(value.Get("up"), -limit, limit, JsonPath(path, "up"), inoutFailure, camera.UpWorld);
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadFieldOfView(value, path, inoutFailure, camera);
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    const math::Vector3d viewWorld = camera.TargetWorld - camera.EyeWorld;
    const float64 viewLength = math::Length(viewWorld);
    const float64 upLength = math::Length(camera.UpWorld);
    if (viewLength <= 0.0)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "must differ from eye", JsonPath(path, "target"));
    }
    if (upLength <= 0.0 ||
        math::Length(math::Cross(viewWorld, camera.UpWorld)) <= CAMERA_UP_SINE_TOLERANCE * viewLength * upLength)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "must not be parallel to the view direction",
                                 JsonPath(path, "up"));
    }
    outCamera = camera;
    return SceneSourceStatus::Success;
}

[[nodiscard]] SceneSourceStatus
ReadEmission(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceMaterial& inoutMaterial) noexcept
{
    SceneSourceStatus status = CheckMembers(value, {"radiance"}, {"two_sided", "mode"}, path, inoutFailure);
    if (status == SceneSourceStatus::Success)
    {
        // The cooked format bounds emission; the source format only requires finite nonnegative radiance.
        status = ReadVector(value.Get("radiance"),
                            0.0,
                            MAX_FINITE_FLOAT64,
                            JsonPath(path, "radiance"),
                            inoutFailure,
                            inoutMaterial.EmittedRadiance);
    }
    const JsonValue twoSided = value.Get("two_sided");
    if (status == SceneSourceStatus::Success && twoSided.Valid() == true &&
        twoSided.Boolean(inoutMaterial.IsEmissionTwoSided) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a boolean", JsonPath(path, "two_sided"));
    }
    const JsonValue mode = value.Get("mode");
    if (status == SceneSourceStatus::Success && mode.Valid() == true)
    {
        std::string_view name;
        if (mode.String(name) == false || (name != "physical" && name != "display_only"))
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "must be physical or display_only",
                                     JsonPath(path, "mode"));
        }
        inoutMaterial.IsEmissionDisplayOnly = name == "display_only";
    }
    return status;
}

/// Read a rough conductor object: an isotropic GGX alpha and either positive RGB indices with nonnegative extinction
/// or, when canNameIndexSpectrum, a measured `"index_spectrum"` (silver, aluminium, gold or copper) in their place.
[[nodiscard]] SceneSourceStatus ReadRoughConductor(JsonValue conductor,
                                                   const JsonPath& conductorPath,
                                                   bool canNameIndexSpectrum,
                                                   Failure& inoutFailure,
                                                   SourceRoughConductor& outConductor) noexcept
{
    const bool hasIndexSpectrum = canNameIndexSpectrum == true && conductor.Get("index_spectrum").Valid() == true;
    SceneSourceStatus status =
        hasIndexSpectrum == true ? CheckMembers(conductor, {"alpha", "index_spectrum"}, {}, conductorPath, inoutFailure)
                                 : CheckMembers(conductor, {"alpha", "eta", "k"}, {}, conductorPath, inoutFailure);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadBoundedNumber(conductor.Get("alpha"),
                                   static_cast<float64>(scene_format::MIN_MATERIAL_ALPHA),
                                   1.0,
                                   JsonPath(conductorPath, "alpha"),
                                   inoutFailure,
                                   outConductor.Alpha,
                                   "must be in [0.0001, 1]; use 0.0001 for a mirror-like conductor");
    }
    if (status == SceneSourceStatus::Success && hasIndexSpectrum == true)
    {
        std::string_view name;
        scene_format::ConductorSpectrum spectrum = scene_format::ConductorSpectrum::None;
        if (conductor.Get("index_spectrum").String(name) == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                     "must be a string",
                                     JsonPath(conductorPath, "index_spectrum"));
        }
        if (scene_format::TryFindConductorSpectrum(name, spectrum) == false ||
            spectrum == scene_format::ConductorSpectrum::None)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "must be silver, aluminium, gold or copper; author eta and k for other metals",
                                     JsonPath(conductorPath, "index_spectrum"));
        }
        scene_format::MaterialScattering scattering;
        scene_format::SetConductorSpectrumRgbIndex(spectrum, scattering);
        outConductor.IndexSpectrum = spectrum;
        outConductor.Eta = {static_cast<float64>(scattering.Eta[0]),
                            static_cast<float64>(scattering.Eta[1]),
                            static_cast<float64>(scattering.Eta[2])};
        outConductor.Extinction = {static_cast<float64>(scattering.K[0]),
                                   static_cast<float64>(scattering.K[1]),
                                   static_cast<float64>(scattering.K[2])};
        return status;
    }
    constexpr float64 MAXIMUM = static_cast<float64>(scene_format::MAX_MATERIAL_OPTICAL_CONSTANT);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadVector(conductor.Get("eta"),
                            0.0,
                            MAXIMUM,
                            JsonPath(conductorPath, "eta"),
                            inoutFailure,
                            outConductor.Eta,
                            "must be in (0, 10000]");
    }
    if (status == SceneSourceStatus::Success &&
        (static_cast<float32>(outConductor.Eta.X) <= 0 || static_cast<float32>(outConductor.Eta.Y) <= 0 ||
         static_cast<float32>(outConductor.Eta.Z) <= 0))
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "requires positive RGB indices",
                                 JsonPath(conductorPath, "eta"));
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadVector(conductor.Get("k"),
                            0.0,
                            MAXIMUM,
                            JsonPath(conductorPath, "k"),
                            inoutFailure,
                            outConductor.Extinction,
                            "must be in [0, 10000]; use 0 for a nonabsorbing index");
    }
    return status;
}

[[nodiscard]] SceneSourceStatus
ReadMix(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceMaterial& inoutMaterial) noexcept
{
    SceneSourceStatus status = ReadBoundedNumber(value.Get("weight"),
                                                 0.0,
                                                 1.0,
                                                 JsonPath(path, "weight"),
                                                 inoutFailure,
                                                 inoutMaterial.MixWeight);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadRoughConductor(value.Get("conductor"),
                                    JsonPath(path, "conductor"),
                                    true,
                                    inoutFailure,
                                    inoutMaterial.Conductor);
    }
    return status;
}

/// Read a coated conductor's `coat` and `conductor`. The coat admits the reference coating domain: a GGX alpha of
/// at least LUDUS_COATING_MIN_ALPHA (a smaller alpha needs a delta interface) and an index of at least one.
[[nodiscard]] SceneSourceStatus ReadCoatedConductor(JsonValue value,
                                                    const JsonPath& path,
                                                    Failure& inoutFailure,
                                                    SourceMaterial& inoutMaterial) noexcept
{
    const JsonPath coatPath(path, "coat");
    const JsonValue coat = value.Get("coat");
    SceneSourceStatus status = CheckMembers(coat, {"alpha", "eta", "thickness"}, {}, coatPath, inoutFailure);
    constexpr float64 MAXIMUM = static_cast<float64>(scene_format::MAX_MATERIAL_OPTICAL_CONSTANT);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadBoundedNumber(coat.Get("alpha"),
                                   static_cast<float64>(scene_format::LUDUS_COATING_MIN_ALPHA),
                                   1.0,
                                   JsonPath(coatPath, "alpha"),
                                   inoutFailure,
                                   inoutMaterial.Coat.Alpha,
                                   "must be in [0.001, 1]; a smoother coat needs a delta interface, so use 0.001");
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadBoundedNumber(coat.Get("eta"),
                                   1.0,
                                   MAXIMUM,
                                   JsonPath(coatPath, "eta"),
                                   inoutFailure,
                                   inoutMaterial.Coat.Eta,
                                   "must be in [1, 10000]; use 1.5 for a clear varnish or 1 for no coat");
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadBoundedNumber(coat.Get("thickness"),
                                   0.0,
                                   MAXIMUM,
                                   JsonPath(coatPath, "thickness"),
                                   inoutFailure,
                                   inoutMaterial.Coat.Thickness,
                                   "must be in [0, 10000]; use 0 for a coat that absorbs nothing");
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadRoughConductor(value.Get("conductor"),
                                    JsonPath(path, "conductor"),
                                    false,
                                    inoutFailure,
                                    inoutMaterial.Conductor);
    }
    return status;
}

[[nodiscard]] SceneSourceStatus
ReadProjectBrdf(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceProjectBrdf& outBrdf) noexcept
{
    SceneSourceStatus status =
        CheckMembers(value, {"version", "weights", "powers"}, {"fixed_dimension_reflection"}, path, inoutFailure);
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    constexpr uint64 PROGRAM_VERSION = 1;
    uint64 version = 0;
    if (value.Get("version").Integer(version) == false || version != PROGRAM_VERSION)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "expected BRDF program version 1",
                                 JsonPath(path, "version"));
    }
    status = ReadVector(value.Get("weights"), 0.0, 1.0, JsonPath(path, "weights"), inoutFailure, outBrdf.Weights);
    if (status == SceneSourceStatus::Success)
    {
        const float32 total = static_cast<float32>(outBrdf.Weights.X) + static_cast<float32>(outBrdf.Weights.Y) +
                              static_cast<float32>(outBrdf.Weights.Z);
        if (total < scene_format::LUDUS_PROJECT_BRDF_MIN_WEIGHT)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "increase the total lobe weight to at least 0.001",
                                     JsonPath(path, "weights"));
        }
        status = ReadVector(value.Get("powers"),
                            0.0,
                            static_cast<float64>(scene_format::LUDUS_PROJECT_BRDF_MAX_POWER),
                            JsonPath(path, "powers"),
                            inoutFailure,
                            outBrdf.Powers);
    }
    const JsonValue guarantee = value.Get("fixed_dimension_reflection");
    if (status == SceneSourceStatus::Success && guarantee.Valid() == true &&
        guarantee.Boolean(outBrdf.HasFixedDimensionReflection) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                 "expected a boolean",
                                 JsonPath(path, "fixed_dimension_reflection"));
    }
    return status;
}

/// Named values of one program being read; names view the parsed document.
struct ProgramNames final
{
    StaticArray<std::string_view, internal::MAX_PROGRAM_VALUES> Names{};
};

[[nodiscard]] SceneSourceStatus AddProgramValue(const internal::ProgramValue& value,
                                                const JsonPath& path,
                                                Failure& inoutFailure,
                                                internal::ProgramDraft& inoutDraft,
                                                uint8& outIndex) noexcept
{
    if (inoutDraft.ValueCount == internal::MAX_PROGRAM_VALUES)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit,
                                 "the program defines more than 32 values; reuse parameters or inline fewer constants",
                                 path);
    }
    inoutDraft.Values[inoutDraft.ValueCount] = value;
    outIndex = static_cast<uint8>(inoutDraft.ValueCount);
    ++inoutDraft.ValueCount;
    return SceneSourceStatus::Success;
}

/// Read a number broadcast to RGB, or an array of three numbers, within the constant magnitude.
[[nodiscard]] SceneSourceStatus ReadProgramConstant(JsonValue value,
                                                    const JsonPath& path,
                                                    Failure& inoutFailure,
                                                    internal::ProgramValue& outValue) noexcept
{
    constexpr float64 MAXIMUM = static_cast<float64>(scene_format::MAX_MATERIAL_PROGRAM_CONSTANT);
    math::Vector3d rgb{};
    SceneSourceStatus status = SceneSourceStatus::Success;
    if (value.Array() == true)
    {
        status = ReadVector(value, -MAXIMUM, MAXIMUM, path, inoutFailure, rgb);
    }
    else
    {
        float64 number = 0.0;
        status = ReadBoundedNumber(value, -MAXIMUM, MAXIMUM, path, inoutFailure, number);
        rgb = {number, number, number};
    }
    if (status == SceneSourceStatus::Success)
    {
        outValue.Opcode = scene_format::MaterialProgramOpcode::Constant;
        outValue.Constant = {
            {static_cast<float32>(rgb.X), static_cast<float32>(rgb.Y), static_cast<float32>(rgb.Z), 0}};
    }
    return status;
}

/// Resolve a parameter name, or add an inline constant, and return its value index.
[[nodiscard]] SceneSourceStatus ReadProgramReference(JsonValue value,
                                                     const JsonPath& path,
                                                     const ProgramNames& names,
                                                     Failure& inoutFailure,
                                                     internal::ProgramDraft& inoutDraft,
                                                     uint8& outIndex) noexcept
{
    std::string_view name;
    if (value.String(name) == true)
    {
        for (usize index = 0; index < inoutDraft.ValueCount; ++index)
        {
            if (names.Names[index].empty() == false && names.Names[index] == name)
            {
                outIndex = static_cast<uint8>(index);
                return SceneSourceStatus::Success;
            }
        }
        return inoutFailure.Fail(SceneSourceStatus::UnresolvedReference,
                                 "names no earlier parameter; define it above its first use",
                                 path);
    }
    internal::ProgramValue constant;
    const SceneSourceStatus status = ReadProgramConstant(value, path, inoutFailure, constant);
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    // Equal inline constants share one value, so repeating a literal costs no register.
    for (usize index = 0; index < inoutDraft.ValueCount; ++index)
    {
        const internal::ProgramValue& existing = inoutDraft.Values[index];
        bool isEqual =
            names.Names[index].empty() == true && existing.Opcode == scene_format::MaterialProgramOpcode::Constant;
        for (usize component = 0; component < scene_format::MATERIAL_PROGRAM_COMPONENTS; ++component)
        {
            isEqual = isEqual == true && existing.Constant[component] == constant.Constant[component];
        }
        if (isEqual == true)
        {
            outIndex = static_cast<uint8>(index);
            return SceneSourceStatus::Success;
        }
    }
    return AddProgramValue(constant, path, inoutFailure, inoutDraft, outIndex);
}

/// Read one named parameter expression and append it to the draft.
[[nodiscard]] SceneSourceStatus ReadProgramParameter(JsonValue value,
                                                     const JsonPath& path,
                                                     Failure& inoutFailure,
                                                     ProgramNames& inoutNames,
                                                     internal::ProgramDraft& inoutDraft) noexcept
{
    using scene_format::MaterialProgramOpcode;
    struct Expression final
    {
        std::string_view Member;
        MaterialProgramOpcode Opcode = MaterialProgramOpcode::None;
        usize OperandCount = 0;
    };
    constexpr usize EXPRESSION_KINDS = 7;
    constexpr StaticArray<Expression, EXPRESSION_KINDS> EXPRESSIONS{{
        {"constant", MaterialProgramOpcode::Constant, 0},
        {"input", MaterialProgramOpcode::SurfaceInput, 0},
        {"add", MaterialProgramOpcode::Add, 2},
        {"multiply", MaterialProgramOpcode::Multiply, 2},
        {"lerp", MaterialProgramOpcode::Lerp, internal::MAX_PROGRAM_OPERANDS},
        {"one_minus", MaterialProgramOpcode::OneMinus, 1},
        {"clamp", MaterialProgramOpcode::Clamp, 1},
    }};
    SceneSourceStatus status = CheckMembers(value,
                                            {"name"},
                                            {"constant", "input", "add", "multiply", "lerp", "one_minus", "clamp"},
                                            path,
                                            inoutFailure);
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    std::string_view name;
    if (value.Get("name").String(name) == false || name.empty() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a nonempty string", JsonPath(path, "name"));
    }
    for (usize index = 0; index < inoutDraft.ValueCount; ++index)
    {
        if (inoutNames.Names[index] == name)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "repeats an earlier parameter name; rename one of them",
                                     JsonPath(path, "name"));
        }
    }
    const Expression* expressionOrNull = nullptr;
    for (const Expression& expression : EXPRESSIONS)
    {
        if (value.Get(expression.Member).Valid() == true)
        {
            if (expressionOrNull != nullptr)
            {
                expressionOrNull = nullptr;
                break;
            }
            expressionOrNull = &expression;
        }
    }
    if (expressionOrNull == nullptr)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "define exactly one of constant, input, add, multiply, lerp, one_minus or clamp",
                                 path);
    }
    const JsonPath expressionPath(path, expressionOrNull->Member);
    const JsonValue expression = value.Get(expressionOrNull->Member);
    internal::ProgramValue item;
    item.Opcode = expressionOrNull->Opcode;
    if (item.Opcode == MaterialProgramOpcode::Constant)
    {
        status = ReadProgramConstant(expression, expressionPath, inoutFailure, item);
    }
    else if (item.Opcode == MaterialProgramOpcode::SurfaceInput)
    {
        std::string_view input;
        if (expression.String(input) == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a string", expressionPath);
        }
        if (input == "base_color")
        {
            item.Input = scene_format::MaterialProgramInput::BaseColor;
        }
        else if (input == "roughness")
        {
            item.Input = scene_format::MaterialProgramInput::Roughness;
        }
        else if (input == "metallic")
        {
            item.Input = scene_format::MaterialProgramInput::Metallic;
        }
        else
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "must be base_color, roughness or metallic",
                                     expressionPath);
        }
    }
    else if (expressionOrNull->OperandCount == 1)
    {
        status =
            ReadProgramReference(expression, expressionPath, inoutNames, inoutFailure, inoutDraft, item.Operands[0]);
    }
    else if (expression.Array() == false || expression.Count() != expressionOrNull->OperandCount)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                 expressionOrNull->OperandCount == 2 ? "must be an array of two operands"
                                                                     : "must be an array of three operands",
                                 expressionPath);
    }
    else
    {
        for (usize operand = 0; operand < expressionOrNull->OperandCount && status == SceneSourceStatus::Success;
             ++operand)
        {
            status = ReadProgramReference(expression.At(operand),
                                          JsonPath(expressionPath, operand),
                                          inoutNames,
                                          inoutFailure,
                                          inoutDraft,
                                          item.Operands[operand]);
        }
    }
    uint8 index = 0;
    if (status == SceneSourceStatus::Success)
    {
        status = AddProgramValue(item, path, inoutFailure, inoutDraft, index);
    }
    if (status == SceneSourceStatus::Success)
    {
        inoutNames.Names[index] = name;
    }
    return status;
}

/// Read one leaf lobe and the parameters its operation requires.
[[nodiscard]] SceneSourceStatus ReadProgramLobe(JsonValue value,
                                                const JsonPath& path,
                                                const ProgramNames& names,
                                                Failure& inoutFailure,
                                                internal::ProgramDraft& inoutDraft,
                                                internal::ProgramDraftLobe& outLobe) noexcept
{
    using scene_format::MaterialLobeOperation;
    SceneSourceStatus status =
        CheckMembers(value, {"operation", "weight"}, {"roughness", "eta", "k", "power"}, path, inoutFailure);
    std::string_view operation;
    if (status == SceneSourceStatus::Success && value.Get("operation").String(operation) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a string", JsonPath(path, "operation"));
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    if (operation == "diffuse")
    {
        outLobe.Operation = MaterialLobeOperation::Diffuse;
    }
    else if (operation == "conductor")
    {
        outLobe.Operation = MaterialLobeOperation::Conductor;
    }
    else if (operation == "cosine_power")
    {
        outLobe.Operation = MaterialLobeOperation::CosinePower;
    }
    else if (operation == "oren_nayar")
    {
        outLobe.Operation = MaterialLobeOperation::OrenNayar;
    }
    else
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "must be diffuse, conductor, cosine_power or oren_nayar",
                                 JsonPath(path, "operation"));
    }
    const bool isConductor = outLobe.Operation == MaterialLobeOperation::Conductor;
    const bool isCosinePower = outLobe.Operation == MaterialLobeOperation::CosinePower;
    // Oren-Nayar reads its roughness operand as the facet-slope deviation sigma in radians.
    const bool hasRoughness =
        isConductor == true || isCosinePower == true || outLobe.Operation == MaterialLobeOperation::OrenNayar;
    struct Member final
    {
        std::string_view Name;
        bool IsRequired = false;
    };
    for (const Member member : {Member{"roughness", hasRoughness},
                                Member{"eta", isConductor},
                                Member{"k", isConductor},
                                Member{"power", isCosinePower}})
    {
        const bool isPresent = value.Get(member.Name).Valid();
        if (isPresent != member.IsRequired)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     isPresent == true ? "does not apply to this operation; remove it"
                                                       : "is required by this operation",
                                     JsonPath(path, member.Name));
        }
    }
    status = ReadProgramReference(value.Get("weight"),
                                  JsonPath(path, "weight"),
                                  names,
                                  inoutFailure,
                                  inoutDraft,
                                  outLobe.WeightValue);
    if (status == SceneSourceStatus::Success && hasRoughness == true)
    {
        status = ReadProgramReference(value.Get("roughness"),
                                      JsonPath(path, "roughness"),
                                      names,
                                      inoutFailure,
                                      inoutDraft,
                                      outLobe.RoughnessValue);
    }
    constexpr float64 MAXIMUM_OPTICAL = static_cast<float64>(scene_format::MAX_MATERIAL_OPTICAL_CONSTANT);
    if (status == SceneSourceStatus::Success && isConductor == true)
    {
        math::Vector3d eta{};
        math::Vector3d extinction{};
        status = ReadVector(value.Get("eta"), 0.0, MAXIMUM_OPTICAL, JsonPath(path, "eta"), inoutFailure, eta);
        if (status == SceneSourceStatus::Success)
        {
            status = ReadVector(value.Get("k"), 0.0, MAXIMUM_OPTICAL, JsonPath(path, "k"), inoutFailure, extinction);
        }
        if (status == SceneSourceStatus::Success)
        {
            outLobe.Eta = {{static_cast<float32>(eta.X), static_cast<float32>(eta.Y), static_cast<float32>(eta.Z)}};
            outLobe.K = {{static_cast<float32>(extinction.X),
                          static_cast<float32>(extinction.Y),
                          static_cast<float32>(extinction.Z)}};
            if (outLobe.Eta[0] <= 0 || outLobe.Eta[1] <= 0 || outLobe.Eta[2] <= 0)
            {
                return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                         "requires positive RGB indices",
                                         JsonPath(path, "eta"));
            }
        }
    }
    if (status == SceneSourceStatus::Success && isCosinePower == true)
    {
        float64 power = 0.0;
        status = ReadBoundedNumber(value.Get("power"),
                                   0.0,
                                   static_cast<float64>(scene_format::LUDUS_PROJECT_BRDF_MAX_POWER),
                                   JsonPath(path, "power"),
                                   inoutFailure,
                                   power);
        outLobe.Power = static_cast<float32>(power);
    }
    return status;
}

/// Read a closure program: named parameter expressions in definition order, then the weighted
/// lobes, compiled to a bounded register program.
[[nodiscard]] SceneSourceStatus ReadMaterialProgram(JsonValue value,
                                                    const JsonPath& path,
                                                    Failure& inoutFailure,
                                                    scene_format::MaterialProgram& outProgram) noexcept
{
    SceneSourceStatus status = CheckMembers(value, {"version", "lobes"}, {"parameters"}, path, inoutFailure);
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    uint64 version = 0;
    if (value.Get("version").Integer(version) == false || version != scene_format::MATERIAL_PROGRAM_VERSION_1)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "expected closure program version 1",
                                 JsonPath(path, "version"));
    }
    internal::ProgramDraft draft;
    ProgramNames names;
    const JsonValue parameters = value.Get("parameters");
    const JsonPath parametersPath(path, "parameters");
    if (parameters.Valid() == true && parameters.Array() == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be an array", parametersPath);
    }
    for (usize index = 0; parameters.Valid() == true && index < parameters.Count(); ++index)
    {
        status =
            ReadProgramParameter(parameters.At(index), JsonPath(parametersPath, index), inoutFailure, names, draft);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
    }
    const JsonValue lobes = value.Get("lobes");
    const JsonPath lobesPath(path, "lobes");
    if (lobes.Array() == false || lobes.Count() == 0)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a nonempty array of lobes", lobesPath);
    }
    if (lobes.Count() > scene_format::MAX_MATERIAL_PROGRAM_LOBES)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit,
                                 "a program has at most 8 lobes; merge lobes of the same operation",
                                 lobesPath);
    }
    for (usize index = 0; index < lobes.Count(); ++index)
    {
        status = ReadProgramLobe(lobes.At(index),
                                 JsonPath(lobesPath, index),
                                 names,
                                 inoutFailure,
                                 draft,
                                 draft.Lobes[index]);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
        ++draft.LobeCount;
    }
    switch (internal::CompileMaterialProgram(draft, outProgram))
    {
        case internal::ProgramCompileStatus::Success:
            return SceneSourceStatus::Success;
        case internal::ProgramCompileStatus::TooManyConstants:
            return inoutFailure.Fail(SceneSourceStatus::Limit,
                                     "the program uses more than 8 distinct constants; reuse equal constants",
                                     path);
        case internal::ProgramCompileStatus::TooManyRegisters:
            return inoutFailure.Fail(SceneSourceStatus::Limit,
                                     "the program keeps more than 8 values live at once; share lobe weights or "
                                     "combine parameters",
                                     path);
        case internal::ProgramCompileStatus::Invalid:
            break;
    }
    return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "does not compile to a valid closure program", path);
}

/// Read a medium interface: a name and the enclosed medium, with no surface terms.
[[nodiscard]] SceneSourceStatus
ReadMediumInterface(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceMaterial& outMaterial) noexcept
{
    SceneSourceStatus status = CheckMembers(value, {"name", "model", "medium"}, {}, path, inoutFailure);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadText(value.Get("name"), false, JsonPath(path, "name"), inoutFailure, outMaterial.Name);
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    const JsonPath mediumPath(path, "medium");
    const JsonValue medium = value.Get("medium");
    if (medium.Object() == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be an object", mediumPath);
    }
    // Name an unsupported type before its members, which belong to that type.
    std::string_view type;
    if (medium.Get("type").String(type) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a string", JsonPath(mediumPath, "type"));
    }
    if (type != HOMOGENEOUS_MEDIUM_TYPE)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "is an unsupported medium type; only \"homogeneous\" absorption is supported, "
                                 "without scattering, emission or density grids",
                                 JsonPath(mediumPath, "type"));
    }
    status = CheckMembers(medium, {"type", "absorption"}, {}, mediumPath, inoutFailure);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadVector(medium.Get("absorption"),
                            0.0,
                            static_cast<float64>(scene_format::MAX_MEDIUM_ABSORPTION_PER_WORLD),
                            JsonPath(mediumPath, "absorption"),
                            inoutFailure,
                            outMaterial.MediumAbsorptionPerWorld);
    }
    if (status == SceneSourceStatus::Success)
    {
        outMaterial.Model = SourceMaterialModel::MediumInterface;
        outMaterial.BaseColor = {};
    }
    return status;
}

/// Read a hair card's optional `hair` controls; omitted members keep their defaults.
[[nodiscard]] SceneSourceStatus ReadHairCard(JsonValue value,
                                             const JsonPath& path,
                                             Failure& inoutFailure,
                                             scene_format::HairCardParameters& outParameters) noexcept
{
    SceneSourceStatus status = CheckMembers(value,
                                            {},
                                            {"strand_direction_degrees",
                                             "primary_shift_degrees",
                                             "secondary_shift_degrees",
                                             "primary_weight",
                                             "secondary_weight"},
                                            path,
                                            inoutFailure);
    constexpr float64 STRAND_LIMIT = static_cast<float64>(scene_format::MAX_HAIR_CARD_STRAND_DEGREES);
    constexpr float64 SHIFT_LIMIT = static_cast<float64>(scene_format::MAX_HAIR_CARD_SHIFT_DEGREES);
    struct HairMember final
    {
        std::string_view Name;
        float64 Minimum = 0.0;
        float64 Maximum = 0.0;
        float32 scene_format::HairCardParameters::* Field = nullptr;
    };
    constexpr usize HAIR_MEMBER_COUNT = 5;
    const StaticArray<HairMember, HAIR_MEMBER_COUNT> members{{
        {"strand_direction_degrees",
         -STRAND_LIMIT,
         STRAND_LIMIT,
         &scene_format::HairCardParameters::StrandDirectionDegrees},
        {"primary_shift_degrees", -SHIFT_LIMIT, SHIFT_LIMIT, &scene_format::HairCardParameters::PrimaryShiftDegrees},
        {"secondary_shift_degrees",
         -SHIFT_LIMIT,
         SHIFT_LIMIT,
         &scene_format::HairCardParameters::SecondaryShiftDegrees},
        {"primary_weight", 0.0, 1.0, &scene_format::HairCardParameters::PrimaryWeight},
        {"secondary_weight", 0.0, 1.0, &scene_format::HairCardParameters::SecondaryWeight},
    }};
    for (const HairMember& member : members)
    {
        const JsonValue number = value.Get(member.Name);
        if (status != SceneSourceStatus::Success || number.Valid() == false)
        {
            continue;
        }
        float64 read = 0.0;
        status =
            ReadBoundedNumber(number, member.Minimum, member.Maximum, JsonPath(path, member.Name), inoutFailure, read);
        if (status == SceneSourceStatus::Success)
        {
            outParameters.*member.Field = static_cast<float32>(read);
        }
    }
    return status;
}

[[nodiscard]] SceneSourceStatus
ReadMaterial(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceMaterial& outMaterial) noexcept
{
    std::string_view requestedModel;
    if (value.Object() == true && value.Get("model").String(requestedModel) == true &&
        requestedModel == MEDIUM_INTERFACE_MODEL)
    {
        return ReadMediumInterface(value, path, inoutFailure, outMaterial);
    }
    SceneSourceStatus status = CheckMembers(value,
                                            {"name", "model", "base_color"},
                                            {"metallic",
                                             "roughness",
                                             "emission",
                                             "weight",
                                             "conductor",
                                             "coat",
                                             "brdf",
                                             "program",
                                             "hair",
                                             "scattering_distance",
                                             "eye"},
                                            path,
                                            inoutFailure);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadText(value.Get("name"), false, JsonPath(path, "name"), inoutFailure, outMaterial.Name);
    }
    std::string_view model;
    if (status == SceneSourceStatus::Success && value.Get("model").String(model) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a string", JsonPath(path, "model"));
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    const bool isMix = model == "mix";
    const bool isCoatedConductor = model == COATED_CONDUCTOR_MODEL;
    if (isMix == false && value.Get("weight").Valid() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "weight requires the mix model", path);
    }
    if (isMix == false && isCoatedConductor == false && value.Get("conductor").Valid() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "conductor requires the mix or coated_conductor model",
                                 JsonPath(path, "conductor"));
    }
    if (isCoatedConductor == false && value.Get("coat").Valid() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "coat requires the coated_conductor model",
                                 JsonPath(path, "coat"));
    }
    for (const std::string_view member : {std::string_view("coat"), std::string_view("conductor")})
    {
        if (isCoatedConductor == true && value.Get(member).Valid() == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                     "missing member; a coated conductor needs a coat {alpha, eta, thickness} and a "
                                     "conductor {alpha, eta, k}",
                                     JsonPath(path, member));
        }
    }
    const bool isProjectBrdf = model == "project_brdf";
    if (isProjectBrdf == false && value.Get("brdf").Valid() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "brdf requires the project_brdf model",
                                 JsonPath(path, "brdf"));
    }
    const bool isProgram = model == "program";
    if (isProgram == false && value.Get("program").Valid() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "program requires the program model",
                                 JsonPath(path, "program"));
    }
    if (isProgram == true && value.Get("program").Valid() == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "missing member", JsonPath(path, "program"));
    }
    const bool isHairCard = model == HAIR_CARD_MODEL;
    if (isHairCard == false && value.Get("hair").Valid() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "hair requires the hair_card model",
                                 JsonPath(path, "hair"));
    }
    const bool isEye = model == "eye";
    const JsonValue eye = value.Get("eye");
    if (isEye != eye.Valid())
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "use the eye object with the eye model",
                                 JsonPath(path, "eye"));
    }
    const bool isSkin = model == SKIN_MODEL;
    if (isSkin == false && value.Get("scattering_distance").Valid() == true)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "scattering_distance requires the skin model",
                                 JsonPath(path, "scattering_distance"));
    }
    if (isSkin == true && value.Get("scattering_distance").Valid() == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                 "missing member; use [0, 0, 0] for no scattering",
                                 JsonPath(path, "scattering_distance"));
    }
    if (model == DIFFUSE_MODEL || isMix == true)
    {
        outMaterial.Model = isMix == true ? SourceMaterialModel::Mix : SourceMaterialModel::Diffuse;
        for (const std::string_view member : {std::string_view("metallic"), std::string_view("roughness")})
        {
            if (value.Get(member).Valid() == true)
            {
                return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                         "applies to metallic_roughness only",
                                         JsonPath(path, member));
            }
        }
    }
    else if (model == METALLIC_ROUGHNESS_MODEL)
    {
        outMaterial.Model = SourceMaterialModel::MetallicRoughness;
    }
    else if (isProjectBrdf == true)
    {
        const std::string_view name = outMaterial.Name.GetView();
        const usize separator = name.find('/');
        if (separator == 0 || separator == std::string_view::npos || separator + 1 == name.size())
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "use a project/name BRDF ID",
                                     JsonPath(path, "name"));
        }
        if (value.Get("metallic").Valid() == true)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "metallic applies to metallic_roughness only",
                                     JsonPath(path, "metallic"));
        }
        outMaterial.Model = SourceMaterialModel::ProjectBrdf;
    }
    else if (isProgram == true)
    {
        outMaterial.Model = SourceMaterialModel::Program;
    }
    else if (isHairCard == true)
    {
        // Hair is a dielectric fibre: its highlights follow the strand, not a metallic fraction.
        if (value.Get("metallic").Valid() == true)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "metallic does not apply to hair_card; remove it",
                                     JsonPath(path, "metallic"));
        }
        outMaterial.Model = SourceMaterialModel::HairCard;
    }
    else if (isSkin == true || isEye == true)
    {
        if (value.Get("metallic").Valid() == true)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     isEye == true ? "eye is a dielectric; remove metallic"
                                                   : "skin is a dielectric; remove metallic",
                                     JsonPath(path, "metallic"));
        }
        outMaterial.Model = isEye == true ? SourceMaterialModel::Eye : SourceMaterialModel::Skin;
    }
    else if (isCoatedConductor == true)
    {
        // Metallic paint draws as a metal in raster profiles unless the author chooses another approximation.
        outMaterial.Model = SourceMaterialModel::CoatedConductor;
        outMaterial.Metallic = 1.0;
    }
    else
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "must be diffuse, metallic_roughness, mix, project_brdf, program, hair_card, skin, "
                                 "eye, coated_conductor or medium_interface",
                                 JsonPath(path, "model"));
    }
    status = ReadVector(value.Get("base_color"),
                        0.0,
                        1.0,
                        JsonPath(path, "base_color"),
                        inoutFailure,
                        outMaterial.BaseColor);
    const JsonValue metallic = value.Get("metallic");
    if (status == SceneSourceStatus::Success && metallic.Valid() == true)
    {
        status = ReadBoundedNumber(metallic, 0.0, 1.0, JsonPath(path, "metallic"), inoutFailure, outMaterial.Metallic);
    }
    const JsonValue roughness = value.Get("roughness");
    if (status == SceneSourceStatus::Success && (roughness.Valid() == true || isProjectBrdf == true))
    {
        const float64 minimum = isProjectBrdf == true ? scene_format::MIN_AUTHORED_ROUGHNESS : 0.0;
        status = ReadBoundedNumber(roughness,
                                   minimum,
                                   1.0,
                                   JsonPath(path, "roughness"),
                                   inoutFailure,
                                   outMaterial.Roughness);
    }
    if (status == SceneSourceStatus::Success && isProjectBrdf == true)
    {
        status = ReadProjectBrdf(value.Get("brdf"), JsonPath(path, "brdf"), inoutFailure, outMaterial.Brdf);
    }
    if (status == SceneSourceStatus::Success && isMix == true)
    {
        status = ReadMix(value, path, inoutFailure, outMaterial);
    }
    if (status == SceneSourceStatus::Success && isCoatedConductor == true)
    {
        status = ReadCoatedConductor(value, path, inoutFailure, outMaterial);
    }
    const JsonValue hair = value.Get("hair");
    if (status == SceneSourceStatus::Success && hair.Valid() == true)
    {
        status = ReadHairCard(hair, JsonPath(path, "hair"), inoutFailure, outMaterial.HairCard);
    }
    if (status == SceneSourceStatus::Success && isProgram == true)
    {
        status =
            ReadMaterialProgram(value.Get("program"), JsonPath(path, "program"), inoutFailure, outMaterial.Program);
    }
    if (status == SceneSourceStatus::Success && isSkin == true)
    {
        status = ReadVector(value.Get("scattering_distance"),
                            0.0,
                            static_cast<float64>(scene_format::MAX_SKIN_SCATTERING_DISTANCE),
                            JsonPath(path, "scattering_distance"),
                            inoutFailure,
                            outMaterial.ScatteringDistance);
    }
    if (status == SceneSourceStatus::Success && isEye == true)
    {
        const JsonPath eyePath(path, "eye");
        if (eye.Object() == false || eye.MemberCount() != scene_format::EYE_FIELD_COUNT)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                     "set cornea_index, iris_radius, limbus_radius, iris_depth and wetness",
                                     eyePath);
        }
        for (const scene_format::EyeField& field : scene_format::EYE_FIELDS)
        {
            float64 number = 0;
            status = ReadBoundedNumber(eye.Get(field.Key),
                                       0,
                                       static_cast<float64>(scene_format::MAX_CORNEA_INDEX),
                                       JsonPath(eyePath, field.Key),
                                       inoutFailure,
                                       number);
            if (status != SceneSourceStatus::Success)
            {
                return status;
            }
            const float32 scalar = static_cast<float32>(number);
            if (scalar < field.Minimum || scalar > field.Maximum)
            {
                return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                         "use the eye control's documented range",
                                         JsonPath(eyePath, field.Key));
            }
            outMaterial.Eye.*field.Member = scalar;
        }
        if (scene_format::IsEyeParametersValid(outMaterial.Eye) == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "set limbus_radius at least 0.01 globe radii beyond iris_radius",
                                     JsonPath(eyePath, "limbus_radius"));
        }
    }
    const JsonValue emission = value.Get("emission");
    if (status == SceneSourceStatus::Success && emission.Valid() == true)
    {
        status = ReadEmission(emission, JsonPath(path, "emission"), inoutFailure, outMaterial);
    }
    return status;
}

/// Check that a polygon's corners are distinct, planar and strictly convex in their winding.
[[nodiscard]] bool IsPlanarStrictlyConvex(const Array<math::Vector3d>& positions,
                                          std::span<const uint32> corners) noexcept
{
    // Thanks to Eric Arnebäck, "Computing the Area of a Convex Polygon",
    // https://erkaman.github.io/posts/area_convex_polygon.html, for the oriented fan derivation.
    // Keep the first corner as the origin of the 3D sum to avoid cancellation far from the World origin.
    const math::Vector3d originWorld = positions[corners[0]];
    math::Vector3d normal{};
    float64 longestEdge = 0.0;
    for (usize i = 0; i < corners.size(); ++i)
    {
        const math::Vector3d currentWorld = positions[corners[i]];
        const math::Vector3d nextWorld = positions[corners[(i + 1) % corners.size()]];
        normal = normal + math::Cross(currentWorld - originWorld, nextWorld - originWorld);
        longestEdge = math::Max(longestEdge, math::Length(nextWorld - currentWorld));
    }
    const float64 normalLength = math::Length(normal);
    if (normalLength <= 0.0 || longestEdge <= 0.0)
    {
        return false;
    }
    const math::Vector3d unitNormal = normal * (1.0 / normalLength);
    for (const uint32 corner : corners)
    {
        if (math::Abs(math::Dot(positions[corner] - originWorld, unitNormal)) > PLANARITY_TOLERANCE * longestEdge)
        {
            return false;
        }
    }
    // Every other corner lies strictly to the left of every edge; this also rejects
    // repeated corners and self-intersecting (star) polygons.
    for (usize i = 0; i < corners.size(); ++i)
    {
        const math::Vector3d start = positions[corners[i]];
        const math::Vector3d edge = positions[corners[(i + 1) % corners.size()]] - start;
        const float64 edgeLength = math::Length(edge);
        for (usize k = 0; k < corners.size(); ++k)
        {
            if (k == i || k == (i + 1) % corners.size())
            {
                continue;
            }
            const math::Vector3d toCorner = positions[corners[k]] - start;
            const float64 sine = math::Dot(math::Cross(edge, toCorner), unitNormal);
            if (sine <= CONVEXITY_SINE_TOLERANCE * edgeLength * math::Length(toCorner))
            {
                return false;
            }
        }
    }
    return true;
}

/// Running totals checked against the document-wide limits.
struct DocumentTotals final
{
    usize Positions = 0;
    usize Corners = 0;
};

[[nodiscard]] SceneSourceStatus ReadPositions(JsonValue value,
                                              const JsonPath& path,
                                              Failure& inoutFailure,
                                              DocumentTotals& inoutTotals,
                                              SourceObject& inoutObject) noexcept
{
    if (value.Array() == false || value.Count() == 0)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a nonempty array", path);
    }
    if (value.Count() > MAX_SCENE_SOURCE_POSITIONS - inoutTotals.Positions)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit, "the document has too many positions", path);
    }
    inoutTotals.Positions += value.Count();
    if (inoutObject.PositionsWorld.TryResize(value.Count()) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the positions", path);
    }
    const float64 limit = MAX_SCENE_SOURCE_COORDINATE_METRES;
    foundation::parsing::JsonArrayReader positions(value);
    for (usize i = 0; i < value.Count(); ++i)
    {
        const SceneSourceStatus status = ReadVector(positions.ReadNext(),
                                                    -limit,
                                                    limit,
                                                    JsonPath(path, i),
                                                    inoutFailure,
                                                    inoutObject.PositionsWorld[i]);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
    }
    return SceneSourceStatus::Success;
}

[[nodiscard]] SceneSourceStatus ReadPolygons(JsonValue value,
                                             const JsonPath& path,
                                             Failure& inoutFailure,
                                             DocumentTotals& inoutTotals,
                                             SourceObject& inoutObject) noexcept
{
    if (value.Array() == false || value.Count() == 0)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a nonempty array", path);
    }
    if (inoutObject.PolygonVertexCounts.TryResize(value.Count()) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the polygons", path);
    }
    const usize positionCount = inoutObject.PositionsWorld.GetSize();
    foundation::parsing::JsonArrayReader polygons(value);
    for (usize p = 0; p < value.Count(); ++p)
    {
        const JsonPath polygonPath(path, p);
        const JsonValue polygon = polygons.ReadNext();
        if (polygon.Array() == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be an array of position indices", polygonPath);
        }
        const usize cornerCount = polygon.Count();
        if (cornerCount < MIN_POLYGON_VERTICES || cornerCount > MAX_SCENE_SOURCE_POLYGON_VERTICES)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidGeometry, "must have 3 to 64 corners", polygonPath);
        }
        if (cornerCount > MAX_SCENE_SOURCE_CORNERS - inoutTotals.Corners)
        {
            return inoutFailure.Fail(SceneSourceStatus::Limit, "the document has too many corners", polygonPath);
        }
        inoutTotals.Corners += cornerCount;
        const usize first = inoutObject.PolygonIndices.GetSize();
        if (inoutObject.PolygonIndices.TryResize(first + cornerCount) == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the polygons", polygonPath);
        }
        for (usize c = 0; c < cornerCount; ++c)
        {
            uint64 index = 0;
            if (polygon.At(c).Integer(index) == false)
            {
                return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                         "must be a nonnegative integer",
                                         JsonPath(polygonPath, c));
            }
            if (index >= positionCount)
            {
                return inoutFailure.Fail(SceneSourceStatus::InvalidGeometry,
                                         "names no position of the object",
                                         JsonPath(polygonPath, c));
            }
            inoutObject.PolygonIndices[first + c] = static_cast<uint32>(index);
        }
        inoutObject.PolygonVertexCounts[p] = static_cast<uint32>(cornerCount);
        if (IsPlanarStrictlyConvex(
                inoutObject.PositionsWorld,
                std::span<const uint32>(inoutObject.PolygonIndices.GetData() + first, cornerCount)) == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidGeometry,
                                     "must be planar and strictly convex, with distinct corners",
                                     polygonPath);
        }
    }
    return SceneSourceStatus::Success;
}

/// Read a nonzero direction and normalize it.
[[nodiscard]] SceneSourceStatus
ReadDirection(JsonValue value, const JsonPath& path, Failure& inoutFailure, math::Vector3d& outDirection) noexcept
{
    const float64 limit = MAX_SCENE_SOURCE_COORDINATE_METRES;
    math::Vector3d direction{};
    const SceneSourceStatus status = ReadVector(value, -limit, limit, path, inoutFailure, direction);
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    const float64 length = math::Length(direction);
    if (length <= 0.0)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "must not be zero", path);
    }
    outDirection = direction * (1.0 / length);
    return SceneSourceStatus::Success;
}

/// Read an `aperture` member: its frame and sizes, checked against the shape's ranges.
[[nodiscard]] SceneSourceStatus
ReadAperture(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceAperture& outAperture) noexcept
{
    SceneSourceStatus status =
        CheckMembers(value,
                     {"center", "normal", "up", "screen_width", "screen_height", "slit_length", "opening"},
                     {},
                     path,
                     inoutFailure);
    SourceAperture aperture;
    aperture.IsPresent = true;
    const float64 limit = MAX_SCENE_SOURCE_COORDINATE_METRES;
    if (status == SceneSourceStatus::Success)
    {
        status = ReadVector(value.Get("center"),
                            -limit,
                            limit,
                            JsonPath(path, "center"),
                            inoutFailure,
                            aperture.CenterWorld);
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadDirection(value.Get("normal"), JsonPath(path, "normal"), inoutFailure, aperture.NormalWorld);
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadDirection(value.Get("up"), JsonPath(path, "up"), inoutFailure, aperture.UpWorld);
    }
    ApertureShape& shape = aperture.Shape;
    if (status == SceneSourceStatus::Success)
    {
        status = ReadNumber(value.Get("screen_width"), JsonPath(path, "screen_width"), inoutFailure, shape.ScreenWidth);
    }
    if (status == SceneSourceStatus::Success)
    {
        status =
            ReadNumber(value.Get("screen_height"), JsonPath(path, "screen_height"), inoutFailure, shape.ScreenHeight);
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadNumber(value.Get("slit_length"), JsonPath(path, "slit_length"), inoutFailure, shape.SlitLength);
    }
    if (status == SceneSourceStatus::Success)
    {
        status = ReadNumber(value.Get("opening"), JsonPath(path, "opening"), inoutFailure, shape.Opening);
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    if (math::Abs(math::Dot(aperture.NormalWorld, aperture.UpWorld)) > APERTURE_AXIS_COSINE_TOLERANCE)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "must be perpendicular to the normal",
                                 JsonPath(path, "up"));
    }
    if (shape.ScreenWidth <= 0.0 || shape.ScreenWidth > MAX_APERTURE_SCREEN_METRES)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "is out of range", JsonPath(path, "screen_width"));
    }
    if (shape.ScreenHeight <= 0.0 || shape.ScreenHeight > MAX_APERTURE_SCREEN_METRES)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "is out of range", JsonPath(path, "screen_height"));
    }
    if (shape.SlitLength <= 0.0 || shape.SlitLength > shape.ScreenHeight)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "must be positive and at most screen_height",
                                 JsonPath(path, "slit_length"));
    }
    if (shape.Opening < 0.0 || shape.Opening >= shape.ScreenWidth)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "must be at least 0 and less than screen_width",
                                 JsonPath(path, "opening"));
    }
    // Remove any residual component along the normal, so the frame is exactly orthonormal.
    const math::Vector3d upWorld =
        aperture.UpWorld - aperture.NormalWorld * math::Dot(aperture.UpWorld, aperture.NormalWorld);
    aperture.UpWorld = upWorld * (1.0 / math::Length(upWorld));
    outAperture = aperture;
    return SceneSourceStatus::Success;
}

/// Place an aperture's quads in its frame as the object's positions and polygons.
[[nodiscard]] SceneSourceStatus ExpandAperture(const JsonPath& path,
                                               Failure& inoutFailure,
                                               DocumentTotals& inoutTotals,
                                               SourceObject& inoutObject) noexcept
{
    const SourceAperture& aperture = inoutObject.Aperture;
    ApertureQuads quads;
    [[maybe_unused]] const bool isBuilt = BuildApertureQuads(aperture.Shape, quads);
    LUDUS_ASSERT(isBuilt == true); // ReadAperture checked every range.
    const usize cornerCount = quads.Count * APERTURE_QUAD_CORNERS;
    if (cornerCount > MAX_SCENE_SOURCE_POSITIONS - inoutTotals.Positions ||
        cornerCount > MAX_SCENE_SOURCE_CORNERS - inoutTotals.Corners)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit, "the document has too many positions", path);
    }
    inoutTotals.Positions += cornerCount;
    inoutTotals.Corners += cornerCount;
    if (inoutObject.PositionsWorld.TryResize(cornerCount) == false ||
        inoutObject.PolygonIndices.TryResize(cornerCount) == false ||
        inoutObject.PolygonVertexCounts.TryResize(quads.Count) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the aperture polygons", path);
    }
    const math::Vector3d acrossWorld = math::Cross(aperture.UpWorld, aperture.NormalWorld);
    const float64 limit = MAX_SCENE_SOURCE_COORDINATE_METRES;
    for (usize q = 0; q < quads.Count; ++q)
    {
        inoutObject.PolygonVertexCounts[q] = static_cast<uint32>(APERTURE_QUAD_CORNERS);
        for (usize c = 0; c < APERTURE_QUAD_CORNERS; ++c)
        {
            const usize index = q * APERTURE_QUAD_CORNERS + c;
            const math::Vector3d corner = quads.Quads[q][c];
            const math::Vector3d positionWorld =
                aperture.CenterWorld + acrossWorld * corner.X + aperture.UpWorld * corner.Y;
            if (math::Abs(positionWorld.X) > limit || math::Abs(positionWorld.Y) > limit ||
                math::Abs(positionWorld.Z) > limit)
            {
                return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                         "places the screen beyond the coordinate limit",
                                         path);
            }
            inoutObject.PositionsWorld[index] = positionWorld;
            inoutObject.PolygonIndices[index] = static_cast<uint32>(index);
        }
    }
    return SceneSourceStatus::Success;
}

[[nodiscard]] SceneSourceStatus ReadObject(JsonValue value,
                                           const Array<SourceMaterial>& materials,
                                           const JsonPath& path,
                                           Failure& inoutFailure,
                                           DocumentTotals& inoutTotals,
                                           SourceObject& outObject) noexcept
{
    SceneSourceStatus status =
        CheckMembers(value, {"name", "material"}, {"positions", "polygons", "aperture"}, path, inoutFailure);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadText(value.Get("name"), false, JsonPath(path, "name"), inoutFailure, outObject.Name);
    }
    std::string_view material;
    if (status == SceneSourceStatus::Success && value.Get("material").String(material) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a string", JsonPath(path, "material"));
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    bool isFound = false;
    for (usize i = 0; i < materials.GetSize() && isFound == false; ++i)
    {
        if (materials[i].Name.GetView() == material)
        {
            outObject.Material = i;
            isFound = true;
        }
    }
    if (isFound == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::UnresolvedReference,
                                 "names no declared material",
                                 JsonPath(path, "material"));
    }
    // An object is either explicit polygons or one parametric aperture screen.
    const JsonValue aperture = value.Get("aperture");
    if (aperture.Valid() == true)
    {
        if (value.Get("positions").Valid() == true || value.Get("polygons").Valid() == true)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed,
                                     "an aperture object has no positions or polygons",
                                     JsonPath(path, "aperture"));
        }
        status = ReadAperture(aperture, JsonPath(path, "aperture"), inoutFailure, outObject.Aperture);
        if (status == SceneSourceStatus::Success)
        {
            status = ExpandAperture(JsonPath(path, "aperture"), inoutFailure, inoutTotals, outObject);
        }
        return status;
    }
    for (const std::string_view member : {std::string_view("positions"), std::string_view("polygons")})
    {
        if (value.Get(member).Valid() == false)
        {
            return inoutFailure.Fail(SceneSourceStatus::Malformed, "missing member", JsonPath(path, member));
        }
    }
    status = ReadPositions(value.Get("positions"), JsonPath(path, "positions"), inoutFailure, inoutTotals, outObject);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadPolygons(value.Get("polygons"), JsonPath(path, "polygons"), inoutFailure, inoutTotals, outObject);
    }
    return status;
}

/// Read one `lights` entry: a named point light with its position and intensity.
[[nodiscard]] SceneSourceStatus
ReadLight(JsonValue value, const JsonPath& path, Failure& inoutFailure, SourceLight& outLight) noexcept
{
    SceneSourceStatus status = CheckMembers(value, {"name", "type", "position", "intensity"}, {}, path, inoutFailure);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadText(value.Get("name"), false, JsonPath(path, "name"), inoutFailure, outLight.Name);
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    std::string_view type;
    if (value.Get("type").String(type) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a string", JsonPath(path, "type"));
    }
    if (type != POINT_LIGHT_TYPE)
    {
        return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                 "must be \"point\"; for an area light, give a polygon object an emitting material",
                                 JsonPath(path, "type"));
    }
    outLight.Kind = SourceLightKind::Point;
    const float64 limit = MAX_SCENE_SOURCE_COORDINATE_METRES;
    status = ReadVector(value.Get("position"),
                        -limit,
                        limit,
                        JsonPath(path, "position"),
                        inoutFailure,
                        outLight.PositionWorld);
    if (status == SceneSourceStatus::Success)
    {
        status = ReadVector(value.Get("intensity"),
                            0.0,
                            static_cast<float64>(scene_format::MAX_LIGHT_INTENSITY),
                            JsonPath(path, "intensity"),
                            inoutFailure,
                            outLight.IntensityRgb,
                            "must be in [0, 1000000] per channel; lower the intensity and raise the camera exposure");
    }
    return status;
}

/// Reject a name that an earlier entry of the same table already uses.
template <typename Entry>
[[nodiscard]] bool IsNameRepeated(const Array<Entry>& entries, usize count, std::string_view name) noexcept
{
    for (usize i = 0; i < count; ++i)
    {
        if (entries[i].Name.GetView() == name)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] SceneSourceStatus ReadDocument(JsonValue root, Failure& inoutFailure, SceneSource& outScene) noexcept
{
    const JsonPath rootPath;
    SceneSourceStatus status = CheckMembers(root,
                                            {"format", "version", "name", "materials", "objects"},
                                            {"description", "camera", "lights"},
                                            rootPath,
                                            inoutFailure);
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }
    std::string_view firstKey;
    JsonValue format;
    std::string_view formatText;
    if (root.MemberAt(0, firstKey, format) == false || firstKey != "format" || format.String(formatText) == false ||
        formatText != SCENE_SOURCE_FORMAT)
    {
        return inoutFailure.Fail(SceneSourceStatus::UnsupportedVersion,
                                 "the first member must be \"format\": \"ludus.scene\"",
                                 JsonPath(rootPath, "format"));
    }
    uint64 version = 0;
    if (root.Get("version").Integer(version) == false || version != SCENE_SOURCE_VERSION)
    {
        return inoutFailure.Fail(SceneSourceStatus::UnsupportedVersion, "must be 1", JsonPath(rootPath, "version"));
    }
    status = ReadText(root.Get("name"), false, JsonPath(rootPath, "name"), inoutFailure, outScene.Name);
    const JsonValue description = root.Get("description");
    if (status == SceneSourceStatus::Success && description.Valid() == true)
    {
        status = ReadText(description, true, JsonPath(rootPath, "description"), inoutFailure, outScene.Description);
    }
    const JsonValue camera = root.Get("camera");
    if (status == SceneSourceStatus::Success && camera.Valid() == true)
    {
        status = ReadCamera(camera, JsonPath(rootPath, "camera"), inoutFailure, outScene.Camera);
    }
    if (status != SceneSourceStatus::Success)
    {
        return status;
    }

    const JsonPath materialsPath(rootPath, "materials");
    const JsonValue materials = root.Get("materials");
    if (materials.Array() == false || materials.Count() == 0)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a nonempty array", materialsPath);
    }
    if (materials.Count() > MAX_SCENE_SOURCE_MATERIALS)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit, "has too many materials", materialsPath);
    }
    if (outScene.Materials.TryResize(materials.Count()) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the materials", materialsPath);
    }
    for (usize i = 0; i < materials.Count(); ++i)
    {
        const JsonPath path(materialsPath, i);
        status = ReadMaterial(materials.At(i), path, inoutFailure, outScene.Materials[i]);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
        if (IsNameRepeated(outScene.Materials, i, outScene.Materials[i].Name.GetView()) == true)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                     "repeats a material name",
                                     JsonPath(path, "name"));
        }
        if (outScene.Materials[i].Model == SourceMaterialModel::MediumInterface)
        {
            for (usize earlier = 0; earlier < i; ++earlier)
            {
                if (outScene.Materials[earlier].Model == SourceMaterialModel::MediumInterface)
                {
                    return inoutFailure.Fail(SceneSourceStatus::InvalidValue,
                                             "declares a second medium; one bounded medium per scene is supported, "
                                             "so give every boundary object the same medium_interface material",
                                             JsonPath(path, "model"));
                }
            }
        }
    }

    const JsonPath objectsPath(rootPath, "objects");
    const JsonValue objects = root.Get("objects");
    if (objects.Array() == false || objects.Count() == 0)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be a nonempty array", objectsPath);
    }
    if (objects.Count() > MAX_SCENE_SOURCE_OBJECTS)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit, "has too many objects", objectsPath);
    }
    if (outScene.Objects.TryResize(objects.Count()) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the objects", objectsPath);
    }
    DocumentTotals totals;
    for (usize i = 0; i < objects.Count(); ++i)
    {
        const JsonPath path(objectsPath, i);
        status = ReadObject(objects.At(i), outScene.Materials, path, inoutFailure, totals, outScene.Objects[i]);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
        if (IsNameRepeated(outScene.Objects, i, outScene.Objects[i].Name.GetView()) == true)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "repeats an object name", JsonPath(path, "name"));
        }
    }

    const JsonPath lightsPath(rootPath, "lights");
    const JsonValue lights = root.Get("lights");
    if (lights.Valid() == false)
    {
        return SceneSourceStatus::Success;
    }
    if (lights.Array() == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::Malformed, "must be an array", lightsPath);
    }
    if (lights.Count() > MAX_SCENE_SOURCE_LIGHTS)
    {
        return inoutFailure.Fail(SceneSourceStatus::Limit, "has more than 128 lights", lightsPath);
    }
    if (outScene.Lights.TryResize(lights.Count()) == false)
    {
        return inoutFailure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the lights", lightsPath);
    }
    for (usize i = 0; i < lights.Count(); ++i)
    {
        const JsonPath path(lightsPath, i);
        status = ReadLight(lights.At(i), path, inoutFailure, outScene.Lights[i]);
        if (status != SceneSourceStatus::Success)
        {
            return status;
        }
        if (IsNameRepeated(outScene.Lights, i, outScene.Lights[i].Name.GetView()) == true)
        {
            return inoutFailure.Fail(SceneSourceStatus::InvalidValue, "repeats a light name", JsonPath(path, "name"));
        }
    }
    return SceneSourceStatus::Success;
}

[[nodiscard]] LUDUS_INLINE bool IsJsonWhitespace(char value) noexcept
{
    return value == ' ' || value == '\t' || value == '\n' || value == '\r';
}

/// Advance `inoutAt` past JSON whitespace.
void SkipWhitespace(std::string_view text, usize& inoutAt) noexcept
{
    while (inoutAt < text.size() && IsJsonWhitespace(text[inoutAt]) == true)
    {
        ++inoutAt;
    }
}

/// Consume `token` at `inoutAt` after optional whitespace.
[[nodiscard]] bool ConsumeToken(std::string_view text, std::string_view token, usize& inoutAt) noexcept
{
    SkipWhitespace(text, inoutAt);
    if (text.substr(inoutAt, token.size()) != token)
    {
        return false;
    }
    inoutAt += token.size();
    return true;
}
} // namespace

bool IsApertureShapeValid(const ApertureShape& shape) noexcept
{
    // Every comparison is false for NaN, so non-finite sizes fail here too.
    return shape.ScreenWidth > 0.0 && shape.ScreenWidth <= MAX_APERTURE_SCREEN_METRES && shape.ScreenHeight > 0.0 &&
           shape.ScreenHeight <= MAX_APERTURE_SCREEN_METRES && shape.SlitLength > 0.0 &&
           shape.SlitLength <= shape.ScreenHeight && shape.Opening >= 0.0 && shape.Opening < shape.ScreenWidth;
}

bool BuildApertureQuads(const ApertureShape& shape, ApertureQuads& outQuads) noexcept
{
    if (IsApertureShapeValid(shape) == false)
    {
        return false;
    }
    // Halving is exact in binary64, so a screen centred on its slit reproduces hand-written corners.
    const float64 screenX = shape.ScreenWidth * 0.5;
    const float64 screenY = shape.ScreenHeight * 0.5;
    const float64 slitX = shape.Opening * 0.5;
    const float64 slitY = shape.SlitLength * 0.5;
    ApertureQuads quads;
    const auto addQuad = [&quads](float64 left, float64 bottom, float64 right, float64 top) noexcept {
        if (left < right && bottom < top)
        {
            quads.Quads[quads.Count] = {{
                {left, bottom, 0.0},
                {right, bottom, 0.0},
                {right, top, 0.0},
                {left, top, 0.0},
            }};
            ++quads.Count;
        }
    };
    addQuad(-screenX, -screenY, -slitX, screenY);
    addQuad(slitX, -screenY, screenX, screenY);
    addQuad(-slitX, slitY, slitX, screenY);
    addQuad(-slitX, -screenY, slitX, -slitY);
    outQuads = quads;
    return true;
}

std::string_view GetSceneSourceStatusName(SceneSourceStatus status) noexcept
{
    switch (status)
    {
        case SceneSourceStatus::Success:
            return "success";
        case SceneSourceStatus::Malformed:
            return "malformed";
        case SceneSourceStatus::UnsupportedVersion:
            return "unsupported_version";
        case SceneSourceStatus::InvalidValue:
            return "invalid_value";
        case SceneSourceStatus::UnresolvedReference:
            return "unresolved_reference";
        case SceneSourceStatus::InvalidGeometry:
            return "invalid_geometry";
        case SceneSourceStatus::Limit:
            return "limit";
        case SceneSourceStatus::OutOfMemory:
            return "out_of_memory";
    }
    return "unknown";
}

bool IsSceneSourcePrefix(std::string_view prefix) noexcept
{
    usize at = 0;
    if (ConsumeToken(prefix, "{", at) == false || ConsumeToken(prefix, "\"format\"", at) == false ||
        ConsumeToken(prefix, ":", at) == false || ConsumeToken(prefix, "\"", at) == false)
    {
        return false;
    }
    const std::string_view value = prefix.substr(at);
    return value.size() > SCENE_SOURCE_FORMAT.size() &&
           value.substr(0, SCENE_SOURCE_FORMAT.size()) == SCENE_SOURCE_FORMAT &&
           value[SCENE_SOURCE_FORMAT.size()] == '"';
}

SceneSourceStatus ParseSceneSource(std::string_view text, SceneSource& outScene, SceneSourceError& outError) noexcept
{
    SceneSourceError error;
    Failure failure(error);
    const JsonPath rootPath;
    if (text.size() > MAX_SCENE_SOURCE_BYTES)
    {
        const SceneSourceStatus status = failure.Fail(SceneSourceStatus::Limit, "the document is too large", rootPath);
        outError = error;
        return status;
    }
    JsonLimits limits;
    limits.MaxInputBytes = MAX_SCENE_SOURCE_BYTES;
    limits.MaxWorkspaceBytes = MAX_DOCUMENT_WORKSPACE_BYTES;
    limits.MaxDepth = MAX_DOCUMENT_DEPTH;
    limits.MaxObjectMembers = MAX_DOCUMENT_MEMBERS;
    limits.MaxArrayElements = MAX_SCENE_SOURCE_CORNERS;
    limits.MaxValues = MAX_DOCUMENT_VALUES;
    limits.MaxStringBytes = MAX_SCENE_SOURCE_TEXT_BYTES;
    JsonDocument document;
    ParseError parseError;
    SceneSourceStatus status = SceneSourceStatus::Success;
    switch (document.Read(text, parseError, limits))
    {
        case ParseStatus::Ok:
            break;
        case ParseStatus::LimitExceeded:
            status = failure.Fail(SceneSourceStatus::Limit, "the document exceeds a parser limit", rootPath);
            break;
        case ParseStatus::OutOfMemory:
            status = failure.Fail(SceneSourceStatus::OutOfMemory, "cannot allocate the parser workspace", rootPath);
            break;
        case ParseStatus::DuplicateKey:
            status = failure.Fail(SceneSourceStatus::Malformed, "the document repeats a member", rootPath);
            break;
        case ParseStatus::InvalidSyntax:
        case ParseStatus::InvalidEncoding:
        case ParseStatus::InvalidState:
            status = failure.Fail(SceneSourceStatus::Malformed, "the document is not valid JSON", rootPath);
            break;
    }
    SceneSource scene;
    if (status == SceneSourceStatus::Success)
    {
        status = ReadDocument(document.Root(), failure, scene);
    }
    if (status != SceneSourceStatus::Success)
    {
        outError = error;
        return status;
    }
    outScene = static_cast<SceneSource&&>(scene);
    return SceneSourceStatus::Success;
}
} // namespace ludus::content::scene_source
