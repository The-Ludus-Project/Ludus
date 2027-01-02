#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/parse_number.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/content/content.h>
#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/viewport.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/runtime/resources/scene.h>

#include "capture_trial.h"
#include "regression.hpp"

#include "ray_query.h"
#include "renderer_authored.h"
#include "renderer_authored_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_gpu_preview_image.h"
#include "renderer_gpu_preview_software.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_reduce.h"
#include "renderer_shadow.h"

#include <cstring>
#include <string_view>

namespace
{
// This standalone reference consumer retains several texture views per material.
constexpr ludus::foundation::uint32 REFERENCE_RESOURCES_PER_KIND = 256;
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;
/// Bytes of one RGBA8 readback pixel.
constexpr usize RGBA8_PIXEL_BYTES = 4;
/// LUSAC01 acceptance evidence: an 8-byte magic, then fixed uint64 values and source IDs.
constexpr usize ACCEPTANCE_MAGIC_BYTES = 8;
/// Fixed LUSAC01 values: seven scene counts, six submission counters and the backend.
constexpr usize ACCEPTANCE_FIXED_VALUE_COUNT = 14;
/// Exit step of a bundle with an absorbing medium in a mode without medium transport.
constexpr int MEDIUM_UNSUPPORTED_STEP = 18;
constexpr int TRIAL_FAILURE_STEP = 19;
constexpr int DEVICE_CREATION_STEP = 4;
constexpr int CAPTURE_CREATION_STEP = 9;
constexpr int CAPTURE_COMPLETION_STEP = 10;
constexpr int CAPTURE_PUBLICATION_STEP = 14;
/// Longest wait for a progressive GPU preview or reference capture to converge.
constexpr uint64 CAPTURE_TIMEOUT_SECONDS = 1800;
/// `gpu-preview.bin` layout: width, height and samples, then the scene fingerprint.
constexpr usize GPU_PREVIEW_HEIGHT_OFFSET = 4;
constexpr usize GPU_PREVIEW_SAMPLES_OFFSET = 8;
constexpr usize GPU_PREVIEW_FINGERPRINT_LOW_OFFSET = 16;
constexpr usize GPU_PREVIEW_FINGERPRINT_HIGH_OFFSET = 24;
/// Root, output, extent and samples, optionally followed by mode and a depth/seed pair.
constexpr int ARGUMENT_COUNT = 5;
constexpr int ARGUMENT_COUNT_WITH_MODE = 6;
constexpr int ARGUMENT_COUNT_WITH_SETTINGS = ARGUMENT_COUNT_WITH_MODE + 2;
constexpr int EXTENT_ARGUMENT = 3;
constexpr int SAMPLES_ARGUMENT = 4;
constexpr int MODE_ARGUMENT = 5;
constexpr int DEPTH_ARGUMENT = MODE_ARGUMENT + 1;
constexpr int SEED_ARGUMENT = DEPTH_ARGUMENT + 1;
constexpr uint32 MAX_CAPTURE_DEPTH = 64;
constexpr uint64 DEFAULT_CAPTURE_SEED = 871;
/// Largest square capture extent, in pixels.
constexpr uint32 MAX_CAPTURE_EXTENT = 1024;
/// Most samples per pixel one capture may target.
constexpr uint32 MAX_TARGET_SAMPLES = 4096;
/// Encoded reference HDR: header room plus one RGBA float32 pixel per texel.
constexpr usize HDR_HEADER_BYTES = 256;
constexpr usize HDR_PIXEL_BYTES = 16;
LUDUS_DEFINE_LOG_CATEGORY(LOG_SCENE, "ReferenceScene");

struct SceneEvidence final
{
    // Textures, materials, meshes, objects, vertices, stored and instanced triangles.
    uint64 Counts[7]{};
};
/// World-space boundary of the bundle's absorbing medium (MaterialModel::MediumInterface objects), if any.
struct SceneMedium final
{
    Array<math::Vector3> CornersWorld;
    rr::ReferenceMediumDescription Description;
    bool HasMedium = false;
};
/// The scene's enabled analytic lights and constant environment. Map environments stay black.
struct SceneLighting final
{
    Array<rr::DirectLight> Lights;
    math::Vector3 Environment{};
    bool HasEnvironmentMap = false;
};
bool ReadLighting(const ludus::resources::SceneDefinition& scene, SceneLighting& outLighting) noexcept
{
    for (const ludus::resources::SceneLight& source : scene.Lights)
    {
        const float32 intensity =
            math::Max(source.IntensityRgb.X, math::Max(source.IntensityRgb.Y, source.IntensityRgb.Z));
        if (source.IsEnabled == false || intensity <= 0)
        {
            continue;
        }
        rr::DirectLight light;
        light.SourceId = source.SourceId;
        switch (source.Kind)
        {
            case ludus::resources::SceneLightKind::Point:
                light.Kind = rr::LightKind::Point;
                break;
            case ludus::resources::SceneLightKind::Spot:
                light.Kind = rr::LightKind::Spot;
                break;
            default:
                light.Kind = rr::LightKind::Directional;
                break;
        }
        light.Intensity = intensity;
        light.Color = source.IntensityRgb / intensity;
        light.Position = source.PositionWorld;
        light.Direction = source.DirectionWorld;
        light.Range = source.Range;
        light.InnerCos = source.InnerCos;
        light.OuterCos = source.OuterCos;
        light.AngularRadiusRadians = source.AngularRadiusRadians;
        if (outLighting.Lights.TryAdd(light) == false)
        {
            return false;
        }
    }
    outLighting.HasEnvironmentMap = scene.Environment.Width != 0;
    outLighting.Environment = outLighting.HasEnvironmentMap == true ? math::Vector3{} : scene.Environment.Rgb;
    return true;
}
/// Append an object's triangles in world space, keeping their outward orientation under a mirroring transform.
bool AppendMediumBoundary(const ludus::resources::SceneMesh& mesh,
                          const math::Affine3& meshToWorld,
                          Array<math::Vector3>& inoutCorners) noexcept
{
    constexpr usize TRIANGLE_CORNERS = rr::REFERENCE_MEDIUM_TRIANGLE_CORNERS;
    const math::Vector3 x = meshToWorld.Columns[0];
    const math::Vector3 y = meshToWorld.Columns[1];
    const math::Vector3 z = meshToWorld.Columns[2];
    const bool isMirrored = math::Dot(math::Cross(x, y), z) < 0;
    for (usize first = 0; first + TRIANGLE_CORNERS <= mesh.Indices.GetSize(); first += TRIANGLE_CORNERS)
    {
        const usize second = isMirrored == true ? 2 : 1;
        for (const usize corner : {usize{0}, second, TRIANGLE_CORNERS - second})
        {
            const math::Vector3 positionMesh = mesh.Positions[mesh.Indices[first + corner]];
            if (inoutCorners.TryAdd(math::TransformPoint(meshToWorld, positionMesh)) == false)
            {
                return false;
            }
        }
    }
    return true;
}

template <typename Handle>
Status Wait(rr::Renderer& renderer, const Handle& handle, Status status) noexcept
{
    const auto started = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - started < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.GetStatus(handle);
    }
    return status;
}

bool Load(const uint8* bytes,
          usize count,
          rr::Renderer& renderer,
          rhi::DeviceHandle device,
          rr::MaterialProgram program,
          rr::Snapshot& snapshot,
          rr::ReferenceCaptureDescription& capture,
          SceneEvidence& evidence,
          rr::Snapshot* identitySnapshot,
          SceneMedium& outMedium,
          SceneLighting& outLighting,
          bool shouldMatchWorld) noexcept
{
    ludus::resources::SceneDefinition scene;
    if (ludus::resources::SceneDefinition::Decode(bytes, count, scene) != ludus::resources::Status::Ok ||
        ReadLighting(scene, outLighting) == false)
    {
        return false;
    }
    math::Matrix4 view, projection;
    if (math::TryLookAt(scene.Eye, scene.Target, scene.Up, view) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(scene.VerticalFov, 1, .05F, 100, projection) != math::MathStatus::Success)
    {
        return false;
    }
    capture.WorldToClip = projection * view;
    capture.CameraPosition = scene.Eye;
    capture.ReverseZ = true;
    evidence.Counts[0] = scene.Textures.GetSize();
    evidence.Counts[1] = scene.Materials.GetSize();
    evidence.Counts[2] = scene.Meshes.GetSize();
    evidence.Counts[3] = scene.Objects.GetSize();
    ludus::foundation::StaticArray<rhi::TextureHandle, ludus::content::scene_format::IMPORT_LIMITS.Textures> textures;
    for (usize i = 0; i < scene.Textures.GetSize(); ++i)
    {
        const ludus::resources::SceneTexture& source = scene.Textures[i];
        rhi::TextureDescription description;
        description.Width = source.Width;
        description.Height = source.Height;
        description.Format = source.IsLinear == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba8Srgb;
        description.RetainCpuContent = true;
        if (rhi::CreateTexture(device,
                               description,
                               {{source.Pixels.GetData(), source.Pixels.GetSize()}, usize(source.Width) * 4},
                               textures[i]) != Status::Ready)
        {
            return false;
        }
    }
    ludus::foundation::StaticArray<rr::MaterialVersion, ludus::content::scene_format::IMPORT_LIMITS.Materials>
        materials;
    namespace format = ludus::content::scene_format;
    const auto isMediumInterface = [&scene](uint32 material) noexcept {
        return scene.Materials[material].Scattering.Model == format::MaterialModel::MediumInterface;
    };
    for (usize i = 0; i < scene.Materials.GetSize(); ++i)
    {
        const ludus::resources::SceneMaterial& source = scene.Materials[i];
        if (isMediumInterface(static_cast<uint32>(i)) == true)
        {
            // A medium interface is not a surface: its objects become the capture's medium boundary.
            if (outMedium.HasMedium == true)
            {
                return false; // One bounded medium per capture.
            }
            outMedium.HasMedium = true;
            outMedium.Description.AbsorptionPerWorld = {
                source.Scattering.K[0],
                source.Scattering.K[1],
                source.Scattering.K[2],
            };
            continue;
        }
        rr::LitMaterialDescription description;
        description.Metallic = source.Metallic;
        description.Roughness = source.Roughness;
        description.Scattering = source.Scattering;
        description.Program = source.Program;
        description.IsEmissionTwoSided = source.IsEmissionTwoSided;
        if (source.HasSourceMaterial == true)
        {
            description.Surface.Tint = {source.Reflectance.X, source.Reflectance.Y, source.Reflectance.Z, 1};
        }
        description.Emission = source.Emission;
        if (source.Texture != format::NO_TEXTURE)
        {
            description.Surface.Texture = textures[source.Texture];
        }
        else if (source.HasSourceMaterial == false)
        {
            description.Surface.Tint = {0, 0, 0, 1};
        }
        if (shouldMatchWorld == true || source.Texture != format::NO_TEXTURE)
        {
            description.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
            description.Surface.Sampler.U = description.Surface.Sampler.V =
                source.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        }
        if (shouldMatchWorld == true)
        {
            description.AreAuthoredInputsEnabled = true;
            if (source.SurfaceTexture != format::NO_TEXTURE)
            {
                description.SurfaceMap = textures[source.SurfaceTexture];
                description.NormalScale = source.NormalScale;
            }
            if (source.EmissionTexture != format::NO_TEXTURE)
            {
                description.EmissionMap = textures[source.EmissionTexture];
            }
        }
        rr::LightSelection selection;
        if (Wait(renderer, materials[i], renderer.CreateLitMaterial(program, description, materials[i], selection)) !=
            Status::Ready)
        {
            return false;
        }
    }
    ludus::foundation::StaticArray<rr::Mesh, ludus::content::scene_format::IMPORT_LIMITS.Meshes> meshes;
    for (usize i = 0; i < scene.Meshes.GetSize(); ++i)
    {
        const ludus::resources::SceneMesh& source = scene.Meshes[i];
        evidence.Counts[4] += source.Positions.GetSize();
        evidence.Counts[5] += source.Indices.GetSize() / 3;
        rr::MeshDescription description{source.Positions.GetData(),
                                        source.Positions.GetSize(),
                                        source.Indices.GetData(),
                                        source.Indices.GetSize()};
        description.Normals = source.Normals.GetData();
        description.Texcoords = source.Texcoords.GetData();
        if (shouldMatchWorld == true)
        {
            description.Tangents = source.Tangents.AsView();
        }
        if (Wait(renderer, meshes[i], renderer.CreateMesh(description, meshes[i])) != Status::Ready)
        {
            return false;
        }
    }
    Array<rr::SceneItem> items;
    for (usize i = 0; i < scene.Objects.GetSize(); ++i)
    {
        const ludus::resources::SceneObject& source = scene.Objects[i];
        if (isMediumInterface(source.Material) == true)
        {
            if (AppendMediumBoundary(scene.Meshes[source.Mesh], source.Transform, outMedium.CornersWorld) == false)
            {
                return false;
            }
            continue;
        }
        if (items.TryAdd({}) == false)
        {
            return false;
        }
        rr::SceneItem& item = items[items.GetSize() - 1];
        item.Geometry = meshes[source.Mesh];
        item.Surface = materials[source.Material];
        item.Transform = source.Transform;
        item.SourceId = shouldMatchWorld == true ? source.SourceId : i + 1;
        evidence.Counts[6] += scene.Meshes[source.Mesh].Indices.GetSize() / 3;
    }
    if (outMedium.HasMedium == true)
    {
        // The corner array is complete; point the description at its final storage.
        outMedium.Description.BoundaryCornersWorld = {outMedium.CornersWorld.GetData(),
                                                      outMedium.CornersWorld.GetSize()};
        capture.MediumOrNull = &outMedium.Description;
    }
    if (renderer.CreateSnapshot(items.GetData(), items.GetSize(), snapshot) != Status::Ready)
    {
        return false;
    }
    if (identitySnapshot != nullptr)
    {
        for (usize i = 0; i < items.GetSize(); ++i)
        {
            auto& item = items[i];
            const auto id = static_cast<uint32>(item.SourceId);
            item.Surface = {};
            item.Material.Color =
            {
                .X = float32(id) / 255,
                .Y = float32((id * 73) % 255 + 1) / 255,
                .Z = float32((id * 151) % 255 + 1) / 255,
                .W = 1,
            };
        }
        if (renderer.CreateSnapshot(items.GetData(), items.GetSize(), *identitySnapshot) != Status::Ready)
        {
            return false;
        }
    }
    for (usize i = 0; i < scene.Meshes.GetSize(); ++i)
    {
        (void)renderer.Release(meshes[i]);
    }
    for (usize i = 0; i < scene.Materials.GetSize(); ++i)
    {
        if (isMediumInterface(static_cast<uint32>(i)) == false)
        {
            (void)renderer.Release(materials[i]);
        }
    }
    for (usize i = 0; i < scene.Textures.GetSize(); ++i)
    {
        if (rhi::Destroy(device, textures[i]) != Status::Ready)
        {
            return false;
        }
    }
    return true;
}

// Public-API acceptance: compare batching/culling with every authored object in
// source order. Raster/reference transport are different models; their images
// are deliberately not compared to one another.
bool RasterEvidence(rr::Renderer& renderer,
                    rhi::DeviceHandle device,
                    rhi::SurfaceHandle surface,
                    rr::Snapshot snapshot,
                    const rr::ReferenceCaptureDescription& capture,
                    const SceneEvidence& evidence,
                    filesystem::WriteDirectory& directory,
                    bool identity = false) noexcept
{
    rr::PreparedView views[2];
    rr::ViewReport reports[2];
    rhi::TextureHandle targets[2];
    for (usize i = 0; i < 2; ++i)
    {
        rr::ViewDescription description;
        description.WorldToClip = capture.WorldToClip;
        description.CameraPosition = capture.CameraPosition;
        description.Depth = rr::DepthConvention::ReverseZ;
        description.Reference = i == 0;
        if (Wait(renderer, views[i], renderer.PrepareView(snapshot, description, views[i], reports[i])) !=
            Status::Ready)
        {
            return false;
        }
        rhi::TextureDescription target{capture.Width, capture.Height, rhi::RasterFormat::Rgba8Unorm};
        target.Attachment = true;
        if (rhi::CreateTexture(device, target, {}, targets[i]) != Status::Ready)
        {
            return false;
        }
    }
    if (reports[0].Submitted != evidence.Counts[3] || reports[0].Visible != evidence.Counts[3] ||
        reports[0].Reported != evidence.Counts[3] || reports[0].Draws != evidence.Counts[3] ||
        reports[1].Submitted != evidence.Counts[3] || reports[1].Visible + reports[1].Culled != evidence.Counts[3] ||
        reports[1].Reported != reports[1].Visible || rhi::BeginFrame(device, surface) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    bool drawn = true;
    for (usize i = 0; i < 2; ++i)
    {
        rhi::RasterPassDescription pass;
        pass.Color = targets[i];
        drawn = renderer.DrawView(views[i], pass) == Status::Ready && drawn;
    }
    rhi::SubmissionToken completion;
    if (rhi::EndFrame(device, completion) != Status::Ready || drawn == false)
    {
        return false;
    }
    const auto frameStarted = time::NowTicks();
    auto frameStatus = rhi::GetStatus(device, completion);
    while (frameStatus == Status::Pending && time::NowTicks() - frameStarted < 30 * time::NANOSECONDS_PER_SECOND)
    {
        frameStatus = rhi::GetStatus(device, completion);
    }
    if (frameStatus != Status::Ready)
    {
        return false;
    }
    for (usize i = 0; i < 2; ++i)
    {
        const std::string_view name = identity ? (i == 0 ? "identity-reference.rgba" : "identity-optimized.rgba")
                                               : (i == 0 ? "raster-reference.rgba" : "raster-optimized.rgba");
        rhi::ReadbackTicket readback;
        auto status = rhi::RequestTextureReadback(device,
                                                  targets[i],
                                                  {0, 0, 0, capture.Width, capture.Height},
                                                  usize(capture.Width) * 4,
                                                  readback);
        const auto started = time::NowTicks();
        while (status == Status::Pending && time::NowTicks() - started < 30 * time::NANOSECONDS_PER_SECOND)
        {
            status = rhi::GetStatus(device, readback);
        }
        Array<uint8> pixels;
        if (status != Status::Ready ||
            pixels.TryResize(usize(capture.Width) * capture.Height * RGBA8_PIXEL_BYTES) == false ||
            rhi::CopyReadback(device, readback, pixels.GetData(), pixels.GetSize()) != Status::Ready ||
            directory.Publish(name, {pixels.GetData(), pixels.GetSize()}).Outcome.Succeeded() == false ||
            rhi::Release(device, readback) != Status::Ready || renderer.Release(views[i]) != Status::Ready ||
            rhi::Destroy(device, targets[i]) != Status::Ready)
        {
            return false;
        }
    }
    // LUSAC01: seven scene counts, reference submitted/draws, optimized
    // submitted/visible/culled/draws, selected backend; then uint64 source IDs.
    Array<uint8> bytes;
    rhi::DeviceInfo deviceInfo;
    rhi::MeasurementAdapter adapter;
    if (rhi::GetDeviceInfo(device, deviceInfo) != rhi::DeviceStatus::Ready ||
        rhi::GetMeasurementAdapter(device, adapter) != Status::Ready ||
        bytes.TryResize(ACCEPTANCE_MAGIC_BYTES + ACCEPTANCE_FIXED_VALUE_COUNT * sizeof(uint64) +
                        usize(reports[0].Reported + reports[1].Reported) * sizeof(uint64)) == false)
    {
        return false;
    }
    usize nameSize = 0;
    while (nameSize < 255 && adapter.Name[nameSize] != '\0')
    {
        ++nameSize;
    }
    if (directory.Publish("adapter-name.txt", {reinterpret_cast<const uint8*>(adapter.Name), nameSize})
            .Outcome.Succeeded() == false)
    {
        return false;
    }
    std::memcpy(bytes.GetData(), "LUSAC01\0", ACCEPTANCE_MAGIC_BYTES);
    usize offset = ACCEPTANCE_MAGIC_BYTES;
    const auto append = [&bytes, &offset](uint64 value) noexcept {
        if (core::TryWriteLittleEndian<uint64>(value, {bytes.GetData() + offset, sizeof(uint64)}) == false)
        {
            return false;
        }
        offset += sizeof(uint64);
        return true;
    };
    for (const auto count : evidence.Counts)
    {
        if (append(count) == false)
        {
            return false;
        }
    }
    if (append(reports[0].Submitted) == false || append(reports[0].Draws) == false ||
        append(reports[1].Submitted) == false || append(reports[1].Visible) == false ||
        append(reports[1].Culled) == false || append(reports[1].Draws) == false)
    {
        return false;
    }
    if (append(static_cast<uint64>(deviceInfo.Startup.SelectedBackend)) == false)
    {
        return false;
    }
    for (const auto& report : reports)
    {
        for (usize i = 0; i < report.Reported; ++i)
        {
            if (append(report.SourceIds[i]) == false)
            {
                return false;
            }
        }
    }
    return directory
        .Publish(identity ? "identity-acceptance.bin" : "scene-acceptance.bin", {bytes.GetData(), bytes.GetSize()})
        .Outcome.Succeeded();
}

bool ViewportEvidence(rr::Renderer& renderer,
                      rhi::DeviceHandle device,
                      rhi::SurfaceHandle surface,
                      rr::Snapshot snapshot,
                      const rr::ReferenceCaptureDescription& camera,
                      filesystem::WriteDirectory& directory) noexcept
{
    rr::RasterViewport viewport;
    Status status = viewport.Initialize(renderer, device, camera.Width, camera.Height);
    const uint64 deadline = time::NowTicks() + 30 * time::NANOSECONDS_PER_SECOND;
    while (status == Status::Pending && time::NowTicks() < deadline)
    {
        status = viewport.Poll();
    }
    if (status != Status::Ready)
    {
        return false;
    }
    rr::ViewDescription view;
    view.WorldToClip = camera.WorldToClip;
    view.CameraPosition = camera.CameraPosition;
    view.Depth = camera.ReverseZ ? rr::DepthConvention::ReverseZ : rr::DepthConvention::Conventional;
    rr::ViewReport report;
    if (viewport.Update(snapshot, view, report) != Status::Ready)
    {
        return false;
    }
    // Repeated interactive frames have no tracing setup, sample target or history.
    for (uint32 frame = 0; frame < 2; ++frame)
    {
        rhi::SubmissionToken producer;
        if (viewport.Render(surface, producer) != Status::Ready)
        {
            return false;
        }
        status = rhi::GetStatus(device, producer);
        while (status == Status::Pending && time::NowTicks() < deadline)
        {
            status = rhi::GetStatus(device, producer);
        }
        if (status != Status::Ready)
        {
            return false;
        }
    }
    rr::ViewportFrame frame;
    rr::ViewportImage image;
    if (viewport.Acquire(frame, image) != Status::Ready)
    {
        return false;
    }
    // Offline evidence only; a Qt consumer imports this texture directly.
    rhi::ReadbackTicket ticket;
    status = rhi::RequestTextureReadback(device,
                                         image.Texture,
                                         {0, 0, 0, image.Width, image.Height},
                                         usize(image.Width) * 4,
                                         ticket);
    while (status == Status::Pending && time::NowTicks() < deadline)
    {
        status = rhi::GetStatus(device, ticket);
    }
    Array<uint8> bytes;
    if (status != Status::Ready || bytes.TryResize(usize(image.Width) * image.Height * RGBA8_PIXEL_BYTES) == false ||
        rhi::CopyReadback(device, ticket, bytes.GetData(), bytes.GetSize()) != Status::Ready ||
        directory.Publish("viewport.rgba", {bytes.GetData(), bytes.GetSize()}).Outcome.Succeeded() == false)
    {
        return false;
    }
    return rhi::Release(device, ticket) == Status::Ready && viewport.Release(frame) == Status::Ready;
}

bool GpuEvidence(rr::Renderer& renderer,
                 rhi::DeviceHandle device,
                 rhi::SurfaceHandle surface,
                 rr::Snapshot& snapshot,
                 const rr::ReferenceCaptureDescription& description,
                 filesystem::WriteDirectory& directory) noexcept
{
    rr::GpuPreview preview;
    Status status = renderer.BeginGpuPreview(snapshot, description, preview);
    if ((status != Status::Ready && status != Status::Pending) || renderer.Release(snapshot) != Status::Ready)
    {
        return false;
    }
    rr::GpuPreviewInfo info;
    const uint64 started = time::NowTicks();
    while (info.Complete == false &&
           time::NowTicks() - started < CAPTURE_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.GetGpuPreviewInfo(preview, info);
        if (status == Status::Pending)
        {
            continue;
        }
        if (status != Status::Ready)
        {
            return false;
        }
        if (info.Complete == false)
        {
            rhi::SubmissionToken producer;
            if (renderer.AdvanceGpuPreview(preview, surface, producer) != Status::Ready)
            {
                return false;
            }
        }
    }
    if (info.Complete == false)
    {
        return false;
    }
    rr::GpuPreviewFrame frame;
    rr::GpuPreviewImage image;
    if (renderer.AcquireGpuPreviewFrame(preview, frame, image) != Status::Ready)
    {
        return false;
    }
    // Offline SDK acceptance exports evidence. Interactive presentation retains
    // this exact texture and producer dependency; it never performs this readback.
    rhi::ReadbackTicket ticket;
    status = rhi::RequestTextureReadback(device,
                                         image.Texture,
                                         {0, 0, 0, image.Width, image.Height},
                                         usize(image.Width) * 4,
                                         ticket);
    const uint64 readStarted = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - readStarted < 30 * time::NANOSECONDS_PER_SECOND)
    {
        status = rhi::GetStatus(device, ticket);
    }
    Array<uint8> bytes;
    if (status != Status::Ready || bytes.TryResize(usize(image.Width) * image.Height * RGBA8_PIXEL_BYTES) == false ||
        rhi::CopyReadback(device, ticket, bytes.GetData(), bytes.GetSize()) != Status::Ready ||
        directory.Publish("gpu-preview.rgba", {bytes.GetData(), bytes.GetSize()}).Outcome.Succeeded() == false)
    {
        return false;
    }
    uint8 metadata[32]{};
    if (core::TryWriteLittleEndian<uint32>(image.Width, {metadata, sizeof(uint32)}) == false ||
        core::TryWriteLittleEndian<uint32>(image.Height, {metadata + GPU_PREVIEW_HEIGHT_OFFSET, sizeof(uint32)}) ==
            false ||
        core::TryWriteLittleEndian<uint32>(image.Samples, {metadata + GPU_PREVIEW_SAMPLES_OFFSET, sizeof(uint32)}) ==
            false ||
        core::TryWriteLittleEndian<uint64>(info.SceneFingerprintLow,
                                           {metadata + GPU_PREVIEW_FINGERPRINT_LOW_OFFSET, sizeof(uint64)}) == false ||
        core::TryWriteLittleEndian<uint64>(info.SceneFingerprintHigh,
                                           {metadata + GPU_PREVIEW_FINGERPRINT_HIGH_OFFSET, sizeof(uint64)}) == false ||
        directory.Publish("gpu-preview.bin", {metadata, sizeof(metadata)}).Outcome.Succeeded() == false)
    {
        return false;
    }
    return rhi::Release(device, ticket) == Status::Ready && renderer.Release(preview) == Status::Ready &&
           renderer.Release(frame) == Status::Ready;
}

bool ParseCaptureNumber(const char* text, uint64& outValue) noexcept
{
    constexpr usize MAX_NUMBER_BYTES = 1024;
    usize size = 0;
    while (size <= MAX_NUMBER_BYTES && text[size] != '\0')
    {
        ++size;
    }
    return size <= MAX_NUMBER_BYTES && ParseUint64(text, size, outValue) == NumberParseStatus::Success;
}

bool ParsePositiveCount(const char* text, uint32 maximum, uint32& outCount) noexcept
{
    uint64 value = 0;
    if (ParseCaptureNumber(text, value) == false || value == 0 || value > maximum)
    {
        return false;
    }
    return core::TryIntegerCast(value, outCount);
}
} // namespace

int Run(int argc, char** argv) noexcept
{
    const bool hasSettings = argc == ARGUMENT_COUNT_WITH_SETTINGS;
    if (argc != ARGUMENT_COUNT && argc != ARGUMENT_COUNT_WITH_MODE && hasSettings == false)
    {
        return 1; // root-directory, output-directory, square extent, samples
    }
    constexpr std::string_view REPORT_PREFIX = "report-";
    const std::string_view requestedMode = argc == ARGUMENT_COUNT ? "cpu" : argv[MODE_ARGUMENT];
    const bool shouldRecord = requestedMode.starts_with(REPORT_PREFIX);
    const std::string_view mode = shouldRecord == true ? requestedMode.substr(REPORT_PREFIX.size()) : requestedMode;
    const bool isViewportMode = mode == "viewport";
    const bool isGpuMode = mode == "gpu";
    const bool isNativeMode = mode == "native";
    const bool isTrial = mode == "cpu-trial" || mode == "gpu-compute-trial";
    const bool isGpuComputeMode = mode == "gpu-compute" || mode == "gpu-compute-trial";
    const bool isAcceptanceMode = isNativeMode == true || mode == "acceptance";
    if (shouldRecord == true && (isGpuMode == true || isViewportMode == true || isTrial == true))
    {
        return 1;
    }
    if (mode != "cpu" && isGpuComputeMode == false && isTrial == false &&
        (hasSettings == true || (isAcceptanceMode == false && isGpuMode == false && isViewportMode == false)))
    {
        return 1;
    }
    rr::ReferenceCaptureDescription description;
    description.Seed = DEFAULT_CAPTURE_SEED;
    if (ParsePositiveCount(argv[EXTENT_ARGUMENT], MAX_CAPTURE_EXTENT, description.Width) == false ||
        ParsePositiveCount(argv[SAMPLES_ARGUMENT], MAX_TARGET_SAMPLES, description.TargetSamples) == false ||
        (hasSettings == true &&
         (ParsePositiveCount(argv[DEPTH_ARGUMENT], MAX_CAPTURE_DEPTH, description.MaxDepth) == false ||
          ParseCaptureNumber(argv[SEED_ARGUMENT], description.Seed) == false)))
    {
        return 2;
    }
    description.Height = description.Width;
    ludus::content::Bytes bundle;
    if (ludus::content::ReadFile(argv[1], "scene.luscn", usize{64} * 1024 * 1024, bundle) != ludus::content::Status::Ok)
    {
        return 3;
    }
    rhi::DeviceDescription request;
    request.Storage.ResourcesPerKind = REFERENCE_RESOURCES_PER_KIND;
    request.Required.PortableRaster = true;
    request.Required.RayQueries = isNativeMode;
    request.EnableGpuTiming = isTrial == true && isGpuComputeMode == true;
    request.Required.Compute = isGpuMode || isGpuComputeMode;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, request, device, surface) != rhi::DeviceStatus::Ready)
    {
        if (isGpuComputeMode == true)
        {
            LUDUS_LOG_ERROR(LOG_SCENE,
                            "Could not open a compute device. Select an adapter with compute storage or choose cpu.");
        }
        return DEVICE_CREATION_STEP;
    }
    struct Shutdown final
    {
        ~Shutdown() noexcept
        {
            rhi::Shutdown();
        }
    } shutdown;
    rr::Renderer renderer;
    rr::Limits limits;
    limits.Meshes = ludus::content::scene_format::IMPORT_LIMITS.Meshes;
    limits.Materials = ludus::content::scene_format::IMPORT_LIMITS.Materials;
    limits.Objects = ludus::content::scene_format::IMPORT_LIMITS.Objects;
    if (renderer.Initialize(device,
                            ludus::shaders::renderer_flat::Vertex(),
                            ludus::shaders::renderer_flat::Fragment(),
                            limits) != Status::Ready ||
        renderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                 ludus::shaders::renderer_composite::Fragment()) != Status::Ready ||
        renderer.InitializeLighting(ludus::shaders::renderer_output::Vertex(),
                                    ludus::shaders::renderer_output::Fragment(),
                                    ludus::shaders::renderer_shadow::Fragment()) != Status::Ready)
    {
        return 5;
    }
    const rr::ReferenceRenderingOptions options{isNativeMode       ? rr::ReferenceTraversal::NativeQueries
                                                : isGpuComputeMode ? rr::ReferenceTraversal::GpuCompute
                                                                   : rr::ReferenceTraversal::CpuOracle,
                                                usize{128} * 1024 * 1024,
                                                usize{128} * 1024 * 1024,
                                                512,
                                                usize{128} * 1024 * 1024};
    const Status enabled =
        isViewportMode     ? Status::Ready
        : isGpuMode        ? renderer.EnableGpuPreview(ludus::shaders::renderer_gpu_preview_software::Compute(),
                                                       ludus::shaders::renderer_gpu_preview_image::Vertex(),
                                                       ludus::shaders::renderer_gpu_preview_image::Fragment(),
                                                       {usize{128} * 1024 * 1024, usize{128} * 1024 * 1024, 1})
        : isGpuComputeMode ? renderer.EnableReferenceRendering(ludus::shaders::renderer_reference::Compute(),
                                                               ludus::shaders::renderer_reference_reduce::Compute(),
                                                               options)
                           : renderer.EnableReferenceRendering(ludus::shaders::ray_query::Query(), options);
    if (enabled != Status::Ready)
    {
        return 6;
    }
    rr::MaterialProgram program;
    const Status prewarm = isTrial == true
                               ? renderer.PrewarmLitProgram(ludus::shaders::renderer_authored::Vertex(),
                                                            ludus::shaders::renderer_authored::Fragment(),
                                                            ludus::shaders::renderer_authored_shadow::Fragment(),
                                                            program)
                               : renderer.PrewarmLitProgram(ludus::shaders::renderer_lit::Vertex(),
                                                            ludus::shaders::renderer_lit::Fragment(),
                                                            ludus::shaders::renderer_lit_shadow::Fragment(),
                                                            program);
    if (Wait(renderer, program, prewarm) != Status::Ready)
    {
        return 7;
    }
    rr::Snapshot snapshot;
    rr::Snapshot identitySnapshot;
    SceneEvidence evidence;
    SceneMedium medium;
    SceneLighting lighting;
    if (Load(bundle.Data().data(),
             bundle.Data().size(),
             renderer,
             device,
             program,
             snapshot,
             description,
             evidence,
             isAcceptanceMode ? &identitySnapshot : nullptr,
             medium,
             lighting,
             isTrial) == false)
    {
        return 8;
    }
    // The trial, acceptance and preview modes compare frozen emissive scenes, so only plain captures add this light.
    if (isTrial == false && isAcceptanceMode == false && isViewportMode == false && isGpuMode == false)
    {
        description.Lights = lighting.Lights.GetData();
        description.LightCount = lighting.Lights.GetSize();
        description.Environment = lighting.Environment;
        if (lighting.HasEnvironmentMap == true)
        {
            LUDUS_LOG_WARN(LOG_SCENE, "This sample captures the scene's environment map as black.");
        }
    }
    // Only CpuOracle and GpuCompute transport a medium; the other modes would drop it, so stop explicitly.
    if (description.MediumOrNull != nullptr && (isAcceptanceMode || isViewportMode || isGpuMode))
    {
        return MEDIUM_UNSUPPORTED_STEP;
    }
    filesystem::WriteDirectory directory;
    if (directory.Open(argv[2]).Succeeded() == false)
    {
        return CAPTURE_PUBLICATION_STEP;
    }
    if (isAcceptanceMode &&
        RasterEvidence(renderer, device, surface, snapshot, description, evidence, directory) == false)
    {
        return 15;
    }
    if (isAcceptanceMode &&
        (RasterEvidence(renderer, device, surface, identitySnapshot, description, evidence, directory, true) == false ||
         renderer.Release(identitySnapshot) != Status::Ready))
    {
        return 15;
    }
    if (isViewportMode)
    {
        return ViewportEvidence(renderer, device, surface, snapshot, description, directory) ? 0 : 17;
    }
    if (isGpuMode)
    {
        return GpuEvidence(renderer, device, surface, snapshot, description, directory) ? 0 : 16;
    }
    rr::ReferenceCapture capture;
    if (isTrial == true)
    {
        if (ludus::trial::RunCaptureTrial(renderer,
                                          device,
                                          surface,
                                          snapshot,
                                          description,
                                          options.Traversal,
                                          capture) == false)
        {
            LUDUS_LOG_ERROR(
                LOG_SCENE,
                "Capture trial failed. Use at least two samples and a smaller extent, then check device support.");
            return TRIAL_FAILURE_STEP;
        }
    }
    else
    {
        const Status created = renderer.BeginReferenceCapture(snapshot, description, capture);
        if (created == Status::CapacityExceeded)
        {
            LUDUS_LOG_ERROR(LOG_SCENE,
                            "Capture at {} x {} exceeds the reference budget. Reduce the extent or simplify the scene.",
                            description.Width,
                            description.Height);
        }
        if (created != Status::Ready && created != Status::Pending)
        {
            return CAPTURE_CREATION_STEP;
        }
    }
    if (shouldRecord == true && regression::RecordPrefixes(renderer,
                                                           snapshot,
                                                           capture,
                                                           description,
                                                           device,
                                                           surface,
                                                           CAPTURE_TIMEOUT_SECONDS,
                                                           directory) == false)
    {
        constexpr int RECORD_FAILED_STEP = 20;
        return RECORD_FAILED_STEP;
    }
    if (renderer.Release(snapshot) != Status::Ready)
    {
        return CAPTURE_CREATION_STEP;
    }
    const uint64 started = time::NowTicks();
    Status status = (isTrial == true || shouldRecord == true) ? Status::Ready : Status::Pending;
    while (status == Status::Pending &&
           time::NowTicks() - started < CAPTURE_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.AdvanceReferenceCapture(capture, surface);
    }
    if (status != Status::Ready)
    {
        return CAPTURE_COMPLETION_STEP;
    }
    rr::ReferenceCaptureInfo info;
    if (renderer.GetReferenceCaptureInfo(capture, info) != Status::Ready || info.Complete == false ||
        info.InvalidContributions != 0 || info.MinimumSamples != description.TargetSamples ||
        info.MaximumSamples != description.TargetSamples ||
        info.CommittedSamples != uint64(description.Width) * description.Height * description.TargetSamples)
    {
        return 11;
    }
    if (info.GlassBlockedLightSamples != 0)
    {
        LUDUS_LOG_WARN(LOG_SCENE,
                       "Light is missing behind solid glass: a light was blocked on {} of {} samples. For flat window "
                       "glass, use a thin dielectric material (pbrt thindielectric), which lets this light through.",
                       info.GlassBlockedLightSamples,
                       info.CommittedSamples);
    }
    Array<uint8> bytes;
    if (bytes.TryResize(HDR_HEADER_BYTES + usize(description.Width) * description.Height * HDR_PIXEL_BYTES) == false)
    {
        return 12;
    }
    usize written = 0;
    if (renderer.EncodeReferenceHdr(capture, bytes.GetData(), bytes.GetSize(), written) != Status::Ready)
    {
        return 13;
    }
    if (renderer.Release(capture) != Status::Ready ||
        directory.Publish("capture.luhdr", {bytes.GetData(), written}).Outcome.Succeeded() == false)
    {
        return CAPTURE_PUBLICATION_STEP;
    }
    return 0;
}

int main(int argc, char** argv)
{
    using namespace ludus::foundation::logging;
    LogConfig config;
    config.EnableFile = false;
    config.EnableDebugger = false;
    LogSystem::Initialize(config);
    const int result = Run(argc, argv);
    if (result != 0)
    {
        LUDUS_LOG_ERROR(LOG_SCENE,
                        "Scene capture failed at step {}. Usage: reference_scene <cooked-directory> <output-directory> "
                        "<extent:1..1024> <samples:1..4096> [acceptance|native|gpu|viewport|"
                        "(cpu|gpu-compute|cpu-trial|gpu-compute-trial) [<depth:1..64> <uint64-seed>]]. See the "
                        "reference-scene guide for report- modes and "
                        "step meanings.",
                        result);
    }
    else
    {
        LUDUS_LOG_INFO(LOG_SCENE, "Complete explicit-traversal capture written to capture.luhdr.");
    }
    LogSystem::Shutdown();
    return result;
}
