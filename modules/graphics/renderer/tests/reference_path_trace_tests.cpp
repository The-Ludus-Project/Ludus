#include "internal/lifecycle.h"
#include "internal/resources.h"
#include "reference_raster.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/reference_path_trace.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/render.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string_view>

using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::scene_format;

namespace ludus::graphics::rhi::backend
{
extern uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend

namespace
{
constexpr uint32 SPIRV_VERSION_1_3 = 0x00010300U;
constexpr uint64 SOURCE_RECEIVER = 10;
constexpr uint64 SOURCE_BLOCKER = 20;
constexpr uint64 SOURCE_EMITTER_A = 30;
constexpr uint64 SOURCE_EMITTER_B = 31;
constexpr uint64 SOURCE_REFLECTOR = 40;
constexpr uint64 SOURCE_LIGHT_A = 50;
constexpr uint64 SOURCE_PANE = 60;
constexpr uint64 SOURCE_SOLID_GLASS = 61;
constexpr uint64 SOURCE_SECOND_PANE = 62;
constexpr usize MAX_CAPTURE_STEPS = 10000;
constexpr usize MAX_TRACE_CAPACITY = 64;
constexpr float32 ANALYTIC_TOLERANCE = 1e-4F;
// Planes of the shadow-through-glass control. The orthographic camera at z = 0 sees only the receiver.
constexpr float32 GLASS_RECEIVER_Z_WORLD = 0.5F;
constexpr float32 GLASS_FIRST_Z_WORLD = -0.4F;
constexpr float32 GLASS_SECOND_Z_WORLD = -0.8F;
constexpr float32 GLASS_LIGHT_Z_WORLD = -1.2F;
constexpr float32 GLASS_INDEX = 1.5F;
constexpr usize MAX_GLASS_CONTROL_ITEMS = 3;

rhi::ShaderDescription
MakeShaderArtifact(rhi::ShaderStage stage, std::string_view source, std::string_view entry) noexcept
{
    static constexpr StaticArray<uint32, rhi::internal::SPIRV_HEADER_WORDS> SPIRV_HEADER{rhi::internal::SPIRV_MAGIC,
                                                                                         SPIRV_VERSION_1_3,
                                                                                         0,
                                                                                         1,
                                                                                         0};
    return
    {
        .Stage = stage,
        .Spirv = {SPIRV_HEADER.GetData(), SPIRV_HEADER.GetSize()},
        .Wgsl = source,
        .SpirvEntry = entry,
        .WgslEntry = entry,
        .Msl = source,
        .MslEntry = entry,
    };
}

struct Rt1TraceSession final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    rr::Renderer Renderer;
    rr::MaterialProgram LitProgram{};
    rr::Mesh QuadMesh{};

    Rt1TraceSession()
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::reference::HdrAvailable = true;
        rhi::reference::ComputeAvailable = true;
        rhi::reference::HasLineFill = true;
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::DeviceDescription deviceDescription;
        REQUIRE(rhi::CreateDevice({}, {}, deviceDescription, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});

        rhi::RasterShaderInput flatInputs[6]{};
        for (uint32 i = 0; i < 6; ++i)
        {
            flatInputs[i] = {i, i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4};
        }
        rhi::RasterShaderDescription flatVertex{};
        flatVertex.Artifact = MakeShaderArtifact(rhi::ShaderStage::Vertex, "flat vertex", "vertexMain");
        flatVertex.Inputs = flatInputs;
        rhi::RasterShaderDescription flatFragment{};
        flatFragment.Artifact = MakeShaderArtifact(rhi::ShaderStage::Fragment, "flat fragment", "fragmentMain");
        REQUIRE(Renderer.Initialize(Device, flatVertex, flatFragment) == rhi::RasterStatus::Ready);

        const rhi::RasterShaderInput compositeInputs[]{{0, rhi::RasterVertexFormat::Float4}};
        const rhi::RasterBinding compositeBindings[]{
            {0, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {1, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        rhi::RasterShaderDescription compositeVertex{};
        compositeVertex.Artifact = MakeShaderArtifact(rhi::ShaderStage::Vertex, "composite vertex", "vertexMain");
        compositeVertex.Inputs = compositeInputs;
        rhi::RasterShaderDescription compositeFragment{};
        compositeFragment.Artifact =
            MakeShaderArtifact(rhi::ShaderStage::Fragment, "composite fragment", "fragmentMain");
        compositeFragment.Bindings = compositeBindings;
        REQUIRE(Renderer.InitializeViews(compositeVertex, compositeFragment) == rhi::RasterStatus::Ready);

        rhi::RasterShaderInput litInputs[16]{};
        for (uint32 i = 0; i < 16; ++i)
        {
            litInputs[i] = {i,
                            (i == 0 || i == 7)    ? rhi::RasterVertexFormat::Float3
                            : (i == 6 || i == 15) ? rhi::RasterVertexFormat::Float2
                                                  : rhi::RasterVertexFormat::Float4};
        }
        const rhi::RasterBinding litBindings[6]{
            {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, 8336},
            {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0},
            {3, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {4, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {5, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        const char* memberNames[11]{"Tint",
                                    "UvTransform",
                                    "Options",
                                    "Pbr",
                                    "Emission",
                                    "EnvironmentIrradiance",
                                    "EnvironmentRadiance",
                                    "BakeScale",
                                    "BakeUv",
                                    "Lights",
                                    "ShadowData"};
        rhi::RasterUniformMember litMembers[11]{};
        for (usize i = 0; i < 11; ++i)
        {
            litMembers[i] = {0,
                             memberNames[i],
                             i == 10 ? 656 : i * 16,
                             i >= 9 ? rhi::RasterUniformShape::Float4Array : rhi::RasterUniformShape::Float4};
        }
        rhi::RasterShaderDescription litVertex{};
        litVertex.Artifact = MakeShaderArtifact(rhi::ShaderStage::Vertex, "lit vertex", "vertexMain");
        litVertex.Inputs = litInputs;
        rhi::RasterShaderDescription litFragment{};
        litFragment.Artifact = MakeShaderArtifact(rhi::ShaderStage::Fragment, "lit fragment", "fragmentMain");
        litFragment.Bindings = litBindings;
        litFragment.UniformMembers = litMembers;
        rhi::RasterShaderDescription litShadow = litFragment;
        litShadow.Artifact = MakeShaderArtifact(rhi::ShaderStage::Fragment, "lit shadow", "fragmentMain");
        litShadow.Bindings = {litBindings, 3};

        const rhi::RasterShaderInput outputInput[]{{0, rhi::RasterVertexFormat::Float4}};
        const rhi::RasterBinding outputBindings[]{
            {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, 16},
            {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        const rhi::RasterUniformMember outputMembers[]{{0, "Output", 0, rhi::RasterUniformShape::Float4}};
        rhi::RasterShaderDescription outputVertex = litVertex;
        outputVertex.Inputs = outputInput;
        rhi::RasterShaderDescription outputFragment = litFragment;
        outputFragment.Bindings = outputBindings;
        outputFragment.UniformMembers = outputMembers;
        rhi::RasterShaderDescription shadowOnly = litShadow;
        shadowOnly.Bindings = {};
        shadowOnly.UniformMembers = {};
        REQUIRE(Renderer.InitializeLighting(outputVertex, outputFragment, shadowOnly) == rhi::RasterStatus::Ready);
        rhi::RasterStatus programStatus = Renderer.PrewarmLitProgram(litVertex, litFragment, litShadow, LitProgram);
        for (usize i = 0; i < 20 && programStatus == rhi::RasterStatus::Pending; ++i)
        {
            programStatus = Renderer.GetStatus(LitProgram);
        }
        REQUIRE(programStatus == rhi::RasterStatus::Ready);

        const rr::ReferenceRenderingOptions options{rr::ReferenceTraversal::CpuOracle, usize{8} * 1024 * 1024, 0, 8};
        REQUIRE(Renderer.EnableReferenceRendering({}, options) == rhi::RasterStatus::Ready);

        // Unit quad in XY spanning [-1, 1] x [-1, 1] at z = 0, facing -Z.
        const math::Vector3 positions[4]{{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
        const math::Vector3 normals[4]{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}};
        const uint32 indices[6]{0, 2, 1, 0, 3, 2};
        rr::MeshDescription meshDescription{positions, 4, indices, 6};
        meshDescription.Normals = normals;
        REQUIRE(Renderer.CreateMesh(meshDescription, QuadMesh) == rhi::RasterStatus::Ready);
    }

    rr::MaterialVersion CreateDiffuseMaterial(math::Vector3 albedo)
    {
        rr::LitMaterialDescription description{};
        description.Surface.Tint = {albedo.X, albedo.Y, albedo.Z, 1.0F};
        description.Roughness = 1.0F;
        description.Metallic = 0.0F;
        description.Scattering.Model = format::MaterialModel::Diffuse;
        rr::MaterialVersion version{};
        rr::LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    rr::MaterialVersion CreateEmissiveMaterial(math::Vector3 emission)
    {
        rr::LitMaterialDescription description{};
        description.Surface.Tint = {0.0F, 0.0F, 0.0F, 1.0F};
        description.Roughness = 1.0F;
        description.Metallic = 0.0F;
        description.Emission = emission;
        description.Scattering.Model = format::MaterialModel::Diffuse;
        rr::MaterialVersion version{};
        rr::LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    rr::MaterialVersion CreateGlossyMaterial(math::Vector3 tint, float32 roughness)
    {
        rr::LitMaterialDescription description{};
        description.Surface.Tint = {tint.X, tint.Y, tint.Z, 1.0F};
        description.Roughness = roughness;
        description.Metallic = 1.0F;
        description.Scattering.Model = format::MaterialModel::MetallicRoughness;
        rr::MaterialVersion version{};
        rr::LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    rr::MaterialVersion CreateConductorMirrorMaterial()
    {
        rr::LitMaterialDescription description{};
        description.Surface.Tint = {1.0F, 1.0F, 1.0F, 1.0F};
        description.Scattering.Model = format::MaterialModel::Conductor;
        description.Scattering.Eta[0] = 0.2F;
        description.Scattering.Eta[1] = 0.2F;
        description.Scattering.Eta[2] = 0.2F;
        description.Scattering.K[0] = 3.0F;
        description.Scattering.K[1] = 3.0F;
        description.Scattering.K[2] = 3.0F;
        description.Scattering.AlphaU = 0.05F;
        description.Scattering.AlphaV = 0.05F;
        rr::MaterialVersion version{};
        rr::LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    rr::MaterialVersion CreateGlassMaterial(format::MaterialModel model)
    {
        rr::LitMaterialDescription description{};
        description.Surface.Tint = {1.0F, 1.0F, 1.0F, 1.0F};
        description.Scattering = format::MakeDielectricScattering(model, { .IndexD = GLASS_INDEX });
        description.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
        description.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
        rr::MaterialVersion version{};
        rr::LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    void FinishCapture(rr::ReferenceCapture capture)
    {
        rhi::RasterStatus status = rhi::RasterStatus::Pending;
        for (usize step = 0; step < MAX_CAPTURE_STEPS && status == rhi::RasterStatus::Pending; ++step)
        {
            status = Renderer.AdvanceReferenceCapture(capture);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    }
};

rr::SceneItem MakeQuadItem(rr::Mesh mesh,
                           rr::MaterialVersion material,
                           math::Vector3 translation,
                           uint64 sourceId,
                           math::Vector3 scale = {1, 1, 1})
{
    rr::SceneItem item{};
    item.SourceId = sourceId;
    item.Geometry = mesh;
    item.Surface = material;
    item.Transform.Columns[0] = {scale.X, 0, 0};
    item.Transform.Columns[1] = {0, scale.Y, 0};
    item.Transform.Columns[2] = {0, 0, scale.Z};
    item.Transform.Translation = translation;
    return item;
}

struct PlaneExpectation final
{
    float32 PlaneZ = 0;
    uint64 ExpectedSourceId = 0;
    bool ShouldExpectHit = false;
};

/// Independent analytic ray-plane intersection check for a Z-normal plane at PlaneZ.
bool VerifySegmentAgainstPlane(const rr::ReferencePathSegment& segment, const PlaneExpectation& expectation) noexcept
{
    if (segment.HasHit != expectation.ShouldExpectHit)
    {
        return false;
    }
    if (expectation.ShouldExpectHit == false)
    {
        return true;
    }
    if (segment.HitSourceId != expectation.ExpectedSourceId)
    {
        return false;
    }
    if (math::Abs(segment.DirectionWorld.Z) < 1e-6F)
    {
        return false;
    }
    const float32 expectedDistance = (expectation.PlaneZ - segment.OriginWorld.Z) / segment.DirectionWorld.Z;
    if (expectedDistance < segment.MinDistanceWorld || expectedDistance > segment.MaxDistanceWorld)
    {
        return false;
    }
    return math::Abs(segment.HitDistanceWorld - expectedDistance) <= ANALYTIC_TOLERANCE;
}

uint32 GetFloatBits(float32 value) noexcept
{
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(uint32));
    return bits;
}

bool AreVectorBitsEqual(math::Vector3 left, math::Vector3 right) noexcept
{
    return GetFloatBits(left.X) == GetFloatBits(right.X) && GetFloatBits(left.Y) == GetFloatBits(right.Y) &&
           GetFloatBits(left.Z) == GetFloatBits(right.Z);
}

bool AreReferencePixelsBitEqual(const rr::ReferencePixel& left, const rr::ReferencePixel& right) noexcept
{
    return AreVectorBitsEqual(left.Radiance, right.Radiance) && AreVectorBitsEqual(left.Emission, right.Emission) &&
           AreVectorBitsEqual(left.Direct, right.Direct) && AreVectorBitsEqual(left.Indirect, right.Indirect) &&
           left.Samples == right.Samples;
}

struct CancelAfterCount final
{
    uint32 Calls = 0;
    uint32 Limit = 0;
};

bool ShouldCancelAfter(void* contextOrNull) noexcept
{
    if (contextOrNull == nullptr)
    {
        return false;
    }
    CancelAfterCount& state = *static_cast<CancelAfterCount*>(contextOrNull);
    ++state.Calls;
    return state.Calls > state.Limit;
}
} // namespace

TEST_CASE("RT1 path trace verifies clear and occluded shadow controls and catches corrupt fixtures",
          "[renderer][rt1][ray-path-trace]")
{
    Rt1TraceSession session;
    rr::MaterialVersion receiverMaterial = session.CreateDiffuseMaterial({0.8F, 0.8F, 0.8F});
    rr::MaterialVersion blockerMaterial = session.CreateDiffuseMaterial({0.2F, 0.2F, 0.2F});

    const rr::SceneItem clearItems[1]{MakeQuadItem(session.QuadMesh, receiverMaterial, {0, 0, 0.5F}, SOURCE_RECEIVER)};
    const rr::SceneItem occludedItems[2]{
        MakeQuadItem(session.QuadMesh, receiverMaterial, {0, 0, 0.5F}, SOURCE_RECEIVER),
        MakeQuadItem(session.QuadMesh, blockerMaterial, {0, 0, 0.2F}, SOURCE_BLOCKER, {0.5F, 0.5F, 1.0F})};

    rr::Snapshot clearSnapshot{};
    rr::Snapshot occludedSnapshot{};
    REQUIRE(session.Renderer.CreateSnapshot(clearItems, 1, clearSnapshot) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.CreateSnapshot(occludedItems, 2, occludedSnapshot) == rhi::RasterStatus::Ready);

    rr::DirectLight light{};
    light.SourceId = SOURCE_LIGHT_A;
    light.Kind = rr::LightKind::Point;
    light.Position = {0, 0, -0.5F};
    light.Color = {1, 1, 1};
    light.Intensity = 4.0F;
    light.Range = 10.0F;

    rr::ReferenceCaptureDescription description{};
    description.OrthographicCamera = true;
    description.Width = 1;
    description.Height = 1;
    description.TargetSamples = 1;
    description.MaxDepth = 2;
    description.RouletteDepth = 4;
    description.CenterRays = true;
    description.Seed = 2355;
    description.Lights = &light;
    description.LightCount = 1;

    rr::ReferenceCapture clearCapture{};
    rr::ReferenceCapture occludedCapture{};
    REQUIRE(session.Renderer.BeginReferenceCapture(clearSnapshot, description, clearCapture) ==
            rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.BeginReferenceCapture(occludedSnapshot, description, occludedCapture) ==
            rhi::RasterStatus::Ready);
    session.FinishCapture(clearCapture);
    session.FinishCapture(occludedCapture);

    rr::ReferencePixel clearPixelBefore{};
    rr::ReferencePixel occludedPixelBefore{};
    rr::ReferenceCaptureInfo clearInfoBefore{};
    REQUIRE(session.Renderer.CopyReferencePixels(clearCapture, &clearPixelBefore, 1) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.CopyReferencePixels(occludedCapture, &occludedPixelBefore, 1) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.GetReferenceCaptureInfo(clearCapture, clearInfoBefore) == rhi::RasterStatus::Ready);

    StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> clearSegments{};
    StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> occludedSegments{};
    rr::ReferencePathTraceRequest clearRequest{};
    clearRequest.Output = {clearSegments.GetData(), clearSegments.GetSize()};
    rr::ReferencePathTraceRequest occludedRequest{};
    occludedRequest.Output = {occludedSegments.GetData(), occludedSegments.GetSize()};

    rr::ReferencePathTraceResult clearResult{};
    rr::ReferencePathTraceResult occludedResult{};
    REQUIRE(session.Renderer.TraceReferencePath(clearCapture, clearRequest, clearResult) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.TraceReferencePath(occludedCapture, occludedRequest, occludedResult) ==
            rhi::RasterStatus::Ready);

    // Primary ray hits receiver at z = 0.5 in clear control; shadow ray is Visible.
    REQUIRE(clearResult.RecordedSegments >= 2);
    CHECK(clearResult.IsScopeSingleSample == true);
    CHECK(clearResult.IsTruncated == false);
    CHECK(clearResult.RecordStrideBytes == sizeof(rr::ReferencePathSegment));
    CHECK(clearResult.RetainedBytes == clearResult.RecordedSegments * sizeof(rr::ReferencePathSegment));
    CHECK(clearSegments[0].Kind == rr::ReferencePathSegmentKind::Primary);
    CHECK(clearSegments[0].Termination == rr::ReferencePathTermination::HitSurface);
    CHECK(VerifySegmentAgainstPlane(clearSegments[0], {0.5F, SOURCE_RECEIVER, true}) == true);
    CHECK(clearSegments[1].Kind == rr::ReferencePathSegmentKind::Shadow);
    CHECK(clearSegments[1].ParentSequence == 0);
    CHECK(clearSegments[1].ParentSourceId == SOURCE_RECEIVER);
    CHECK(clearSegments[1].ParentInteraction == rr::ReferencePathInteractionKind::Diffuse);
    CHECK(clearSegments[1].EmitterSourceId == SOURCE_LIGHT_A);
    CHECK(clearSegments[1].LightKind == rr::ReferencePathLightKind::Analytic);
    CHECK(clearSegments[1].Termination == rr::ReferencePathTermination::Visible);
    CHECK(clearSegments[1].HasHit == false);

    // In occluded control, the orthographic primary ray hits the blocker at z = 0.2 directly.
    REQUIRE(occludedResult.RecordedSegments >= 1);
    CHECK(VerifySegmentAgainstPlane(occludedSegments[0], {0.2F, SOURCE_BLOCKER, true}) == true);

    // Deliberately corrupted fixture check: wrong hit SourceId or wrong hit distance must fail verification.
    rr::ReferencePathSegment corrupted = clearSegments[0];
    corrupted.HitSourceId = SOURCE_BLOCKER;
    CHECK(VerifySegmentAgainstPlane(corrupted, {0.5F, SOURCE_RECEIVER, true}) == false);
    corrupted = clearSegments[0];
    corrupted.HitDistanceWorld += 0.25F;
    CHECK(VerifySegmentAgainstPlane(corrupted, {0.5F, SOURCE_RECEIVER, true}) == false);

    // Diagnostics never perturb ordinary capture raw pixels or counters.
    rr::ReferencePixel clearPixelAfter{};
    rr::ReferenceCaptureInfo clearInfoAfter{};
    REQUIRE(session.Renderer.CopyReferencePixels(clearCapture, &clearPixelAfter, 1) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.GetReferenceCaptureInfo(clearCapture, clearInfoAfter) == rhi::RasterStatus::Ready);
    CHECK(AreReferencePixelsBitEqual(clearPixelBefore, clearPixelAfter) == true);
    CHECK(clearInfoBefore.CommittedSamples == clearInfoAfter.CommittedSamples);
    CHECK(clearInfoBefore.ClosestQueries == clearInfoAfter.ClosestQueries);
    CHECK(clearInfoBefore.VisibilityQueries == clearInfoAfter.VisibilityQueries);
    CHECK(clearResult.Emission.X == Catch::Approx(clearPixelBefore.Emission.X));
    CHECK(clearResult.Direct.X == Catch::Approx(clearPixelBefore.Direct.X));
    CHECK(clearResult.Indirect.X == Catch::Approx(clearPixelBefore.Indirect.X));

    static_cast<void>(session.Renderer.Release(clearCapture));
    static_cast<void>(session.Renderer.Release(occludedCapture));
    static_cast<void>(session.Renderer.Release(clearSnapshot));
    static_cast<void>(session.Renderer.Release(occludedSnapshot));
    static_cast<void>(session.Renderer.Release(receiverMaterial));
    static_cast<void>(session.Renderer.Release(blockerMaterial));
}

TEST_CASE("RT1 path trace names the surface that blocks a shadow behind a clear pane",
          "[renderer][rt1][ray-path-trace][pane-shadow]")
{
    Rt1TraceSession session;
    rr::MaterialVersion diffuse = session.CreateDiffuseMaterial({0.8F, 0.8F, 0.8F});
    rr::MaterialVersion pane = session.CreateGlassMaterial(format::MaterialModel::ThinDielectric);
    rr::MaterialVersion solid = session.CreateGlassMaterial(format::MaterialModel::Dielectric);
    const auto makeItem = [&session](rr::MaterialVersion material, float32 zWorld, uint64 sourceId) {
        return MakeQuadItem(session.QuadMesh, material, {0, 0, zWorld}, sourceId);
    };
    const rr::SceneItem receiver = makeItem(diffuse, GLASS_RECEIVER_Z_WORLD, SOURCE_RECEIVER);
    const rr::SceneItem firstPane = makeItem(pane, GLASS_FIRST_Z_WORLD, SOURCE_PANE);
    const rr::SceneItem secondPane = makeItem(pane, GLASS_SECOND_Z_WORLD, SOURCE_SECOND_PANE);
    const rr::SceneItem firstSolid = makeItem(solid, GLASS_FIRST_Z_WORLD, SOURCE_SOLID_GLASS);
    const rr::SceneItem secondSolid = makeItem(solid, GLASS_SECOND_Z_WORLD, SOURCE_SOLID_GLASS);
    const rr::SceneItem secondBlocker = makeItem(diffuse, GLASS_SECOND_Z_WORLD, SOURCE_BLOCKER);
    struct GlassControl final
    {
        std::string_view Name;
        StaticArray<rr::SceneItem, MAX_GLASS_CONTROL_ITEMS> Items{};
        PlaneExpectation Expected{};
    };
    const StaticArray<GlassControl, 5> controls{{
        {"panes only", {{receiver, firstPane, secondPane}}, {0, 0, false}},
        {"opaque behind a pane", {{receiver, firstPane, secondBlocker}}, {GLASS_SECOND_Z_WORLD, SOURCE_BLOCKER, true}},
        {"solid glass behind a pane",
         {{receiver, firstPane, secondSolid}},
         {GLASS_SECOND_Z_WORLD, SOURCE_SOLID_GLASS, true}},
        {"solid glass before a pane",
         {{receiver, firstSolid, secondPane}},
         {GLASS_FIRST_Z_WORLD, SOURCE_SOLID_GLASS, true}},
        {"opaque behind solid glass",
         {{receiver, firstSolid, secondBlocker}},
         {GLASS_SECOND_Z_WORLD, SOURCE_BLOCKER, true}},
    }};

    rr::DirectLight light{};
    light.SourceId = SOURCE_LIGHT_A;
    light.Kind = rr::LightKind::Point;
    light.Position = {0, 0, GLASS_LIGHT_Z_WORLD};
    light.Color = {1, 1, 1};
    light.Intensity = 4.0F;
    light.Range = 10.0F;
    rr::ReferenceCaptureDescription description{};
    description.OrthographicCamera = true;
    description.Width = 1;
    description.Height = 1;
    description.TargetSamples = 1;
    description.MaxDepth = 1;
    description.CenterRays = true;
    description.Seed = 4085;
    description.Lights = &light;
    description.LightCount = 1;

    for (const GlassControl& control : controls)
    {
        INFO(control.Name);
        rr::Snapshot snapshot{};
        REQUIRE(session.Renderer.CreateSnapshot(control.Items.GetData(), control.Items.GetSize(), snapshot) ==
                rhi::RasterStatus::Ready);
        rr::ReferenceCapture capture{};
        REQUIRE(session.Renderer.BeginReferenceCapture(snapshot, description, capture) == rhi::RasterStatus::Ready);
        session.FinishCapture(capture);
        StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> segments{};
        rr::ReferencePathTraceRequest request{};
        request.Output = {segments.GetData(), segments.GetSize()};
        rr::ReferencePathTraceResult result{};
        REQUIRE(session.Renderer.TraceReferencePath(capture, request, result) == rhi::RasterStatus::Ready);
        REQUIRE(result.RecordedSegments >= 2);
        CHECK(segments[0].HitSourceId == SOURCE_RECEIVER);

        const rr::ReferencePathSegment& shadow = segments[1];
        REQUIRE(shadow.Kind == rr::ReferencePathSegmentKind::Shadow);
        CHECK(shadow.Termination == (control.Expected.ShouldExpectHit == true ? rr::ReferencePathTermination::Occluded
                                                                              : rr::ReferencePathTermination::Visible));
        CHECK(shadow.HitSourceId == control.Expected.ExpectedSourceId);
        CHECK(VerifySegmentAgainstPlane(shadow, control.Expected) == true);
        const float32 endZWorld =
            control.Expected.ShouldExpectHit == true ? control.Expected.PlaneZ : GLASS_LIGHT_Z_WORLD;
        CHECK(shadow.EndWorld.Z == Catch::Approx(endZWorld).margin(ANALYTIC_TOLERANCE));

        static_cast<void>(session.Renderer.Release(capture));
        static_cast<void>(session.Renderer.Release(snapshot));
    }
    static_cast<void>(session.Renderer.Release(diffuse));
    static_cast<void>(session.Renderer.Release(pane));
    static_cast<void>(session.Renderer.Release(solid));
}

TEST_CASE("RT1 path trace enforces identity guards, truncation caps and cancellation",
          "[renderer][rt1][ray-path-trace]")
{
    Rt1TraceSession session;
    rr::MaterialVersion receiverMaterial = session.CreateDiffuseMaterial({0.8F, 0.8F, 0.8F});
    const rr::SceneItem items[1]{MakeQuadItem(session.QuadMesh, receiverMaterial, {0, 0, 0.5F}, SOURCE_RECEIVER)};
    rr::Snapshot snapshot{};
    REQUIRE(session.Renderer.CreateSnapshot(items, 1, snapshot) == rhi::RasterStatus::Ready);

    rr::DirectLight light{};
    light.SourceId = SOURCE_LIGHT_A;
    light.Kind = rr::LightKind::Point;
    light.Position = {0, 0, -0.5F};
    light.Color = {1, 1, 1};
    light.Intensity = 4.0F;
    light.Range = 10.0F;

    rr::ReferenceCaptureDescription description{};
    description.OrthographicCamera = true;
    description.Width = 2;
    description.Height = 2;
    description.TargetSamples = 1;
    description.MaxDepth = 3;
    description.Seed = 99;
    description.Lights = &light;
    description.LightCount = 1;
    description.CenterRays = true;

    rr::ReferenceCapture capture{};
    REQUIRE(session.Renderer.BeginReferenceCapture(snapshot, description, capture) == rhi::RasterStatus::Ready);

    // Invalid pixel/sample indices rejected.
    rr::ReferencePathTraceRequest badRequest{};
    badRequest.PixelX = 2;
    rr::ReferencePathTraceResult badResult{};
    CHECK(session.Renderer.TraceReferencePath(capture, badRequest, badResult) == rhi::RasterStatus::InvalidDescription);

    // Stale revision and seed mismatch rejected.
    badRequest = {};
    badRequest.ExpectedRevision = 42;
    CHECK(session.Renderer.TraceReferencePath(capture, badRequest, badResult) == rhi::RasterStatus::InvalidState);
    badRequest = {};
    badRequest.ShouldCheckSeed = true;
    badRequest.ExpectedSeed = 100;
    CHECK(session.Renderer.TraceReferencePath(capture, badRequest, badResult) == rhi::RasterStatus::InvalidState);

    // Zero-capacity output reports truncation and exact total/dropped counts.
    rr::ReferencePathTraceRequest zeroRequest{};
    rr::ReferencePathTraceResult zeroResult{};
    REQUIRE(session.Renderer.TraceReferencePath(capture, zeroRequest, zeroResult) == rhi::RasterStatus::Ready);
    CHECK(zeroResult.IsTruncated == true);
    CHECK(zeroResult.RecordedSegments == 0);
    CHECK(zeroResult.TotalSegments >= 2);
    CHECK(zeroResult.DroppedSegments == zeroResult.TotalSegments);
    CHECK(zeroResult.RetainedBytes == 0);

    // Capacity 1 retains only the primary ray and flags HasUnrecordedDescendant on it.
    rr::ReferencePathSegment oneSegment{};
    rr::ReferencePathTraceRequest capOneRequest{};
    capOneRequest.Output = {&oneSegment, 1};
    rr::ReferencePathTraceResult capOneResult{};
    REQUIRE(session.Renderer.TraceReferencePath(capture, capOneRequest, capOneResult) == rhi::RasterStatus::Ready);
    CHECK(capOneResult.IsTruncated == true);
    CHECK(capOneResult.RecordedSegments == 1);
    CHECK(capOneResult.DroppedSegments >= 1);
    CHECK(oneSegment.HasUnrecordedDescendant == true);

    // Cancellation stops before the first ray when limit is 0.
    StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> cancelledSegments{};
    CancelAfterCount cancelState{0, 0};
    rr::ReferencePathTraceRequest cancelRequest{};
    cancelRequest.ShouldCancelOrNull = &ShouldCancelAfter;
    cancelRequest.CancelContextOrNull = &cancelState;
    cancelRequest.Output = {cancelledSegments.GetData(), cancelledSegments.GetSize()};
    rr::ReferencePathTraceResult cancelResult{};
    REQUIRE(session.Renderer.TraceReferencePath(capture, cancelRequest, cancelResult) == rhi::RasterStatus::Ready);
    CHECK(cancelResult.IsCancelled == true);
    CHECK(cancelResult.PathTermination == rr::ReferencePathTermination::Truncated);
    CHECK(cancelResult.RecordedSegments == 0);

    static_cast<void>(session.Renderer.Release(capture));
    static_cast<void>(session.Renderer.Release(snapshot));
    static_cast<void>(session.Renderer.Release(receiverMaterial));
}

TEST_CASE("RT1 path trace records indirect glossy provenance, filtering, depth limits and paired diffs",
          "[renderer][rt1][ray-path-trace]")
{
    Rt1TraceSession session;
    rr::MaterialVersion mirrorMaterial = session.CreateConductorMirrorMaterial();
    rr::MaterialVersion diffuseMaterial = session.CreateDiffuseMaterial({0.8F, 0.8F, 0.8F});
    rr::MaterialVersion blockerMaterial = session.CreateDiffuseMaterial({0.2F, 0.2F, 0.2F});
    rr::MaterialVersion emitterA = session.CreateEmissiveMaterial({8.0F, 6.0F, 4.0F});
    rr::MaterialVersion emitterB = session.CreateEmissiveMaterial({2.0F, 8.0F, 6.0F});

    // Camera looks along +Z from (0, 0, -1). Reflector at z = 0.5 reflects back along -Z to receiver at z = -1.5
    // (Wait: put camera off to the side so the reflected ray hits the receiver without hitting the camera.)
    // Use perspective camera at (0, 0, 0) looking at reflector facing +Y/-Z; simplest: angled reflector at z = 0.5
    // sending ray to receiver at x = 0, y = 0, z = 0? No: place camera at (0, 0, 0), reflector at (0, 0, 1) facing -Z,
    // and two emitters + receiver behind camera at z = -1.5. Rays pass through z = 0 cleanly!
    const rr::SceneItem clearItems[4]{
        MakeQuadItem(session.QuadMesh, mirrorMaterial, {0, 0, 0.5F}, SOURCE_REFLECTOR),
        MakeQuadItem(session.QuadMesh, diffuseMaterial, {0, 0, -1.5F}, SOURCE_RECEIVER, {4.0F, 4.0F, 1.0F}),
        MakeQuadItem(session.QuadMesh, emitterA, {-1.2F, 0, -0.4F}, SOURCE_EMITTER_A, {0.4F, 0.4F, 1.0F}),
        MakeQuadItem(session.QuadMesh, emitterB, {1.2F, 0, -0.4F}, SOURCE_EMITTER_B, {0.4F, 0.4F, 1.0F})};
    const rr::SceneItem occludedItems[5]{
        clearItems[0],
        clearItems[1],
        clearItems[2],
        clearItems[3],
        MakeQuadItem(session.QuadMesh, blockerMaterial, {0, 0, -0.9F}, SOURCE_BLOCKER, {3.0F, 3.0F, 1.0F})};

    rr::Snapshot clearSnapshot{};
    rr::Snapshot occludedSnapshot{};
    REQUIRE(session.Renderer.CreateSnapshot(clearItems, 4, clearSnapshot) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.CreateSnapshot(occludedItems, 5, occludedSnapshot) == rhi::RasterStatus::Ready);

    // Depth 3 vs Depth 1 comparison on the exact same scene & seed.
    rr::ReferenceCaptureDescription depth3{};
    depth3.OrthographicCamera = true;
    depth3.Width = 1;
    depth3.Height = 1;
    depth3.TargetSamples = 1;
    depth3.MaxDepth = 3;
    depth3.RouletteDepth = 5;
    depth3.CenterRays = true;
    depth3.Seed = 777;

    rr::ReferenceCaptureDescription depth1 = depth3;
    depth1.MaxDepth = 1;

    rr::ReferenceCapture clearDepth3Capture{};
    rr::ReferenceCapture occludedDepth3Capture{};
    rr::ReferenceCapture clearDepth1Capture{};
    REQUIRE(session.Renderer.BeginReferenceCapture(clearSnapshot, depth3, clearDepth3Capture) ==
            rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.BeginReferenceCapture(occludedSnapshot, depth3, occludedDepth3Capture) ==
            rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.BeginReferenceCapture(clearSnapshot, depth1, clearDepth1Capture) ==
            rhi::RasterStatus::Ready);

    StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> clearSegs3{};
    StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> occludedSegs3{};
    StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> clearSegs1{};
    rr::ReferencePathTraceResult clearRes3{};
    rr::ReferencePathTraceResult occludedRes3{};
    rr::ReferencePathTraceResult clearRes1{};

    rr::ReferencePathTraceRequest request3{};
    request3.Output = {clearSegs3.GetData(), clearSegs3.GetSize()};
    rr::ReferencePathTraceRequest requestOccluded{};
    requestOccluded.Output = {occludedSegs3.GetData(), occludedSegs3.GetSize()};
    rr::ReferencePathTraceRequest request1{};
    request1.Output = {clearSegs1.GetData(), clearSegs1.GetSize()};

    REQUIRE(session.Renderer.TraceReferencePath(clearDepth3Capture, request3, clearRes3) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.TraceReferencePath(occludedDepth3Capture, requestOccluded, occludedRes3) ==
            rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.TraceReferencePath(clearDepth1Capture, request1, clearRes1) == rhi::RasterStatus::Ready);

    // Depth-1 stops at the secondary receiver (or reflector bounce 1) with DepthLimit, distinct from occlusion.
    CHECK(clearRes1.RecordedSegments >= 2);
    CHECK(clearRes1.PathTermination == rr::ReferencePathTermination::DepthLimit);
    CHECK(clearSegs1[clearRes1.RecordedSegments - 1].IsDepthLimited == true);

    rr::ReferencePathPairDiff depthDiff{};
    rr::CompareReferencePathRecords(clearRes1,
                                    {clearSegs1.GetData(), clearRes1.RecordedSegments},
                                    clearRes3,
                                    {clearSegs3.GetData(), clearRes3.RecordedSegments},
                                    depthDiff);
    CHECK(depthDiff.HasSharedPrefix == true);
    CHECK(depthDiff.IsFirstDifferenceResolved == true);
    CHECK(depthDiff.Reason == rr::ReferencePathDiffReason::DepthLimitChanged);

    // EG '12 filtering: filter by surface SourceId and interaction kind.
    StaticArray<usize, MAX_TRACE_CAPACITY> matched{};
    rr::ReferencePathFilter filter{};
    filter.HasSurfaceSourceId = true;
    filter.SurfaceSourceId = SOURCE_REFLECTOR;
    filter.HasInteractionKind = true;
    filter.InteractionKind = rr::ReferencePathInteractionKind::Glossy;
    rr::ReferencePathFilterResult filterResult{};
    rr::FilterReferencePathSegments({clearSegs3.GetData(), clearRes3.RecordedSegments},
                                    clearRes3.IsTruncated,
                                    filter,
                                    {matched.GetData(), matched.GetSize()},
                                    filterResult);
    CHECK(filterResult.MatchCount >= 1);
    CHECK(filterResult.ExtraBytes == filterResult.WrittenCount * sizeof(usize));

    // Empty match check.
    filter.SurfaceSourceId = 99999;
    rr::FilterReferencePathSegments({clearSegs3.GetData(), clearRes3.RecordedSegments},
                                    clearRes3.IsTruncated,
                                    filter,
                                    {matched.GetData(), matched.GetSize()},
                                    filterResult);
    CHECK(filterResult.MatchCount == 0);
    CHECK(filterResult.WrittenCount == 0);

    // Truncated prefix before emitter identity leaves outcome unresolved in filter and paired diff.
    rr::ReferencePathSegment truncSeg{};
    rr::ReferencePathTraceRequest truncatedRequest{};
    truncatedRequest.Output = {&truncSeg, 1};
    rr::ReferencePathTraceResult truncRes{};
    REQUIRE(session.Renderer.TraceReferencePath(clearDepth3Capture, truncatedRequest, truncRes) ==
            rhi::RasterStatus::Ready);
    CHECK(truncRes.IsTruncated == true);

    rr::ReferencePathFilter emitterFilter{};
    emitterFilter.HasEmitterSourceId = true;
    emitterFilter.EmitterSourceId = SOURCE_EMITTER_A;
    rr::ReferencePathFilterResult truncFilterResult{};
    rr::FilterReferencePathSegments({&truncSeg, truncRes.RecordedSegments},
                                    truncRes.IsTruncated,
                                    emitterFilter,
                                    {matched.GetData(), 4},
                                    truncFilterResult);
    CHECK(truncFilterResult.UnresolvedTruncatedCount >= 1);

    rr::ReferencePathPairDiff truncDiff{};
    rr::CompareReferencePathRecords(truncRes,
                                    {&truncSeg, truncRes.RecordedSegments},
                                    occludedRes3,
                                    {occludedSegs3.GetData(), occludedRes3.RecordedSegments},
                                    truncDiff);
    CHECK(truncDiff.IsUnresolvedDueToTruncation == true);
    CHECK(truncDiff.Reason == rr::ReferencePathDiffReason::Truncated);

    // Verify canonical text label helpers return non-empty stable strings.
    CHECK(std::string_view(rr::GetReferencePathSegmentKindName(rr::ReferencePathSegmentKind::Shadow)) == "Shadow");
    CHECK(std::string_view(rr::GetReferencePathTerminationName(rr::ReferencePathTermination::DepthLimit)) ==
          "Depth limit");
    CHECK(std::string_view(rr::GetReferencePathDiffReasonName(rr::ReferencePathDiffReason::VisibilityChanged)) ==
          "Visibility changed");

    static_cast<void>(session.Renderer.Release(clearDepth3Capture));
    static_cast<void>(session.Renderer.Release(occludedDepth3Capture));
    static_cast<void>(session.Renderer.Release(clearDepth1Capture));
    static_cast<void>(session.Renderer.Release(clearSnapshot));
    static_cast<void>(session.Renderer.Release(occludedSnapshot));
    static_cast<void>(session.Renderer.Release(mirrorMaterial));
    static_cast<void>(session.Renderer.Release(diffuseMaterial));
    static_cast<void>(session.Renderer.Release(blockerMaterial));
    static_cast<void>(session.Renderer.Release(emitterA));
    static_cast<void>(session.Renderer.Release(emitterB));
}

TEST_CASE("RT1 path trace covers penumbra opposite-visibility samples, indirect visibility flip and two-emitter filter",
          "[renderer][rt1][ray-path-trace]")
{
    Rt1TraceSession session;
    rr::MaterialVersion diffuseMaterial = session.CreateDiffuseMaterial({0.8F, 0.8F, 0.8F});
    rr::MaterialVersion blockerMaterial = session.CreateDiffuseMaterial({0.1F, 0.1F, 0.1F});
    rr::MaterialVersion mirrorMaterial = session.CreateConductorMirrorMaterial();
    rr::MaterialVersion emitterA = session.CreateEmissiveMaterial({10.0F, 2.0F, 2.0F});
    rr::MaterialVersion emitterB = session.CreateEmissiveMaterial({2.0F, 2.0F, 10.0F});

    // 1. Penumbra fixture: wide area emitter at z = -0.5, half-blocker at z = 0.3 spanning x in [-1.1, -0.1].
    // Primary ray hits receiver at (0, 0, 0.8); shadow rays to x < 0 cross the blocker while rays to x > 0 are clear.
    const rr::SceneItem penumbraItems[3]{
        MakeQuadItem(session.QuadMesh, diffuseMaterial, {0, 0, 0.8F}, SOURCE_RECEIVER, {2.0F, 2.0F, 1.0F}),
        MakeQuadItem(session.QuadMesh, emitterA, {0, 0, -0.5F}, SOURCE_EMITTER_A, {2.0F, 0.5F, 1.0F}),
        MakeQuadItem(session.QuadMesh, blockerMaterial, {-0.6F, 0, 0.3F}, SOURCE_BLOCKER, {0.5F, 1.0F, 1.0F})};
    rr::Snapshot penumbraSnapshot{};
    REQUIRE(session.Renderer.CreateSnapshot(penumbraItems, 3, penumbraSnapshot) == rhi::RasterStatus::Ready);

    rr::ReferenceCaptureDescription penumbraDescription{};
    penumbraDescription.OrthographicCamera = true;
    penumbraDescription.Width = 1;
    penumbraDescription.Height = 1;
    penumbraDescription.TargetSamples = 1;
    penumbraDescription.MaxDepth = 2;
    penumbraDescription.RouletteDepth = 4;
    penumbraDescription.CenterRays = true;
    penumbraDescription.Seed = 2355;

    rr::ReferenceCapture penumbraCapture{};
    REQUIRE(session.Renderer.BeginReferenceCapture(penumbraSnapshot, penumbraDescription, penumbraCapture) ==
            rhi::RasterStatus::Ready);

    bool hasVisible = false;
    bool hasOccluded = false;
    uint32 visibleSample = 0;
    uint32 occludedSample = 0;
    StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> scratchSegments{};
    for (uint32 sample = 0; sample < 64 && (hasVisible == false || hasOccluded == false); ++sample)
    {
        rr::ReferencePathTraceRequest request{};
        request.Sample = sample;
        request.Output = {scratchSegments.GetData(), scratchSegments.GetSize()};
        rr::ReferencePathTraceResult result{};
        REQUIRE(session.Renderer.TraceReferencePath(penumbraCapture, request, result) == rhi::RasterStatus::Ready);
        REQUIRE(result.IsScopeSingleSample == true);
        if (result.RecordedSegments >= 2 && scratchSegments[1].Kind == rr::ReferencePathSegmentKind::Shadow &&
            scratchSegments[1].EmitterSourceId == SOURCE_EMITTER_A)
        {
            if (hasVisible == false && scratchSegments[1].Termination == rr::ReferencePathTermination::Visible)
            {
                hasVisible = true;
                visibleSample = sample;
            }
            if (hasOccluded == false && scratchSegments[1].Termination == rr::ReferencePathTermination::Occluded)
            {
                hasOccluded = true;
                occludedSample = sample;
                CHECK(scratchSegments[1].HitSourceId == SOURCE_BLOCKER);
            }
        }
    }
    CHECK(hasVisible == true);
    CHECK(hasOccluded == true);
    CHECK(visibleSample != occludedSample);

    // 2. Indirect glossy reflection -> secondary diffuse receiver -> light visibility flip.
    // Camera at orthographic z = 0 looks along +Z hitting mirror at z = 0.5 (facing -Z).
    // Mirror reflects along -Z to secondary diffuse receiver at z = -1.5.
    // Analytic point light at (2, 0, -0.5) illuminates receiver along a ray crossing (1, 0, -1.0);
    // blocker at (1, 0, -1.0) with scale 0.5 flips ONLY the secondary receiver's shadow visibility while keeping
    // the primary hit and reflected continuation ray completely unchanged.
    rr::DirectLight pointLight{};
    pointLight.SourceId = SOURCE_LIGHT_A;
    pointLight.Kind = rr::LightKind::Point;
    pointLight.Position = {2.0F, 0, -0.5F};
    pointLight.Color = {1, 1, 1};
    pointLight.Intensity = 12.0F;
    pointLight.Range = 10.0F;

    const rr::SceneItem indirectClearItems[2]{
        MakeQuadItem(session.QuadMesh, mirrorMaterial, {0, 0, 0.5F}, SOURCE_REFLECTOR),
        MakeQuadItem(session.QuadMesh, diffuseMaterial, {0, 0, -1.5F}, SOURCE_RECEIVER, {4.0F, 4.0F, 1.0F})};
    const rr::SceneItem indirectBlockedItems[3]{
        indirectClearItems[0],
        indirectClearItems[1],
        MakeQuadItem(session.QuadMesh, blockerMaterial, {1.0F, 0, -1.0F}, SOURCE_BLOCKER, {0.5F, 0.5F, 1.0F})};

    rr::Snapshot indirectClearSnapshot{};
    rr::Snapshot indirectBlockedSnapshot{};
    REQUIRE(session.Renderer.CreateSnapshot(indirectClearItems, 2, indirectClearSnapshot) == rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.CreateSnapshot(indirectBlockedItems, 3, indirectBlockedSnapshot) ==
            rhi::RasterStatus::Ready);

    rr::ReferenceCaptureDescription indirectDescription{};
    indirectDescription.OrthographicCamera = true;
    indirectDescription.Width = 1;
    indirectDescription.Height = 1;
    indirectDescription.TargetSamples = 1;
    indirectDescription.MaxDepth = 3;
    indirectDescription.RouletteDepth = 5;
    indirectDescription.CenterRays = true;
    indirectDescription.Seed = 2355;
    indirectDescription.Lights = &pointLight;
    indirectDescription.LightCount = 1;

    rr::ReferenceCapture indirectClearCapture{};
    rr::ReferenceCapture indirectBlockedCapture{};
    REQUIRE(session.Renderer.BeginReferenceCapture(indirectClearSnapshot, indirectDescription, indirectClearCapture) ==
            rhi::RasterStatus::Ready);
    REQUIRE(session.Renderer.BeginReferenceCapture(indirectBlockedSnapshot,
                                                   indirectDescription,
                                                   indirectBlockedCapture) == rhi::RasterStatus::Ready);

    // Search for a sample whose reflected ray hits SOURCE_RECEIVER before the blocker intercepts it.
    bool hasIndirectFlip = false;
    for (uint32 sample = 0; sample < 64 && hasIndirectFlip == false; ++sample)
    {
        StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> clearSegments{};
        StaticArray<rr::ReferencePathSegment, MAX_TRACE_CAPACITY> blockedSegments{};
        rr::ReferencePathTraceRequest clearRequest{};
        clearRequest.Sample = sample;
        clearRequest.Output = {clearSegments.GetData(), clearSegments.GetSize()};
        rr::ReferencePathTraceRequest blockedRequest{};
        blockedRequest.Sample = sample;
        blockedRequest.Output = {blockedSegments.GetData(), blockedSegments.GetSize()};
        rr::ReferencePathTraceResult clearResult{};
        rr::ReferencePathTraceResult blockedResult{};
        REQUIRE(session.Renderer.TraceReferencePath(indirectClearCapture, clearRequest, clearResult) ==
                rhi::RasterStatus::Ready);
        REQUIRE(session.Renderer.TraceReferencePath(indirectBlockedCapture, blockedRequest, blockedResult) ==
                rhi::RasterStatus::Ready);
        rr::ReferencePathPairDiff diff{};
        rr::CompareReferencePathRecords(clearResult,
                                        {clearSegments.GetData(), clearResult.RecordedSegments},
                                        blockedResult,
                                        {blockedSegments.GetData(), blockedResult.RecordedSegments},
                                        diff);
        if (diff.Reason == rr::ReferencePathDiffReason::VisibilityChanged && diff.SharedPrefixCount >= 2)
        {
            const rr::ReferencePathSegment& shadow = clearSegments[diff.FirstDifferingIndex];
            CHECK(shadow.Kind == rr::ReferencePathSegmentKind::Shadow);
            CHECK(shadow.ParentSourceId == SOURCE_RECEIVER);
            CHECK(clearSegments[shadow.ParentSequence].ParentSourceId == SOURCE_REFLECTOR);
            CHECK(clearSegments[shadow.ParentSequence].ParentInteraction == rr::ReferencePathInteractionKind::Glossy);
            CHECK(blockedSegments[diff.FirstDifferingIndex].Termination == rr::ReferencePathTermination::Occluded);
            CHECK(blockedSegments[diff.FirstDifferingIndex].HitSourceId == SOURCE_BLOCKER);
            hasIndirectFlip = true;
        }
    }
    CHECK(hasIndirectFlip == true);

    // 3. Two-emitter EG '12 filtering at the same pixel.
    const rr::SceneItem twoEmitterItems[3]{
        MakeQuadItem(session.QuadMesh, diffuseMaterial, {0, 0, 0.5F}, SOURCE_RECEIVER, {2.0F, 2.0F, 1.0F}),
        MakeQuadItem(session.QuadMesh, emitterA, {-0.8F, 0, -0.5F}, SOURCE_EMITTER_A, {0.4F, 0.4F, 1.0F}),
        MakeQuadItem(session.QuadMesh, emitterB, {0.8F, 0, -0.5F}, SOURCE_EMITTER_B, {0.4F, 0.4F, 1.0F})};
    rr::Snapshot twoEmitterSnapshot{};
    REQUIRE(session.Renderer.CreateSnapshot(twoEmitterItems, 3, twoEmitterSnapshot) == rhi::RasterStatus::Ready);

    rr::ReferenceCapture twoEmitterCapture{};
    REQUIRE(session.Renderer.BeginReferenceCapture(twoEmitterSnapshot, penumbraDescription, twoEmitterCapture) ==
            rhi::RasterStatus::Ready);

    bool hasEmitterA = false;
    bool hasEmitterB = false;
    for (uint32 sample = 0; sample < 64 && (hasEmitterA == false || hasEmitterB == false); ++sample)
    {
        rr::ReferencePathTraceRequest request{};
        request.Sample = sample;
        request.Output = {scratchSegments.GetData(), scratchSegments.GetSize()};
        rr::ReferencePathTraceResult result{};
        REQUIRE(session.Renderer.TraceReferencePath(twoEmitterCapture, request, result) == rhi::RasterStatus::Ready);
        StaticArray<usize, MAX_TRACE_CAPACITY> matched{};
        rr::ReferencePathFilter filterA{};
        filterA.HasEmitterSourceId = true;
        filterA.EmitterSourceId = SOURCE_EMITTER_A;
        filterA.HasSegmentKind = true;
        filterA.SegmentKind = rr::ReferencePathSegmentKind::Shadow;
        rr::ReferencePathFilterResult resultA{};
        rr::FilterReferencePathSegments({scratchSegments.GetData(), result.RecordedSegments},
                                        result.IsTruncated,
                                        filterA,
                                        {matched.GetData(), matched.GetSize()},
                                        resultA);
        if (resultA.MatchCount == 1)
        {
            hasEmitterA = true;
            CHECK(scratchSegments[matched[0]].EmitterSourceId == SOURCE_EMITTER_A);
        }
        rr::ReferencePathFilter filterB = filterA;
        filterB.EmitterSourceId = SOURCE_EMITTER_B;
        rr::ReferencePathFilterResult resultB{};
        rr::FilterReferencePathSegments({scratchSegments.GetData(), result.RecordedSegments},
                                        result.IsTruncated,
                                        filterB,
                                        {matched.GetData(), matched.GetSize()},
                                        resultB);
        if (resultB.MatchCount == 1)
        {
            hasEmitterB = true;
            CHECK(scratchSegments[matched[0]].EmitterSourceId == SOURCE_EMITTER_B);
        }
    }
    CHECK(hasEmitterA == true);
    CHECK(hasEmitterB == true);

    static_cast<void>(session.Renderer.Release(twoEmitterCapture));
    static_cast<void>(session.Renderer.Release(twoEmitterSnapshot));
    static_cast<void>(session.Renderer.Release(indirectClearCapture));
    static_cast<void>(session.Renderer.Release(indirectBlockedCapture));
    static_cast<void>(session.Renderer.Release(indirectClearSnapshot));
    static_cast<void>(session.Renderer.Release(indirectBlockedSnapshot));
    static_cast<void>(session.Renderer.Release(penumbraCapture));
    static_cast<void>(session.Renderer.Release(penumbraSnapshot));
    static_cast<void>(session.Renderer.Release(mirrorMaterial));
    static_cast<void>(session.Renderer.Release(diffuseMaterial));
    static_cast<void>(session.Renderer.Release(blockerMaterial));
    static_cast<void>(session.Renderer.Release(emitterA));
    static_cast<void>(session.Renderer.Release(emitterB));
}
