#include <ludus/content/camera_source/physical_camera_source.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <string>

using namespace ludus::content::camera_source;
using namespace ludus::gameplay::camera;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint8;

namespace
{
using Status = PhysicalCameraSourceStatus;
using Storage = StaticArray<uint8, MAX_PHYSICAL_CAMERA_JSON_BYTES>;

constexpr CameraVerticalFov AUTHORED_FOV{VerticalFovRole::Authored, 1.0F};
constexpr CameraVerticalFov NO_FOV{};

std::string Write(const PhysicalCameraSettings& settings)
{
    Storage storage{};
    std::string_view text;
    REQUIRE(WritePhysicalCamera(settings, {storage.GetData(), storage.GetSize()}, text) == Status::Success);
    return std::string(text);
}

/// Field of view stored beside settings in their owning camera object.
CameraVerticalFov GetStoredFov(const PhysicalCameraSettings& settings)
{
    return settings.Lens.Authority == CameraFieldOfViewAuthority::FocalLength
               ? NO_FOV
               : CameraVerticalFov{VerticalFovRole::Authored, settings.Lens.VerticalFov};
}

void RequireRoundTrip(const PhysicalCameraSettings& settings)
{
    const std::string text = Write(settings);
    CAPTURE(text);
    PhysicalCameraSettings read;
    PhysicalCameraSourceError error;
    const Status status = ParsePhysicalCamera(text, GetStoredFov(settings), read, error);
    CAPTURE(std::string(error.Member.GetView()), std::string(error.Message.GetView()));
    REQUIRE(status == Status::Success);
    CHECK(read == settings);
    CHECK(Write(read) == text);
}

void CheckRejected(std::string_view text,
                   const CameraVerticalFov& fov,
                   Status status,
                   std::string_view member,
                   std::string_view message)
{
    CAPTURE(std::string(text));
    PhysicalCameraSettings settings;
    settings.Lens.FNumber = 7.0F;
    const PhysicalCameraSettings before = settings;
    PhysicalCameraSourceError error;
    CHECK(ParsePhysicalCamera(text, fov, settings, error) == status);
    CHECK(error.Status == status);
    CHECK(error.Member.GetView() == member);
    CHECK(error.Message.GetView() == message);
    CHECK(settings == before);
}
} // namespace

TEST_CASE("An empty physical camera is the Game default at the camera's field of view", "[camera][physical]")
{
    PhysicalCameraSettings settings;
    PhysicalCameraSourceError error;
    REQUIRE(ParsePhysicalCamera("{}", AUTHORED_FOV, settings, error) == Status::Success);
    CHECK(settings == PhysicalCameraSettings{});
    CHECK(error.Status == Status::Success);
}

TEST_CASE("Every preset and authority round-trips through canonical JSON", "[camera][physical]")
{
    for (const CameraPreset& preset : GetCameraPresets())
    {
        CAPTURE(std::string(preset.Name));
        RequireRoundTrip(preset.Settings);
    }
    PhysicalCameraSettings settings;
    settings.Sensor =
    {
        .WidthMillimetres = 24.89F,
        .HeightMillimetres = 18.66F,
        .GateFit = CameraGateFit::Fill,
        .AnamorphicSqueeze = 2.0F,
    };
    settings.Lens =
    {
        .Authority = CameraFieldOfViewAuthority::FocalLength,
        .VerticalFov = 0.0F,
        .FocalLengthMillimetres = 50.0F,
        .FNumber = 1.4F,
        .TStop = 1.7F,
        .IsFocusedAtInfinity = true,
        .FocusDistance = 0.0F,
        .BladeCount = 9,
        .BladeRotation = 0.1F,
    };
    settings.Shutter =
    {
        .Authority = CameraShutterAuthority::Angle,
        .ExposureTimeSeconds = 0.0F,
        .AngleDegrees = 172.8F,
        .FrameRate = 23.976F,
        .OffsetSeconds = -0.001F,
    };
    settings.Sensitivity = { .Iso = 800.0F, .CompensationStops = -0.33F };
    settings.Exposure.Policy = CameraExposurePolicy::Manual;
    settings.Exposure.Priority = CameraExposurePriority::Iso;
    settings.Exposure.ManualExposureValue100 = 9.7F;
    settings.WhiteBalance = { .IsEnabled = true, .TemperatureKelvin = 3200.0F, .TintDuv = -0.003F };
    settings.Effects =
    {
        .DepthOfField = CameraEffectPolicy::Override,
        .OverrideFNumber = 0.95F,
        .MotionBlur = CameraEffectPolicy::Override,
        .OverrideExposureTimeSeconds = 0.0125F,
    };
    settings.MetresPerWorldUnit = 0.01F;
    RequireRoundTrip(settings);
    settings.Effects = { .DepthOfField = CameraEffectPolicy::Physical, .MotionBlur = CameraEffectPolicy::Physical };
    settings.Exposure.Policy = CameraExposurePolicy::Physical;
    settings.Exposure.ManualExposureValue100 = 0.0F;
    RequireRoundTrip(settings);
}

TEST_CASE("A saved camera spells decimals as an author would", "[camera][physical]")
{
    const std::string text = Write(PhysicalCameraSettings{});
    CHECK(text.find("\"f_number\":2.8,") != std::string::npos);
    CHECK(text.find("\"min_exposure_time_seconds\":1e-7") != std::string::npos);
    // The stored field of view belongs to the camera object, and unused members are omitted.
    CHECK(text.find("focal_length_mm") == std::string::npos);
    CHECK(text.find("vertical_fov") == std::string::npos);
    CHECK(text.find("angle_degrees") == std::string::npos);
    CHECK(text.find("white_balance") == std::string::npos);
}

TEST_CASE("The shortest decimal reads back as the same binary32 value", "[camera][physical]")
{
    CHECK(GetShortestDecimal(0.1F) == 0.1);
    CHECK(GetShortestDecimal(-2.8F) == -2.8);
    CHECK(GetShortestDecimal(100.0F) == 100.0);
    CHECK(GetShortestDecimal(0.0F) == 0.0);
    CHECK(GetShortestDecimal(1.0F / 60.0F) == 0.016666668);
    CHECK(std::isinf(GetShortestDecimal(std::numeric_limits<float32>::infinity())));
    uint32 state = 1;
    for (uint32 index = 0; index < 20000; ++index)
    {
        // Numerical Recipes' 32-bit linear congruential generator covers every exponent.
        state = state * 1664525U + 1013904223U;
        float32 value = 0.0F;
        std::memcpy(&value, &state, sizeof(value));
        if (std::isfinite(value) == false)
        {
            continue;
        }
        if (static_cast<float32>(GetShortestDecimal(value)) != value)
        {
            CAPTURE(value, state);
            FAIL_CHECK("does not round-trip");
        }
    }
}

TEST_CASE("A physical camera supplies one field of view and one shutter value", "[camera][physical]")
{
    constexpr std::string_view FOCAL = R"({"lens":{"focal_length_mm":35}})";
    CheckRejected(FOCAL,
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "lens.focal_length_mm",
                  "conflicts with the camera's vertical_fov_degrees; remove one of the two");
    CheckRejected("{}",
                  NO_FOV,
                  Status::Malformed,
                  "lens.focal_length_mm",
                  "is missing; add it, or give the camera a vertical_fov_degrees");
    CheckRejected(R"({"shutter":{"exposure_time_seconds":0.01,"angle_degrees":180}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "shutter.angle_degrees",
                  "conflicts with shutter.exposure_time_seconds; remove one of the two");

    // A stored copy of the resolved field of view is no conflict.
    PhysicalCameraSettings settings;
    PhysicalCameraSourceError error;
    REQUIRE(ParsePhysicalCamera(FOCAL, {VerticalFovRole::Derived, 0.5F}, settings, error) == Status::Success);
    CHECK(settings.Lens.Authority == CameraFieldOfViewAuthority::FocalLength);
    CHECK(settings.Lens.FocalLengthMillimetres == 35.0F);
    CHECK(settings.Lens.VerticalFov == 0.0F);
    REQUIRE(ParsePhysicalCamera("{}", {VerticalFovRole::Derived, 0.5F}, settings, error) == Status::Success);
    CHECK(settings.Lens.Authority == CameraFieldOfViewAuthority::VerticalFov);
    CHECK(settings.Lens.VerticalFov == 0.5F);
}

TEST_CASE("A stored field of view matches the sensor height behind the focal length", "[camera][physical]")
{
    PhysicalCameraSettings settings;
    CHECK(ComputeStoredVerticalFov(settings) == settings.Lens.VerticalFov);
    settings.Lens.Authority = CameraFieldOfViewAuthority::FocalLength;
    settings.Lens.VerticalFov = 0.0F;
    settings.Lens.FocalLengthMillimetres = 50.0F;
    settings.Sensor.AnamorphicSqueeze = 2.0F;
    // 2 atan(12 / 50) for the 24 mm high default sensor, whichever sensor side the viewport matches.
    for (const CameraGateFit fit :
         {CameraGateFit::Fill, CameraGateFit::Overscan, CameraGateFit::Horizontal, CameraGateFit::Vertical})
    {
        settings.Sensor.GateFit = fit;
        CHECK(std::abs(static_cast<float64>(ComputeStoredVerticalFov(settings)) - 2 * std::atan(12.0 / 50.0)) < 1e-6);
    }
}

TEST_CASE("Blade counts may be spelled as whole decimals", "[camera][physical]")
{
    PhysicalCameraSettings settings;
    PhysicalCameraSourceError error;
    REQUIRE(ParsePhysicalCamera(R"({"lens":{"blade_count":5.0}})", AUTHORED_FOV, settings, error) == Status::Success);
    CHECK(settings.Lens.BladeCount == 5);
    CheckRejected(R"({"lens":{"blade_count":1e12}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "lens.blade_count",
                  "4294967300 is outside 3 to 32");
}

TEST_CASE("Rejected physical cameras name the member and its repair", "[camera][physical]")
{
    CheckRejected(R"({"lens":{"f_number":0}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "lens.f_number",
                  "0 is outside 0.1 to 1000");
    CheckRejected(R"({"sensor":{"width_mm":1e40}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "sensor.width_mm",
                  "a nonfinite number is outside 0.1 to 10000 mm");
    CheckRejected(R"({"lens":{"focus_distance":0}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "lens.focus_distance",
                  "0 is outside 0.000001 to 1000000000 world units; focus farther away at infinity");
    CheckRejected(R"({"lens":{"focus_distance":"far"}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "lens.focus_distance",
                  "must be a positive number of world units or \"infinity\"");
    CheckRejected(R"({"lens":{"aperture":2}})",
                  AUTHORED_FOV,
                  Status::Malformed,
                  "lens.aperture",
                  "is unknown; use focal_length_mm, f_number, t_stop, focus_distance, blade_count, blade_rotation");
    CheckRejected(R"({"iris":{}})",
                  AUTHORED_FOV,
                  Status::Malformed,
                  "iris",
                  "is unknown; use sensor, lens, shutter, sensitivity, exposure, white_balance, effects or "
                  "metres_per_world_unit");
    CheckRejected(R"({"lens":[]})", AUTHORED_FOV, Status::Malformed, "lens", "must be an object");
    CheckRejected("[]", AUTHORED_FOV, Status::Malformed, "", "must be an object");
    CheckRejected("{", AUTHORED_FOV, Status::Malformed, "", "is not a JSON object of a physical camera");
    CheckRejected(R"({"sensor":{"gate_fit":"wide"}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "sensor.gate_fit",
                  "must be one of \"fill\", \"overscan\", \"horizontal\", \"vertical\"");
    CheckRejected(R"({"lens":{"blade_count":5.5}})",
                  AUTHORED_FOV,
                  Status::Malformed,
                  "lens.blade_count",
                  "must be a whole number that is not negative");
    CheckRejected(R"({"lens":{"f_number":"2.8"}})",
                  AUTHORED_FOV,
                  Status::Malformed,
                  "lens.f_number",
                  "must be a number");
    CheckRejected(R"({"effects":{"override_f_number":2}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "effects.override_f_number",
                  "conflicts with effects.depth_of_field; change or remove one of the two");
    CheckRejected(R"({"white_balance":{}})",
                  AUTHORED_FOV,
                  Status::InvalidValue,
                  "white_balance.temperature_kelvin",
                  "0 is outside 1667 to 25000 K");
}

TEST_CASE("Writing a physical camera reports invalid settings and small buffers", "[camera][physical]")
{
    Storage storage{};
    std::string_view text = "unchanged";
    PhysicalCameraSettings settings;
    settings.Lens.FNumber = 0.0F;
    CHECK(WritePhysicalCamera(settings, {storage.GetData(), storage.GetSize()}, text) == Status::InvalidValue);
    CHECK(WritePhysicalCamera({}, {storage.GetData(), 64}, text) == Status::CapacityExceeded);
    CHECK(text == "unchanged");
}
