// Installed-SDK evidence for a separated environment sun: a game project imports a source with the option, assembles
// its cooked World and decodes the light and the residual sky it would draw. CI also runs this consumer against a
// relocated copy of the SDK. See docs/development/best-effort-scene-import.md#separating-the-sun-of-an-environment.
#include <ludus/content/content.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/runtime/resources/scene.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include <unistd.h>

namespace
{
namespace format = ludus::content::scene_format;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace resources = ludus::resources;
namespace scene_cook = ludus::content::scene_cook;
using ludus::foundation::Array;
using ludus::foundation::float32;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;

static_assert(format::MAX_LIGHT_ANGULAR_RADIUS_RADIANS <= renderer::MAX_DIRECTIONAL_ANGULAR_RADIUS_RADIANS,
              "the renderer draws every cooked angular size unchanged");

constexpr uint32 SKY_WIDTH = 64;
constexpr uint32 SKY_HEIGHT = 32;
/// The texel that holds the whole sun, counted from the top row.
constexpr uint32 SUN_ROW = 8;
constexpr uint32 SUN_COLUMN = 20;
constexpr float32 SKY_RADIANCE = 1;
constexpr float32 SUN_RADIANCE = 4096;

struct ScratchProject final
{
    std::string Root;

    explicit ScratchProject(const char* path) : Root(path) {}
    ScratchProject(const ScratchProject&) = delete;
    ScratchProject& operator=(const ScratchProject&) = delete;
    ~ScratchProject()
    {
        std::error_code ignored;
        std::filesystem::remove_all(Root, ignored);
    }
};
/// Number the identities of one run; a shipped tool uses the platform's entropy instead.
void WriteNextUuid(void* context, uint8 (&outBytes)[16]) noexcept
{
    uint8& count = *static_cast<uint8*>(context);
    for (uint8& byte : outBytes)
    {
        byte = 0;
    }
    outBytes[0] = ++count;
}
[[nodiscard]] bool TryWriteSource(const std::string& directory)
{
    std::error_code error;
    if (std::filesystem::create_directory(directory, error) == false)
    {
        return false;
    }
    std::ofstream scene(directory + "/scene.obj");
    scene << "v -1 0 1\nv 1 0 1\nv 1 0 -1\nv -1 0 -1\nf 1 2 3 4\n";
    std::ofstream license(directory + "/LICENSE.txt");
    license << "CC0 synthetic fixture\n";
    std::ofstream sky(directory + "/sky.pfm", std::ios::binary);
    sky << "PF\n" << SKY_WIDTH << " " << SKY_HEIGHT << "\n-1\n";
    // PFM rows run from the bottom up.
    for (uint32 row = SKY_HEIGHT; row-- > 0;)
    {
        for (uint32 column = 0; column < SKY_WIDTH; ++column)
        {
            const float32 radiance = row == SUN_ROW && column == SUN_COLUMN ? SUN_RADIANCE : SKY_RADIANCE;
            const float32 rgb[] = {radiance, radiance, radiance};
            sky.write(reinterpret_cast<const char*>(rgb), sizeof(rgb));
        }
    }
    return scene.good() == true && license.good() == true && sky.good() == true;
}
/// The decoded light points away from the sun texel and carries its removed radiance integral.
[[nodiscard]] bool IsExpectedSun(const resources::SceneLight& light) noexcept
{
    constexpr float32 TOLERANCE = 1e-3F;
    const float32 polar = (SUN_ROW + 0.5F) * math::kPiF / SKY_HEIGHT;
    const float32 longitude = (SUN_COLUMN + 0.5F) * math::kTauF / SKY_WIDTH;
    const math::Vector3 toSun{math::Sin(polar) * math::Cos(longitude),
                              math::Cos(polar),
                              math::Sin(polar) * math::Sin(longitude)};
    const float32 solidAngle =
        2 * math::Sin(polar) * math::Sin(0.5F * math::kPiF / SKY_HEIGHT) * math::kTauF / SKY_WIDTH;
    const float32 illuminance = (SUN_RADIANCE - SKY_RADIANCE) * solidAngle;
    return light.Kind == resources::SceneLightKind::Directional && light.IsEnabled == true &&
           light.AngularRadiusRadians > 0 && math::Length(light.DirectionWorld + toSun) <= TOLERANCE &&
           math::Abs(light.IntensityRgb.X - illuminance) <= TOLERANCE * illuminance;
}
} // namespace

bool ExerciseInstalledEnvironmentSun() noexcept
{
    char path[] = "/tmp/ludus-sdk-environment-sun-XXXXXX";
    if (::mkdtemp(path) == nullptr)
    {
        return false;
    }
    const ScratchProject scratch(path);
    const std::string project = scratch.Root + "/project";
    const std::string source = scratch.Root + "/source";
    std::error_code ignored;
    if (TryWriteSource(source) == false || std::filesystem::create_directory(project, ignored) == false)
    {
        return false;
    }
    uint8 uuidCount = 0;
    const scene_cook::UuidSource uuids{&WriteNextUuid, &uuidCount};
    scene_cook::AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceEntry = "scene.obj";
    options.EnvironmentFile = "sky.pfm";
    options.ShouldSeparateSun = true;
    scene_cook::AssetError error;
    Array<uint8> created;
    Array<uint8> level;
    Array<uint8> bundle;
    resources::SceneDefinition scene;
    if (scene_cook::CreateLevel("Sun", options, created, error) == false ||
        scene_cook::ImportScene(project, source, {created.GetData(), created.GetSize()}, options, level, error) ==
            false ||
        scene_cook::AssembleLevel(project, {level.GetData(), level.GetSize()}, {}, bundle, error) == false ||
        resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), scene) != resources::Status::Ok)
    {
        return false;
    }
    if (scene.Lights.GetSize() != 1 || IsExpectedSun(scene.Lights[0]) == false ||
        scene.Environment.Pixels.GetSize() != usize{SKY_WIDTH} * SKY_HEIGHT)
    {
        return false;
    }
    for (const math::Vector3 pixel : scene.Environment.Pixels)
    {
        if (pixel.X * scene.Environment.Rgb.X != SKY_RADIANCE)
        {
            return false;
        }
    }
    return true;
}
