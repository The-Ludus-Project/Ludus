// Replay the same Editor-prepared snapshot through source and relocated SDK builds of Play.
#include "../fog_partition.h"
#include "player_device.h"
#include "player_file.h"
#include "player_renderer.h"

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <cmath>
#include <cstdio>
#include <new>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace player = ludus::first_person;
constexpr uint32 WIDTH = 640;
constexpr uint32 HEIGHT = 360;
constexpr uint32 CHANNEL_BITS = 8;
constexpr uint32 MASK = 255;

uint32 GetGreen(uint32 rgb) noexcept
{
    return (rgb >> CHANNEL_BITS) & MASK;
}

bool CheckWindow(const char* snapshotPath, const char* linearPath) noexcept
{
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (snapshotPath == nullptr || linearPath == nullptr ||
        rhi::CreateDevice({},
                          { .Width = WIDTH, .Height = HEIGHT },
                          player::MakePlayerDeviceDescription(),
                          device,
                          surface) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    Array<uint8> bytes;
    player::PlayableSnapshot snapshot;
    player::PlayerScene scene;
    if (player::ReadPlayerFile(snapshotPath, player::MAX_PLAYABLE_SNAPSHOT_BYTES, bytes) == false ||
        player::DecodePlayableSnapshot(bytes.AsView(), snapshot) == false || scene.Build(snapshot) == false ||
        snapshot.Atmosphere.Fog.LightRangeMetres == 0 || snapshot.Atmosphere.Fog.SecondBlocker.HalfSizeWorld.X == 0)
    {
        std::puts("Check the saved fog World, its point light and both blockers.");
        return false;
    }
    Array<uint8> graphBytes;
    core::UniquePtr<renderer::RenderGraphPackage> package;
    package.Reset(new (std::nothrow) renderer::RenderGraphPackage);
    player::PlayerRenderer display;
    player::PlayerRenderer linear;
    if (package.Get() == nullptr ||
        player::ReadPlayerFile(linearPath, ludus::content::render_graph_format::MAX_PACKAGE_BYTES, graphBytes) ==
            false ||
        package->Decode(graphBytes.AsView()) != renderer::RenderGraphPackageStatus::Ready ||
        linear.UseCookedGraph(Move(package)) == false || display.Open(device) == false || linear.Open(device) == false)
    {
        std::puts("Check the staged linear graph against the Play interface.");
        return false;
    }
    using Status = rhi::RasterStatus;
    using Pixel = uint32;
    const auto draw = [&](uint64 revision,
                          float32 eyeZ,
                          uint32 width,
                          uint32 height,
                          bool hasFog,
                          Pixel& outPixel,
                          float32 extinction = 0,
                          float32 stride = 0,
                          const ludus::testing::FogProbe* probeOrNull = nullptr) noexcept {
        outPixel = {};
        renderer::ViewDescription view;
        view.Atmosphere = snapshot.Atmosphere;
        if (stride > 0)
        {
            ludus::testing::SetFogPartition(view.Atmosphere, extinction, stride);
        }
        if (probeOrNull != nullptr)
        {
            probeOrNull->Apply(view.Atmosphere);
        }
        if (hasFog == false)
        {
            view.Atmosphere.Fog = {};
        }
        constexpr float32 EYE_HEIGHT = 2;
        constexpr float32 NEAR_METRES = 0.1F;
        constexpr float32 FAR_METRES = 1000;
        constexpr float32 FIELD_OF_VIEW_RADIANS = 1;
        view.CameraPosition = {0, EYE_HEIGHT, eyeZ};
        view.OrthographicCamera = false;
        view.CameraForward = {0, 0, -1};
        if (probeOrNull != nullptr)
        {
            const float32 sine = probeOrNull->Sine;
            view.CameraForward = {0, sine, -std::sqrt(1 - sine * sine)};
            view.CameraPosition.X = probeOrNull->EyeX;
        }
        view.Depth = renderer::DepthConvention::ReverseZ;
        view.InfiniteFar = false;
        math::Matrix4 worldToView;
        math::Matrix4 viewToClip;
        if (math::TryLookAt(view.CameraPosition, view.CameraPosition + view.CameraForward, {0, 1, 0}, worldToView) !=
                math::MathStatus::Success ||
            math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                         static_cast<float32>(width) / static_cast<float32>(height),
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) != math::MathStatus::Success)
        {
            return false;
        }
        if (probeOrNull != nullptr)
        {
            viewToClip.Columns[2].X = -1.0F / static_cast<float32>(width);
            viewToClip.Columns[2].Y = 1.0F / static_cast<float32>(height);
        }
        view.WorldToClip = viewToClip * worldToView;
        player::PlayerRenderer& active = probeOrNull == nullptr ? display : linear;
        if (rhi::SetFrameTarget(device, surface, { .Width = width, .Height = height }) != rhi::DeviceStatus::Ready ||
            active.Resize(width, height) == false || active.Update(scene, view, revision) != Status::Ready ||
            active.GetReport().UnrenderedWorldFeatures != 0 || active.Present(surface) != Status::Ready ||
            active.ReadFixturePixel(width / 2, height / 2, outPixel) == false)
        {
            std::printf("Fog replay failed at revision %u.\n", static_cast<unsigned>(revision));
            return false;
        }
        std::printf("Fog revision %u, RGB %u %u %u.\n",
                    static_cast<unsigned>(revision),
                    outPixel >> (2 * CHANNEL_BITS),
                    GetGreen(outPixel),
                    outPixel & MASK);
        return true;
    };
    Pixel window;
    Pixel exterior;
    Pixel returned;
    Pixel clear;
    constexpr float32 EXTERIOR_Z = -5;
    constexpr uint64 RETURN_REVISION = 3;
    constexpr uint64 CLEAR_REVISION = 4;
    const bool hasReplayed = draw(1, 0, WIDTH, HEIGHT, true, window) == true &&
                             draw(2, EXTERIOR_Z, WIDTH / 2, HEIGHT / 2, true, exterior) == true &&
                             draw(RETURN_REVISION, 0, WIDTH, HEIGHT, true, returned) == true &&
                             draw(CLEAR_REVISION, 0, WIDTH, HEIGHT, false, clear) == true && window == returned &&
                             window != clear && window != exterior;
    if (hasReplayed == false)
    {
        return false;
    }
    constexpr float32 CHORD = 7;
    constexpr float32 THIN = 0.00001F;
    constexpr float32 ORDINARY = 0.15F;
    uint64 revision = CLEAR_REVISION;
    for (const float32 extinction : {0.0F, THIN, ORDINARY, 2.0F})
    {
        Pixel first = 0;
        for (const float32 stride : {CHORD, 1.0F, 2.0F})
        {
            Pixel pixel;
            if (draw(++revision, 0, WIDTH, HEIGHT, true, pixel, extinction, stride) == false)
            {
                return false;
            }
            if (stride == CHORD)
            {
                first = pixel;
            }
            if (GetGreen(first) > GetGreen(pixel) + 1 || GetGreen(pixel) > GetGreen(first) + 1)
            {
                return false;
            }
        }
    }
    return ludus::testing::CheckFogProbes([&](const ludus::testing::FogProbe& probe) {
        Pixel background;
        Pixel fogged;
        const float32 z = static_cast<float32>(probe.EyeZ);
        if (draw(++revision, z, WIDTH, HEIGHT, false, background, 0, 0, &probe) == false ||
            draw(++revision, z, WIDTH, HEIGHT, true, fogged, 0, 0, &probe) == false)
        {
            return false;
        }
        if (probe.IsHorizon == true)
        {
            return fogged != background;
        }
        const float32 chord = probe.IsClipped == true ? 2.0F : 4.0F;
        const float32 depth = probe.EyeX < probe.EdgeX ? 0 : probe.Extinction * chord;
        const float32 expected = static_cast<float32>(GetGreen(background)) * std::exp(-depth);
        return GetGreen(background) > 0 && GetGreen(background) < MASK &&
               std::abs(static_cast<float32>(GetGreen(fogged)) - expected) <= 2;
    });
}

} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int EXPECTED_ARGUMENTS = 3;
    const bool hasPassed = argumentCount == EXPECTED_ARGUMENTS && CheckWindow(arguments[1], arguments[2]) == true;
    ludus::graphics::rhi::Shutdown();
    return hasPassed == true ? 0 : 1;
}
