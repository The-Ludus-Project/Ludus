// Separation of a dominant environment peak into a directional light: synthetic latitude/longitude skies whose disk
// has a known direction and energy.

#include "import_test_support.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/runtime/resources/scene.h>

#include "importers/environment_sun.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <limits>
#include <string>

namespace
{
using namespace ludus::scene_import_tests;
using namespace ludus::content::scene_cook;
using namespace ludus::content::scene_cook::importers;
namespace format = ludus::content::scene_format;
namespace math = ludus::foundation::math;
namespace resources = ludus::resources;
using ludus::content::Status;
using ludus::foundation::Array;
using ludus::foundation::core::float32;
using ludus::foundation::core::float64;
using ludus::foundation::core::uint32;
using ludus::foundation::core::usize;

constexpr uint32 SKY_WIDTH = 1024;
constexpr uint32 SKY_HEIGHT = 512;
constexpr float64 TEXEL_RADIANS = math::kPi / SKY_HEIGHT;
/// Samples along each axis of a texel that the disk crosses.
constexpr uint32 DISK_SUPERSAMPLES = 32;
/// Linear limb darkening: L(r) = L(0) (1 - u (1 - sqrt(1 - r^2))). Its mean over the disk is 1 - u / 3.
constexpr float64 LIMB_DARKENING = 0.6;
constexpr float64 MEAN_LIMB_FACTOR = 1 - LIMB_DARKENING / 3;
constexpr float64 IRRADIANCE_TOLERANCE = 0.005;

struct SkyDisk final
{
    math::Vector3d DirectionToSun{};
    float64 RadiusRadians = math::DegreesToRadians(1.0);
    math::Vector3d CentreRadiance{20000, 18000, 15000};
    math::Vector3d SkyRadiance{1, 2, 4};
    /// Radiance that a clipping capture stores at most.
    float64 Ceiling = std::numeric_limits<float64>::infinity();
    /// Fall linearly from the centre to zero, like the glow of a veiled sun, instead of darkening toward the limb.
    bool HasConeProfile = false;
};
[[nodiscard]] math::Vector3d MakeSkyDirection(float64 row, float64 column)
{
    const float64 polar = row * TEXEL_RADIANS;
    const float64 longitude = column * math::kTau / SKY_WIDTH;
    return {math::Sin(polar) * math::Cos(longitude), math::Cos(polar), math::Sin(polar) * math::Sin(longitude)};
}
[[nodiscard]] float64 GetTexelSolidAngle(uint32 row)
{
    return (math::Cos(row * TEXEL_RADIANS) - math::Cos((row + 1) * TEXEL_RADIANS)) * math::kTau / SKY_WIDTH;
}
/// Limb factor of the disk averaged over the solid angle of a texel, zero outside the disk.
[[nodiscard]] float64 SampleDisk(const SkyDisk& disk, uint32 row, uint32 column)
{
    const math::Vector3d centre = MakeSkyDirection(row + 0.5, column + 0.5);
    const float64 reach = disk.RadiusRadians + 2 * TEXEL_RADIANS;
    if (math::Dot(centre, disk.DirectionToSun) < math::Cos(reach))
    {
        return 0;
    }
    float64 sum = 0;
    float64 weightSum = 0;
    for (uint32 y = 0; y < DISK_SUPERSAMPLES; ++y)
    {
        // Equal steps of the polar angle cover less solid angle toward a pole.
        const float64 weight = math::Sin((row + (y + 0.5) / DISK_SUPERSAMPLES) * TEXEL_RADIANS);
        for (uint32 x = 0; x < DISK_SUPERSAMPLES; ++x)
        {
            const math::Vector3d direction =
                MakeSkyDirection(row + (y + 0.5) / DISK_SUPERSAMPLES, column + (x + 0.5) / DISK_SUPERSAMPLES);
            const float64 offset = math::Length(direction - disk.DirectionToSun) / disk.RadiusRadians;
            weightSum += weight;
            if (offset < 1)
            {
                sum +=
                    weight * (disk.HasConeProfile == true ? 1 - offset
                                                          : 1 - LIMB_DARKENING * (1 - math::Sqrt(1 - offset * offset)));
            }
        }
    }
    return sum / weightSum;
}
[[nodiscard]] DecodedLightingImage MakeSky(const SkyDisk& disk)
{
    DecodedLightingImage image;
    image.Width = SKY_WIDTH;
    image.Height = SKY_HEIGHT;
    REQUIRE(image.Rgb.TryResize(usize{SKY_WIDTH} * SKY_HEIGHT * LIGHTING_IMAGE_CHANNEL_COUNT) == true);
    usize sample = 0;
    for (uint32 row = 0; row < SKY_HEIGHT; ++row)
    {
        for (uint32 column = 0; column < SKY_WIDTH; ++column)
        {
            const math::Vector3d radiance = disk.SkyRadiance + disk.CentreRadiance * SampleDisk(disk, row, column);
            for (const float64 channel : {radiance.X, radiance.Y, radiance.Z})
            {
                image.Rgb[sample++] = static_cast<float32>(math::Min(channel, disk.Ceiling));
            }
        }
    }
    return image;
}
/// RGB radiance integral over the sphere.
[[nodiscard]] math::Vector3d Integrate(const DecodedLightingImage& image)
{
    math::CompensatedSum red;
    math::CompensatedSum green;
    math::CompensatedSum blue;
    for (uint32 row = 0; row < image.Height; ++row)
    {
        const float64 solidAngle = GetTexelSolidAngle(row);
        for (uint32 column = 0; column < image.Width; ++column)
        {
            const usize at = (usize{row} * image.Width + column) * LIGHTING_IMAGE_CHANNEL_COUNT;
            red.Add(static_cast<float64>(image.Rgb[at]) * solidAngle);
            green.Add(static_cast<float64>(image.Rgb[at + 1]) * solidAngle);
            blue.Add(static_cast<float64>(image.Rgb[at + 2]) * solidAngle);
        }
    }
    return {red.GetResult(), green.GetResult(), blue.GetResult()};
}
void CheckSeparatedDisk(const SkyDisk& disk)
{
    const DecodedLightingImage original = MakeSky(disk);
    DecodedLightingImage image = MakeSky(disk);
    SunSeparation sun;
    REQUIRE(SeparateEnvironmentSun({1, 1, 1}, image, sun) == Status::Ok);
    REQUIRE(sun.Outcome == SunSeparationOutcome::Separated);

    CHECK(math::Length(sun.DirectionToSunWorld) == Catch::Approx(1).epsilon(1e-12));
    CHECK(math::Length(sun.DirectionToSunWorld - disk.DirectionToSun) < TEXEL_RADIANS);
    const float64 diskSolidAngle = math::kPi * disk.RadiusRadians * disk.RadiusRadians;
    const math::Vector3d expected = disk.CentreRadiance * (diskSolidAngle * MEAN_LIMB_FACTOR);
    CHECK(sun.IrradianceRgb.X == Catch::Approx(expected.X).epsilon(IRRADIANCE_TOLERANCE));
    CHECK(sun.IrradianceRgb.Y == Catch::Approx(expected.Y).epsilon(IRRADIANCE_TOLERANCE));
    CHECK(sun.IrradianceRgb.Z == Catch::Approx(expected.Z).epsilon(IRRADIANCE_TOLERANCE));
    // Texels on the limb widen the removed area by at most about one texel.
    CHECK(sun.AngularRadiusRadians > disk.RadiusRadians - 0.5 * TEXEL_RADIANS);
    CHECK(sun.AngularRadiusRadians < disk.RadiusRadians + TEXEL_RADIANS);

    // The light and the residual texels together hold the original radiance integral.
    const math::Vector3d before = Integrate(original);
    const math::Vector3d after = Integrate(image) + sun.IrradianceRgb;
    constexpr float64 BINARY32_EPSILON = static_cast<float64>(std::numeric_limits<float32>::epsilon());
    CHECK(after.X == Catch::Approx(before.X).epsilon(BINARY32_EPSILON));
    CHECK(after.Y == Catch::Approx(before.Y).epsilon(BINARY32_EPSILON));
    CHECK(after.Z == Catch::Approx(before.Z).epsilon(BINARY32_EPSILON));

    // The filled texels join the sky, and no other texel changed.
    uint32 changed = 0;
    float32 largest = 0;
    for (usize i = 0; i < image.Rgb.GetSize(); ++i)
    {
        changed += image.Rgb[i] != original.Rgb[i] ? 1 : 0;
        largest = math::Max(largest, image.Rgb[i]);
    }
    CHECK(changed == sun.RegionTexels * LIGHTING_IMAGE_CHANNEL_COUNT);
    // Partially covered limb texels below one percent of the peak stay, and bound the residual.
    CHECK(static_cast<float64>(largest) < 0.011 * disk.CentreRadiance.X);
}
[[nodiscard]] SunSeparation CheckRejected(const SkyDisk& disk, SunSeparationOutcome outcome)
{
    const DecodedLightingImage original = MakeSky(disk);
    DecodedLightingImage image = MakeSky(disk);
    SunSeparation sun;
    REQUIRE(SeparateEnvironmentSun({1, 1, 1}, image, sun) == Status::Ok);
    CHECK(sun.Outcome == outcome);
    CHECK(DescribeSunRejection(sun.Outcome).empty() == false);
    for (usize i = 0; i < image.Rgb.GetSize(); ++i)
    {
        if (image.Rgb[i] != original.Rgb[i])
        {
            FAIL("a rejected separation changed a texel");
        }
    }
    return sun;
}
[[nodiscard]] math::Vector3d MakeSunDirection(float64 elevationDegrees, float64 longitudeDegrees)
{
    const float64 elevation = math::DegreesToRadians(elevationDegrees);
    const float64 longitude = math::DegreesToRadians(longitudeDegrees);
    return {math::Cos(elevation) * math::Cos(longitude),
            math::Sin(elevation),
            math::Cos(elevation) * math::Sin(longitude)};
}
} // namespace

TEST_CASE("A solar disk of known radiance separates with its direction, irradiance and energy",
          "[scene_cook][environment-sun]")
{
    CheckSeparatedDisk({ .DirectionToSun = MakeSunDirection(40, 65) });
}

TEST_CASE("A solar disk across the longitude seam separates as one peak", "[scene_cook][environment-sun]")
{
    CheckSeparatedDisk({ .DirectionToSun = MakeSunDirection(30, 0.1) });
}

TEST_CASE("A solar disk over a pole separates as one peak", "[scene_cook][environment-sun]")
{
    CheckSeparatedDisk({ .DirectionToSun = MakeSunDirection(89.5, 200) });
}

TEST_CASE("The radiance scale of an environment applies to its separated sun", "[scene_cook][environment-sun]")
{
    const SkyDisk disk{ .DirectionToSun = MakeSunDirection(40, 65) };
    DecodedLightingImage unscaled = MakeSky(disk);
    DecodedLightingImage scaled = MakeSky(disk);
    SunSeparation reference;
    SunSeparation sun;
    REQUIRE(SeparateEnvironmentSun({1, 1, 1}, unscaled, reference) == Status::Ok);
    REQUIRE(SeparateEnvironmentSun({2, 2, 2}, scaled, sun) == Status::Ok);
    CHECK(sun.IrradianceRgb.X == Catch::Approx(2 * reference.IrradianceRgb.X).epsilon(1e-12));
    CHECK(sun.PeakLuminance == Catch::Approx(2 * reference.PeakLuminance).epsilon(1e-12));
    CHECK(sun.HorizontalIrradianceShare == Catch::Approx(reference.HorizontalIrradianceShare).epsilon(1e-12));
}

TEST_CASE("An overcast sky keeps its texels and explains why it has no Sun", "[scene_cook][environment-sun]")
{
    constexpr float64 CLOUD_RADIUS_DEGREES = 20;
    const SunSeparation overcast = CheckRejected(
        {
            .DirectionToSun = MakeSunDirection(50, 65),
            .RadiusRadians = math::DegreesToRadians(CLOUD_RADIUS_DEGREES),
            .CentreRadiance = {8, 8, 8},
            .SkyRadiance = {1, 1, 1},
        },
        SunSeparationOutcome::NoDominantPeak);
    CHECK(overcast.PeakContrast > 1);
    // A bright but wide glow passes the contrast test and still casts no sharp shadow.
    const SunSeparation glow = CheckRejected(
        {
            .DirectionToSun = MakeSunDirection(50, 65),
            .RadiusRadians = math::DegreesToRadians(CLOUD_RADIUS_DEGREES),
            .CentreRadiance = {4000, 4000, 4000},
            .SkyRadiance = {1, 1, 1},
            .HasConeProfile = true,
        },
        SunSeparationOutcome::NoDominantPeak);
    CHECK(glow.FacingIrradianceShare > 0.5);
    // A compact lamp that contributes little irradiance does not dominate either.
    const SunSeparation lamp = CheckRejected(
        {
            .DirectionToSun = MakeSunDirection(50, 65),
            .CentreRadiance = {200, 200, 200},
            .SkyRadiance = {1, 1, 1},
        },
        SunSeparationOutcome::NoDominantPeak);
    CHECK(lamp.PeakContrast > 100);
}

TEST_CASE("A flat plateau at the peak is reported as a clipped sun", "[scene_cook][environment-sun]")
{
    constexpr float64 CAPTURE_CEILING = 1000;
    const SunSeparation sun = CheckRejected(
        {
            .DirectionToSun = MakeSunDirection(40, 65),
            .CentreRadiance = {20000, 20000, 20000},
            .Ceiling = CAPTURE_CEILING,
        },
        SunSeparationOutcome::ClippedPeak);
    CHECK(sun.PlateauTexels > 4);
    CHECK(sun.PeakLuminance == Catch::Approx(CAPTURE_CEILING));
}

TEST_CASE("Separation rejects malformed images and reports missing ones", "[scene_cook][environment-sun]")
{
    DecodedLightingImage image;
    SunSeparation sun;
    REQUIRE(SeparateEnvironmentSun({1, 1, 1}, image, sun) == Status::Ok);
    CHECK(sun.Outcome == SunSeparationOutcome::NoImage);
    image.Width = 2;
    image.Height = 1;
    CHECK(SeparateEnvironmentSun({1, 1, 1}, image, sun) == Status::Invalid);
    REQUIRE(image.Rgb.TryResize(usize{2} * LIGHTING_IMAGE_CHANNEL_COUNT) == true);
    REQUIRE(SeparateEnvironmentSun({1, 1, 1}, image, sun) == Status::Ok);
    CHECK(sun.Outcome == SunSeparationOutcome::NoDominantPeak);
}

namespace
{
/// Write a sky as a little-endian PFM, whose rows run from the bottom up.
void WriteSky(std::string_view path, const DecodedLightingImage& image)
{
    std::string bytes = "PF\n" + std::to_string(image.Width) + " " + std::to_string(image.Height) + "\n-1\n";
    const usize rowSamples = usize{image.Width} * LIGHTING_IMAGE_CHANNEL_COUNT;
    for (uint32 row = image.Height; row-- > 0;)
    {
        bytes.append(reinterpret_cast<const char*>(image.Rgb.GetData() + row * rowSamples),
                     rowSamples * sizeof(float32));
    }
    WriteFile(path, bytes);
}
[[nodiscard]] std::string_view GetReport(const BestEffortResult& result)
{
    return {reinterpret_cast<const char*>(result.Report.GetData()), result.Report.GetSize()};
}
} // namespace

TEST_CASE("An import with a separated sun cooks one enabled directional light and the residual sky",
          "[scene_cook][environment-sun]")
{
    const SkyDisk disk{ .DirectionToSun = MakeSunDirection(40, 65) };
    const DecodedLightingImage sky = MakeSky(disk);
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("scene.obj"), "v 0 0 0\nv 1 0 0\nv 0 0 -1\nf 1 2 3\n");
    WriteSky(scratch.GetPath("sky.pfm"), sky);
    BestEffortOptions options;
    options.EnvironmentFile = "sky.pfm";
    BestEffortResult original;
    CookError error;
    REQUIRE(ImportObjBestEffort(scratch.GetPath("scene.obj"), options, original, error) == true);
    CHECK(GetReport(original).find("\"sun\"") == std::string_view::npos);
    resources::SceneDefinition before;
    REQUIRE(resources::SceneDefinition::Decode(original.Bundle.GetData(), original.Bundle.GetSize(), before) ==
            resources::Status::Ok);
    REQUIRE(before.Lights.IsEmpty() == true);

    options.ShouldSeparateSun = true;
    BestEffortResult result;
    REQUIRE(ImportObjBestEffort(scratch.GetPath("scene.obj"), options, result, error) == true);
    INFO(GetReport(result));
    resources::SceneDefinition scene;
    REQUIRE(resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), scene) ==
            resources::Status::Ok);
    REQUIRE(scene.Lights.GetSize() == 1);
    const resources::SceneLight& sun = scene.Lights[0];
    CHECK(sun.SourceId == format::ENVIRONMENT_SUN_SOURCE_ID);
    CHECK(sun.Kind == resources::SceneLightKind::Directional);
    CHECK(sun.IsEnabled == true);
    CHECK(sun.AngularRadiusRadians > 0);
    const math::Vector3d direction{static_cast<float64>(sun.DirectionWorld.X),
                                   static_cast<float64>(sun.DirectionWorld.Y),
                                   static_cast<float64>(sun.DirectionWorld.Z)};
    CHECK(math::Length(direction + disk.DirectionToSun) < TEXEL_RADIANS);
    REQUIRE(scene.Environment.Pixels.GetSize() == before.Environment.Pixels.GetSize());
    CHECK(GetReport(result).find("\"outcome\": \"separated\"") != std::string_view::npos);
    CHECK(GetReport(result).find("\"scene_format_version\": 27") != std::string_view::npos);

    // Cooking the same source again gives the same bytes.
    BestEffortResult repeated;
    REQUIRE(ImportObjBestEffort(scratch.GetPath("scene.obj"), options, repeated, error) == true);
    REQUIRE(repeated.Bundle.GetSize() == result.Bundle.GetSize());
    CHECK(std::memcmp(repeated.Bundle.GetData(), result.Bundle.GetData(), result.Bundle.GetSize()) == 0);

    // The dry run that feeds the World import preview measures the same light without cooking.
    options.IsDryRun = true;
    BestEffortResult preview;
    REQUIRE(ImportObjBestEffort(scratch.GetPath("scene.obj"), options, preview, error) == true);
    CHECK(preview.Bundle.IsEmpty() == true);
    const auto getSunSection = [](const BestEffortResult& imported) {
        const std::string_view report = GetReport(imported);
        const usize begin = report.find("\"sun\"");
        REQUIRE(begin != std::string_view::npos);
        return report.substr(begin, report.find('}', begin) - begin);
    };
    CHECK(getSunSection(preview) == getSunSection(result));
}

TEST_CASE("An import reports why an environment has no separable sun", "[scene_cook][environment-sun]")
{
    ScratchDirectory scratch;
    WriteFile(scratch.GetPath("scene.obj"), "v 0 0 0\nv 1 0 0\nv 0 0 -1\nf 1 2 3\n");
    WriteSky(scratch.GetPath("sky.pfm"), MakeSky({ .CentreRadiance = {0, 0, 0} }));
    BestEffortOptions options;
    options.EnvironmentFile = "sky.pfm";
    BestEffortResult original;
    CookError error;
    REQUIRE(ImportObjBestEffort(scratch.GetPath("scene.obj"), options, original, error) == true);
    options.ShouldSeparateSun = true;
    BestEffortResult result;
    REQUIRE(ImportObjBestEffort(scratch.GetPath("scene.obj"), options, result, error) == true);
    CHECK(GetReport(result).find("SUN_NOT_SEPARATED") != std::string_view::npos);
    CHECK(GetReport(result).find("\"outcome\": \"no_dominant_peak\"") != std::string_view::npos);
    // A rejected map cooks the bytes of an import without the option.
    REQUIRE(result.Bundle.GetSize() == original.Bundle.GetSize());
    CHECK(std::memcmp(result.Bundle.GetData(), original.Bundle.GetData(), original.Bundle.GetSize()) == 0);

    // A scene without an environment reports the same option as unusable.
    options.EnvironmentFile = {};
    REQUIRE(ImportObjBestEffort(scratch.GetPath("scene.obj"), options, result, error) == true);
    CHECK(GetReport(result).find("has no environment image") != std::string_view::npos);
}
