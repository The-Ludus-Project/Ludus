#include "../src/internal/scene_participation.h"
#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_participation.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace ludus::graphics::rhi::backend
{
extern uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend
namespace
{
using format::SceneClass;
using format::SceneRole;
using renderer::SceneExtraction;
using renderer::SceneParticipation;
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr usize INPUT_COUNT = 6;
constexpr usize COMPOSITE_BINDING_COUNT = 2;
constexpr usize PASS_COUNT = 2;
constexpr uint64 OPAQUE_ID = 42;
constexpr uint64 TRANSPARENT_ID = 43;
constexpr float32 OFF_CAMERA_X = 100;
using Records = StaticArray<renderer::SceneParticipationRecord, format::SCENE_ROLE_COUNT>;

/// Intent bits that declare a role with the classes in mask, one bit per SceneClass before Field.
[[nodiscard]] constexpr uint32 Declare(SceneRole role, uint32 mask) noexcept
{
    const uint32 index = static_cast<uint32>(role);
    return (mask << (index * format::SCENE_PACKED_CLASS_COUNT)) |
           (uint32{1} << (format::SCENE_ROLE_FLAG_SHIFT + index));
}
constexpr uint32 OPAQUE_MASK = 1;

/// Opaque pass that clears, then a transparent pass that loads and stores both aspects.
struct ParticipationFixture final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::RenderGraph Graph;
    StaticArray<format::Resource, 2> Resources{
        {{WIDTH, HEIGHT, format::Aspect::Color, 0, 0, 1}, {WIDTH, HEIGHT, format::Aspect::Depth, 0, 0, 0}}};
    StaticArray<format::Pass, PASS_COUNT> Passes{};
    StaticArray<format::Camera, 1> Targets{{{0}}};
    StaticArray<rhi::RasterShaderInput, INPUT_COUNT> Inputs{};
    StaticArray<rhi::RasterShaderInput, 1> CompositeInputs{{{0, rhi::RasterVertexFormat::Float4}}};
    StaticArray<rhi::RasterBinding, COMPOSITE_BINDING_COUNT> CompositeBindings{
        {{0, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
         {1, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}}};
    StaticArray<math::Vector3, 3> Positions{{{-.1F, -.1F, .5F}, {.1F, -.1F, .5F}, {0, .1F, .5F}}};
    StaticArray<uint32, 3> Indices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 2> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::RenderGraphReport Report;

    ParticipationFixture()
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::reference::ProfileAvailable = true;
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        REQUIRE(rhi::CreateDevice({}, {}, {}, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
        for (uint32 i = 0; i < INPUT_COUNT; ++i)
        {
            Inputs[i] = {i, i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4};
        }
        for (format::Pass& pass : Passes)
        {
            pass = {format::Technique::ColorAndDepth,
                    0,
                    0,
                    1,
                    format::Load::Clear,
                    format::Store::Store,
                    format::Load::Clear,
                    format::Store::Store,
                    0};
        }
        Passes[1].Program = static_cast<format::Technique>(format::LEGACY_TECHNIQUE_COUNT);
        Passes[1].Selection = format::DrawSelection::Transparent;
        Passes[1].ColorLoad = format::Load::Load;
        Passes[1].DepthLoad = format::Load::Load;
        Meshes[0].Geometry.Positions = Positions.GetData();
        Meshes[0].Geometry.VertexCount = Positions.GetSize();
        Meshes[0].Geometry.Indices = Indices.GetData();
        Meshes[0].Geometry.IndexCount = Indices.GetSize();
        Items[0].SourceId = OPAQUE_ID;
        Items[0].Material.Color = {1, 1, 1, 1};
        Items[1].SourceId = TRANSPARENT_ID;
        Items[1].Material.Color = {1, 1, 1, .5F};
        Items[1].Coverage = renderer::RenderGraphMaterial::Transparent;
    }
    ParticipationFixture(const ParticipationFixture&) = delete;
    ParticipationFixture& operator=(const ParticipationFixture&) = delete;
    ~ParticipationFixture()
    {
        Graph.Reset();
        rhi::Shutdown();
    }
    [[nodiscard]] rhi::RasterStatus Initialize(usize passCount = PASS_COUNT)
    {
        renderer::RenderGraphPrograms programs;
        programs.ColorVertex.Artifact.Stage = rhi::ShaderStage::Vertex;
        programs.ColorVertex.Artifact.Wgsl = "flat vertex fixture";
        programs.ColorVertex.Artifact.WgslEntry = "VertexMain";
        programs.ColorVertex.Inputs = {Inputs.GetData(), Inputs.GetSize()};
        programs.ColorFragment.Artifact.Stage = rhi::ShaderStage::Fragment;
        programs.ColorFragment.Artifact.Wgsl = "flat fragment fixture";
        programs.ColorFragment.Artifact.WgslEntry = "FragmentMain";
        programs.DepthVertex = programs.ColorVertex;
        programs.DepthFragment = programs.ColorFragment;
        programs.CompositeVertex.Artifact.Stage = rhi::ShaderStage::Vertex;
        programs.CompositeVertex.Artifact.Wgsl = "composite vertex fixture";
        programs.CompositeVertex.Artifact.WgslEntry = "VertexMain";
        programs.CompositeVertex.Inputs = {CompositeInputs.GetData(), CompositeInputs.GetSize()};
        programs.CompositeFragment.Artifact.Stage = rhi::ShaderStage::Fragment;
        programs.CompositeFragment.Artifact.Wgsl = "composite fragment fixture";
        programs.CompositeFragment.Artifact.WgslEntry = "FragmentMain";
        programs.CompositeFragment.Bindings = {CompositeBindings.GetData(), CompositeBindings.GetSize()};
        programs.AdditionalRasterStages[0] = programs.ColorVertex;
        programs.AdditionalRasterStages[1] = programs.ColorFragment;
        return Graph.Initialize(Device,
                                {{format::VERSION, 2, static_cast<uint32>(passCount), 1, 0, 0, 0, 0},
                                 {Resources.GetData(), Resources.GetSize()},
                                 {Targets.GetData(), Targets.GetSize()},
                                 {Passes.GetData(), passCount},
                                 {},
                                 {},
                                 {}},
                                programs);
    }
    [[nodiscard]] rhi::RasterStatus Update(usize itemCount,
                                           uint64 revision,
                                           const renderer::SceneShaderInputs* inputsOrNull = nullptr,
                                           uint64 contentRevision = 0)
    {
        return Graph.Update({Meshes.GetData(), Meshes.GetSize()},
                            {Items.GetData(), itemCount},
                            {Cameras.GetData(), Cameras.GetSize()},
                            revision,
                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                            Report,
                            inputsOrNull,
                            contentRevision);
    }
    /// Render one frame and return the native passes it recorded.
    [[nodiscard]] usize Render()
    {
        const usize before = rhi::reference::Passes;
        rhi::SubmissionToken completion;
        REQUIRE(Graph.Render(Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        rhi::reference::Completed = rhi::reference::Submitted;
        rhi::TextureHandle output;
        rhi::TextureAspect aspect = rhi::TextureAspect::Color;
        REQUIRE(Graph.GetExport(0, output, aspect) == rhi::RasterStatus::Ready);
        return rhi::reference::Passes - before;
    }
    [[nodiscard]] renderer::SceneParticipationRecord
    Query(uint64 source, SceneRole role, SceneExtraction extraction = SceneExtraction::Drawing) const
    {
        Records records;
        REQUIRE(Graph.GetSceneParticipation(extraction, source, records) == true);
        return records[static_cast<usize>(role)];
    }
};
[[nodiscard]] uint32
GetCount(const renderer::SceneParticipationReport& report, SceneRole role, SceneParticipation status) noexcept
{
    return report.Counts[static_cast<usize>(role)][static_cast<usize>(status)];
}
/// Rules of a visibility raster pass followed by a scene ray pass that traces shadow and reflection rays.
[[nodiscard]] renderer::internal::SceneRoleRules MakeHybridRules(uint32 intent) noexcept
{
    StaticArray<format::Pass, 2> passes{};
    passes[0].Program = format::Technique::ColorAndDepth;
    passes[1].Program = format::Technique::RayTracing;
    passes[0].SceneService = format::GetSceneClassBit(SceneRole::Receiver, SceneClass::Opaque);
    passes[1].SceneService = format::GetSceneClassBit(SceneRole::Blocker, SceneClass::Opaque) |
                             format::GetSceneClassBit(SceneRole::Surface, SceneClass::Opaque) |
                             format::GetSceneUnprovedBit(SceneRole::Boundary);
    passes[0].SceneIntent = intent;
    passes[1].SceneIntent = intent;
    renderer::internal::SceneRoleRules rules;
    rules.Resolve({passes.GetData(), passes.GetSize()}, {}, false);
    return rules;
}
} // namespace

TEST_CASE("Scene domain words are admitted only with matching declared roles", "[scene-participation]")
{
    CHECK(format::IsSceneIntentAdmitted(Declare(SceneRole::Blocker, OPAQUE_MASK)) == true);
    CHECK(format::IsSceneIntentAdmitted(Declare(SceneRole::Surface, 0)) == true);
    CHECK(format::IsSceneIntentAdmitted(format::GetSceneClassBit(SceneRole::Blocker, SceneClass::Opaque)) == false);
    CHECK(format::IsSceneIntentAdmitted(uint32{1} << format::SCENE_UNPROVED_SHIFT) == false);
    const uint32 served = format::GetSceneClassBit(SceneRole::Blocker, SceneClass::Opaque);
    CHECK(format::IsSceneServiceAdmitted(served | format::GetSceneApproximateBit(SceneRole::Blocker)) == true);
    CHECK(format::IsSceneServiceAdmitted(format::GetSceneApproximateBit(SceneRole::Blocker)) == false);
    CHECK(format::IsSceneServiceAdmitted(served | format::GetSceneUnprovedBit(SceneRole::Blocker)) == false);

    StaticArray<format::Pass, 2> passes{};
    const BorrowedView<const format::Pass> view{passes.GetData(), passes.GetSize()};
    CHECK(renderer::internal::AreSceneDomainsConsistent(view) == true);
    passes[0].SceneIntent = Declare(SceneRole::Blocker, OPAQUE_MASK);
    CHECK(renderer::internal::AreSceneDomainsConsistent(view) == false); // Service missing.
    passes[0].SceneService = served;
    CHECK(renderer::internal::AreSceneDomainsConsistent(view) == false); // The other pass reads the same Scene.
    passes[1].SceneIntent = passes[0].SceneIntent;
    passes[1].SceneService = served;
    CHECK(renderer::internal::AreSceneDomainsConsistent(view) == true);
    passes[1].SceneIntent = Declare(SceneRole::Blocker, 0);
    CHECK(renderer::internal::AreSceneDomainsConsistent(view) == false);
}

TEST_CASE("Role rules separate served, excluded, missing and unproved classes", "[scene-participation]")
{
    const renderer::internal::SceneRoleRules undeclared = MakeHybridRules(0);
    CHECK(undeclared.Classify(SceneRole::Receiver, SceneClass::Opaque).Status == SceneParticipation::Covered);
    CHECK(undeclared.Classify(SceneRole::Blocker, SceneClass::Opaque).Pass == 1);
    CHECK(undeclared.Classify(SceneRole::Receiver, SceneClass::Masked).Status == SceneParticipation::Unsupported);
    // The rays may still hit a masked triangle: no declaration says how.
    CHECK(undeclared.Classify(SceneRole::Blocker, SceneClass::Masked).Status == SceneParticipation::Unknown);
    CHECK(undeclared.Classify(SceneRole::Boundary, SceneClass::Opaque).Status == SceneParticipation::Unknown);
    CHECK(undeclared.IsRaySceneExcluded(SceneClass::Transparent) == false);

    // Excluding a class from every traced role removes it from the shared ray scene.
    const renderer::internal::SceneRoleRules excluded =
        MakeHybridRules(Declare(SceneRole::Blocker, OPAQUE_MASK) | Declare(SceneRole::Surface, OPAQUE_MASK));
    CHECK(excluded.IsRaySceneExcluded(SceneClass::Transparent) == true);
    CHECK(excluded.IsRaySceneExcluded(SceneClass::Opaque) == false);
    CHECK(excluded.Classify(SceneRole::Blocker, SceneClass::Transparent).Status ==
          SceneParticipation::IntentionallyExcluded);

    // One undeclared traced role keeps the class in the scene, so the shadow rays still hit it.
    const renderer::internal::SceneRoleRules partial = MakeHybridRules(Declare(SceneRole::Blocker, OPAQUE_MASK));
    CHECK(partial.IsRaySceneExcluded(SceneClass::Transparent) == false);
    CHECK(partial.Classify(SceneRole::Blocker, SceneClass::Transparent).Status == SceneParticipation::Conflicting);
    CHECK(partial.Classify(SceneRole::Blocker, SceneClass::Transparent).Pass == 1);
}

TEST_CASE("Scene collections keep per-role exclusions on a shared ray scene", "[scene-participation]")
{
    const uint32 mask = format::GetSceneCollectionBit(SceneRole::Blocker);
    CHECK(format::IsSceneIntentAdmitted(mask) == false);
    CHECK(format::IsSceneIntentAdmitted(mask | Declare(SceneRole::Blocker, 0)) == true);
    const renderer::internal::SceneRoleRules filtered =
        MakeHybridRules(mask | Declare(SceneRole::Blocker, OPAQUE_MASK));
    CHECK(filtered.IsRaySceneExcluded(SceneClass::Field) == false);
    CHECK(filtered.Classify(SceneRole::Blocker, SceneClass::Field).Status == SceneParticipation::IntentionallyExcluded);

    format::Pass empty;
    empty.Program = format::Technique::RayTracing;
    empty.SceneService = format::GetSceneUnprovedBit(SceneRole::Boundary);
    empty.SceneIntent = mask | Declare(SceneRole::Blocker, 0);
    renderer::internal::SceneRoleRules rules;
    rules.Resolve({&empty, 1}, {}, false);
    CHECK(rules.IsRaySceneExcluded(SceneClass::Analytic) == true);
    CHECK(rules.IsRaySceneExcluded(SceneClass::Opaque) == true);
}

TEST_CASE("Plans without cooked service derive it from their techniques", "[scene-participation]")
{
    StaticArray<format::Pass, 2> passes{};
    passes[0].Program = format::Technique::ColorAndDepth;
    passes[1].Program = format::Technique::RayTracing;
    renderer::RenderGraphPrograms programs;
    programs.HasSceneShaderInterface = true;
    programs.HasAnalyticQueries = true;
    programs.HasVoxelQueries = true;
    renderer::internal::SceneRoleRules rules;
    rules.Resolve({passes.GetData(), passes.GetSize()}, programs, true);
    const renderer::SceneParticipationRecord blocker = rules.Classify(SceneRole::Blocker, SceneClass::Opaque);
    CHECK(blocker.Status == SceneParticipation::Covered);
    CHECK(blocker.IsApproximate == true);
    CHECK(rules.Classify(SceneRole::Receiver, SceneClass::Analytic).Pass == 1);
    CHECK(rules.Classify(SceneRole::Receiver, SceneClass::Voxel).Pass == 1);
    CHECK(rules.Classify(SceneRole::Surface, SceneClass::Opaque).Status == SceneParticipation::Unknown);
    passes[1].Traversal = format::RayTraversal::Custom;
    rules.Resolve({passes.GetData(), passes.GetSize()}, programs, false);
    CHECK(rules.Classify(SceneRole::Receiver, SceneClass::Analytic).Status == SceneParticipation::Unknown);
}

TEST_CASE("An empty transparent pass is skipped until a member returns", "[scene-participation]")
{
    ParticipationFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    const usize shaders = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    const usize pipelines = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)];

    // Empty World: the clear still defines the exported image.
    REQUIRE(fixture.Update(0, 1) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == 1);
    renderer::SceneParticipationReport report = fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing);
    CHECK(report.SceneRevision == 1);
    CHECK(report.Members == 0);
    CHECK(report.PendingMembers == 0);
    CHECK(report.PassCount == PASS_COUNT);
    CHECK(report.Passes[0].Activity == renderer::ScenePassActivity::Encoded);
    CHECK(report.Passes[1].Activity == renderer::ScenePassActivity::SkippedEmpty);

    CHECK(report.SkippedPasses == 1);
    CHECK(report.Passes[0].Decision == renderer::ScenePassDecision::ObservableEffect);
    CHECK(report.Passes[1].Decision == renderer::ScenePassDecision::Empty);
    REQUIRE(fixture.Graph.SetEmptyPassPruning(false) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == PASS_COUNT);
    report = fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing);
    CHECK(report.SkippedPasses == 0);
    CHECK(report.Passes[1].Decision == renderer::ScenePassDecision::Disabled);
    REQUIRE(fixture.Graph.SetEmptyPassPruning(true) == rhi::RasterStatus::Ready);

    // Add both members.
    REQUIRE(fixture.Update(2, 2) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == PASS_COUNT);
    report = fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing);
    CHECK(report.Members == 2);
    CHECK(report.Passes[1].Members == 1);
    CHECK(report.Passes[1].Activity == renderer::ScenePassActivity::Encoded);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Receiver).Pass == 1);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Receiver).IsOutsideView == false);

    // Off camera: the member stays covered and its pass stays live; only culling skips the draw.
    fixture.Items[1].MeshToWorld.Translation.X = OFF_CAMERA_X;
    REQUIRE(fixture.Update(2, 3) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == PASS_COUNT);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Receiver).Status == SceneParticipation::Covered);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Receiver).IsOutsideView == true);
    CHECK(fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing).MembersOutsideView == 1);

    // Remove, then reinsert.
    REQUIRE(fixture.Update(1, 4) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == 1);
    Records records;
    CHECK(fixture.Graph.GetSceneParticipation(SceneExtraction::Drawing, TRANSPARENT_ID, records) == false);
    fixture.Items[1].MeshToWorld.Translation.X = 0;
    REQUIRE(fixture.Update(2, 5) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == PASS_COUNT);
    fixture.Items[1].IsIntentionallyExcluded = true;
    REQUIRE(fixture.Update(2, 6) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == 1);
    report = fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing);
    CHECK(report.Passes[1].Decision == renderer::ScenePassDecision::Excluded);
    // Insertion prepared no shader or pipeline.
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaders);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == pipelines);
}

TEST_CASE("Only passes that leave their attachments unchanged count as dead", "[scene-participation]")
{
    format::Pass pass;
    pass.ColorLoad = format::Load::Load;
    pass.DepthLoad = format::Load::Load;
    pass.ColorStore = format::Store::Store;
    pass.DepthStore = format::Store::Store;
    CHECK(renderer::internal::IsDeadWithoutDraws(pass) == true);
    pass.DepthLoad = format::Load::Clear;
    CHECK(renderer::internal::IsDeadWithoutDraws(pass) == false);
    pass.DepthStore = format::Store::Discard;
    CHECK(renderer::internal::IsDeadWithoutDraws(pass) == true);
    pass.ColorLoad = format::Load::Discard;
    CHECK(renderer::internal::IsDeadWithoutDraws(pass) == false);
}

TEST_CASE("Empty work needs a proved service and no observable effects", "[scene-participation]")
{
    using renderer::ScenePassDecision;
    renderer::internal::SceneMemberTable members;
    renderer::internal::SceneRoleRules rules;
    format::Pass pass{};
    pass.Program = format::Technique::ColorAndDepth;
    pass.ColorLoad = format::Load::Load;
    pass.ColorStore = format::Store::Store;
    pass.DepthLoad = format::Load::Load;
    pass.DepthStore = format::Store::Store;
    pass.SceneService = format::GetSceneClassBit(SceneRole::Receiver, SceneClass::Opaque);
    pass.SceneIntent = Declare(SceneRole::Receiver, OPAQUE_MASK);
    const auto classify = [&]() {
        rules.Resolve({&pass, 1}, {}, false);
        return renderer::internal::ClassifyEmptyPass(rules, members, 0, pass);
    };
    CHECK(classify() == ScenePassDecision::Empty);
    pass.AccumulationSamples = 1;
    CHECK(classify() == ScenePassDecision::ObservableEffect);
    pass.AccumulationSamples = 0;
    pass.ShaderTextures[0] = 0;
    CHECK(classify() == ScenePassDecision::ObservableEffect);
    pass.ShaderTextures[0] = format::ABSENT;
    pass.DepthStore = format::Store::Discard;
    CHECK(classify() == ScenePassDecision::ObservableEffect);
    pass.DepthStore = format::Store::Store;
    pass.SceneService = format::GetSceneUnprovedBit(SceneRole::Receiver);
    CHECK(classify() == ScenePassDecision::Unproved);
    pass.SceneService = format::GetSceneClassBit(SceneRole::Receiver, SceneClass::Opaque);
    renderer::internal::SceneMember unresolved;
    unresolved.IsSupported = false;
    REQUIRE(members.Members.TryAdd(unresolved) == true);
    CHECK(classify() == ScenePassDecision::Missing);
}

TEST_CASE("Streaming members are pending instead of absent", "[scene-participation]")
{
    ParticipationFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    StaticArray<renderer::ScenePendingMember, 1> pending{{{TRANSPARENT_ID, SceneClass::Transparent}}};
    renderer::SceneShaderInputs inputs;
    inputs.PendingMembers = {pending.GetData(), pending.GetSize()};
    REQUIRE(fixture.Update(1, 1, &inputs) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == PASS_COUNT);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Receiver).Status == SceneParticipation::Pending);
    const renderer::SceneParticipationReport report =
        fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing);
    CHECK(report.Members == 1);
    CHECK(report.PendingMembers == 1);
    CHECK(report.Passes[1].Decision == renderer::ScenePassDecision::Loading);
    CHECK(report.SkippedPasses == 0);
    CHECK(GetCount(report, SceneRole::Receiver, SceneParticipation::Pending) == 1);
    CHECK(report.Passes[1].Members == 0);
    REQUIRE(fixture.Update(2, 2) == rhi::RasterStatus::Ready);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Receiver).Status == SceneParticipation::Covered);
    pending[0].SourceId = 0;
    CHECK(fixture.Update(1, 3, &inputs) == rhi::RasterStatus::InvalidDescription);
}

TEST_CASE("A refused update explains itself while the drawing extraction stays", "[scene-participation]")
{
    ParticipationFixture fixture;
    REQUIRE(fixture.Initialize(1) == rhi::RasterStatus::Ready);
    constexpr uint64 CONTENT = 7;
    REQUIRE(fixture.Update(1, 1, nullptr, CONTENT) == rhi::RasterStatus::Ready);
    CHECK(fixture.Render() == 1);
    CHECK(fixture.Update(2, 2) == rhi::RasterStatus::Unsupported);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Receiver, SceneExtraction::Latest).Status ==
          SceneParticipation::Unsupported);
    Records records;
    CHECK(fixture.Graph.GetSceneParticipation(SceneExtraction::Drawing, TRANSPARENT_ID, records) == false);
    CHECK(fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing).SceneRevision == 1);
    CHECK(fixture.Graph.GetSceneParticipationReport(SceneExtraction::Latest).SceneRevision == 2);
    CHECK(fixture.Render() == 1);
    // A camera-only update of the drawing content makes it the latest again and moves the view test with the camera.
    fixture.Cameras[0].WorldToClip.Columns[3].X = OFF_CAMERA_X;
    REQUIRE(fixture.Update(1, 3, nullptr, CONTENT) == rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.GetSceneParticipation(SceneExtraction::Latest, TRANSPARENT_ID, records) == false);
    // Until the new camera's resources are ready, the graph draws, and reports, the previous view.
    CHECK(fixture.Query(OPAQUE_ID, SceneRole::Receiver).IsOutsideView == false);
    CHECK(fixture.Query(OPAQUE_ID, SceneRole::Receiver, SceneExtraction::Latest).IsOutsideView == true);
    CHECK(fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing).SceneRevision == 1);
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Query(OPAQUE_ID, SceneRole::Receiver).IsOutsideView == true);
    CHECK(fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing).SceneRevision == 3);
}

TEST_CASE("An excluded class is accepted, not drawn and not reported as unsupported", "[scene-participation]")
{
    ParticipationFixture fixture;
    fixture.Passes[0].SceneIntent = Declare(SceneRole::Receiver, OPAQUE_MASK);
    fixture.Passes[0].SceneService = format::GetSceneClassBit(SceneRole::Receiver, SceneClass::Opaque);
    REQUIRE(fixture.Initialize(1) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Update(2, 1) == rhi::RasterStatus::Ready);
    CHECK(fixture.Report.Unsupported == 0);
    CHECK(fixture.Report.Excluded == 2);
    const usize draws = rhi::reference::Draws;
    CHECK(fixture.Render() == 1);
    CHECK(rhi::reference::Draws - draws == 1);
    const renderer::SceneParticipationRecord record = fixture.Query(TRANSPARENT_ID, SceneRole::Receiver);
    CHECK(record.Status == SceneParticipation::IntentionallyExcluded);
    CHECK(record.IsDeclared == true);
    CHECK(fixture.Query(TRANSPARENT_ID, SceneRole::Blocker).IsDeclared == false);
}

TEST_CASE("Repeated identities and unreadable layouts are reported for every role", "[scene-participation]")
{
    ParticipationFixture fixture;
    fixture.Items[1].SourceId = OPAQUE_ID;
    renderer::internal::SceneMemberTablePtr table;
    const BorrowedView<const renderer::RenderGraphMesh> meshes{fixture.Meshes.GetData(), fixture.Meshes.GetSize()};
    const BorrowedView<const renderer::RenderGraphItem> items{fixture.Items.GetData(), fixture.Items.GetSize()};
    REQUIRE(renderer::internal::TryMakeSceneMembers(meshes, items, nullptr, 0, {}, table) == true);
    const renderer::internal::SceneRoleRules rules = MakeHybridRules(0);
    CHECK(renderer::internal::GetMemberParticipation(rules, table->Members[0], SceneRole::Receiver, {}).Status ==
          SceneParticipation::Conflicting);
    fixture.Items[1].SourceId = TRANSPARENT_ID;
    fixture.Items[1].Coverage = renderer::RenderGraphMaterial::Unsupported;
    REQUIRE(renderer::internal::TryMakeSceneMembers(meshes, items, nullptr, 0, table, table) == true);
    CHECK(renderer::internal::GetMemberParticipation(rules, table->Members[1], SceneRole::Blocker, {}).Status ==
          SceneParticipation::Unsupported);
    // An unbounded plane is never outside a view; a sphere is tested by its bounds.
    // Both kinds are assigned below; the enum has no zero value.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    StaticArray<renderer::AnalyticSurface, 2> surfaces{};
    surfaces[0].SourceId = OPAQUE_ID + 2;
    surfaces[0].Kind = renderer::AnalyticSurfaceKind::Plane;
    surfaces[1].SourceId = OPAQUE_ID + 3;
    surfaces[1].Kind = renderer::AnalyticSurfaceKind::Sphere;
    surfaces[0].ShapeToWorld.Translation.X = OFF_CAMERA_X;
    surfaces[1].ShapeToWorld.Translation.X = OFF_CAMERA_X;
    renderer::SceneShaderInputs inputs;
    inputs.AnalyticSurfaces = {surfaces.GetData(), surfaces.GetSize()};
    REQUIRE(renderer::internal::TryMakeSceneMembers(meshes, {}, &inputs, 0, {}, table) == true);
    const BorrowedView<const renderer::ViewDescription> cameras{fixture.Cameras.GetData(), fixture.Cameras.GetSize()};
    CHECK(renderer::internal::GetMemberParticipation(rules, table->Members[0], SceneRole::Blocker, cameras)
              .IsOutsideView == false);
    CHECK(renderer::internal::GetMemberParticipation(rules, table->Members[1], SceneRole::Blocker, cameras)
              .IsOutsideView == true);
}

TEST_CASE("Placed voxel grids are members of their own class", "[scene-participation]")
{
    namespace voxel = ludus::content::voxel;
    voxel::VoxelGrid source;
    REQUIRE(voxel::TryParseVoxelSource(R"({"format":"ludus.voxel-source","version":1,"size":[4,4,4],
        "cellSizeMetres":0.5,"palette":[{"baseColor":[255,0,0]}],"cells":[[0,0,0,1]]})",
                                       source)
                .IsSuccess() == true);
    Array<uint8> bytes;
    REQUIRE(voxel::TryCookVoxelGrid(source, bytes).IsSuccess() == true);
    renderer::VoxelAsset asset;
    REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
    StaticArray<renderer::VoxelInstance, 2> grids{};
    grids[0].SourceId = OPAQUE_ID;
    grids[0].AssetOrNull = &asset;
    grids[1] = grids[0];
    grids[1].SourceId = TRANSPARENT_ID;
    grids[1].ObjectToWorld.Translation.X = OFF_CAMERA_X;
    renderer::SceneShaderInputs inputs;
    inputs.Voxels = {grids.GetData(), grids.GetSize()};
    renderer::internal::SceneMemberTablePtr table;
    REQUIRE(renderer::internal::TryMakeSceneMembers({}, {}, &inputs, 0, {}, table) == true);
    REQUIRE(table->Members.GetSize() == grids.GetSize());
    // Four half-metre cells span two metres on every axis. The transformed bounds round outward.
    constexpr float32 ROUNDING_METRES = 1e-5F;
    REQUIRE(table->Members[0].HasBounds == true);
    const math::Aabb3& bounds = table->Members[0].BoundsWorld;
    CHECK(bounds.Min.X <= 0);
    CHECK(bounds.Min.X >= -ROUNDING_METRES);
    CHECK(bounds.Max.Z >= 2);
    CHECK(bounds.Max.Z <= 2 + ROUNDING_METRES);

    const ParticipationFixture fixture;
    const BorrowedView<const renderer::ViewDescription> cameras{fixture.Cameras.GetData(), fixture.Cameras.GetSize()};
    const renderer::internal::SceneRoleRules undeclared = MakeHybridRules(0);
    const renderer::SceneParticipationRecord unserved =
        renderer::internal::GetMemberParticipation(undeclared, table->Members[1], SceneRole::Receiver, cameras);
    CHECK(unserved.Class == SceneClass::Voxel);
    CHECK(unserved.Status == SceneParticipation::Unsupported);
    CHECK(unserved.IsOutsideView == true);
    CHECK(undeclared.IsRaySceneExcluded(SceneClass::Voxel) == false);
    const renderer::internal::SceneRoleRules excluded =
        MakeHybridRules(Declare(SceneRole::Blocker, OPAQUE_MASK) | Declare(SceneRole::Surface, OPAQUE_MASK));
    CHECK(excluded.IsRaySceneExcluded(SceneClass::Voxel) == true);
    CHECK(renderer::internal::GetMemberParticipation(excluded, table->Members[0], SceneRole::Blocker, cameras).Status ==
          SceneParticipation::IntentionallyExcluded);
}

TEST_CASE("A bounded field without edges keeps its shadow role", "[scene-participation][bounded-field]")
{
    StaticArray<renderer::BoundedField, 2> fields{};
    fields[0].SourceId = OPAQUE_ID;
    fields[0].Radius = 0.5F;
    fields[0].IsBoundaryExcluded = true;
    fields[1] = fields[0];
    fields[1].SourceId = TRANSPARENT_ID;
    fields[1].IsBoundaryExcluded = false;
    fields[1].FieldToWorld.Translation.X = OFF_CAMERA_X;
    renderer::SceneShaderInputs inputs;
    inputs.Fields = {fields.GetData(), fields.GetSize()};
    renderer::internal::SceneMemberTablePtr table;
    REQUIRE(renderer::internal::TryMakeSceneMembers({}, {}, &inputs, 0, {}, table) == true);
    REQUIRE(table->Members.GetSize() == fields.GetSize());
    REQUIRE(table->Members[0].HasBounds == true);
    CHECK(table->Members[0].BoundsWorld.Min.X <= -1);
    CHECK(table->Members[0].BoundsWorld.Max.Z >= 1);

    // One ray pass that marches fields for every traced role and may also use edges.
    StaticArray<format::Pass, 1> passes{};
    passes[0].Program = format::Technique::RayTracing;
    passes[0].SceneService = format::GetSceneClassBit(SceneRole::Receiver, SceneClass::Field) |
                             format::GetSceneClassBit(SceneRole::Blocker, SceneClass::Field) |
                             format::GetSceneClassBit(SceneRole::Surface, SceneClass::Field) |
                             format::GetSceneUnprovedBit(SceneRole::Boundary);
    const auto resolve = [&passes](uint32 intent) {
        passes[0].SceneIntent = intent;
        renderer::internal::SceneRoleRules rules;
        rules.Resolve({passes.GetData(), passes.GetSize()}, {}, false);
        return rules;
    };
    const ParticipationFixture fixture;
    const BorrowedView<const renderer::ViewDescription> cameras{fixture.Cameras.GetData(), fixture.Cameras.GetSize()};
    const auto classify = [&](const renderer::internal::SceneRoleRules& rules, usize member, SceneRole role) {
        return renderer::internal::GetMemberParticipation(rules, table->Members[member], role, cameras);
    };
    const renderer::internal::SceneRoleRules undeclared = resolve(0);
    CHECK(classify(undeclared, 0, SceneRole::Boundary).Status == SceneParticipation::IntentionallyExcluded);
    // Without the statement the missing capability is named, and no pass is blamed for it.
    const renderer::SceneParticipationRecord missing = classify(undeclared, 1, SceneRole::Boundary);
    CHECK(missing.Class == SceneClass::Field);
    CHECK(missing.Status == SceneParticipation::Unsupported);
    CHECK(missing.Pass == renderer::NO_SCENE_PASS);
    for (usize member = 0; member < fields.GetSize(); ++member)
    {
        CAPTURE(member);
        const renderer::SceneParticipationRecord blocker = classify(undeclared, member, SceneRole::Blocker);
        CHECK(blocker.Status == SceneParticipation::Covered);
        CHECK(blocker.IsOutsideView == (member == 1));
    }
    CHECK(undeclared.IsRaySceneExcluded(SceneClass::Field) == false);
    // A Scene that lists the classes with edges leaves fields out of that role alone.
    const renderer::internal::SceneRoleRules declared = resolve(Declare(SceneRole::Boundary, OPAQUE_MASK));
    CHECK(classify(declared, 1, SceneRole::Boundary).Status == SceneParticipation::IntentionallyExcluded);
    CHECK(classify(declared, 1, SceneRole::Blocker).Status == SceneParticipation::Covered);
    CHECK(declared.IsRaySceneExcluded(SceneClass::Field) == false);
    // Neither word may claim edges of a field.
    const uint32 edges = format::GetSceneClassBit(SceneRole::Boundary, SceneClass::Field);
    CHECK(format::IsSceneIntentAdmitted(Declare(SceneRole::Boundary, 0) | edges) == false);
    CHECK(format::IsSceneServiceAdmitted(edges) == false);
    CHECK(format::IsSceneIntentAdmitted(Declare(SceneRole::Blocker, 0) |
                                        format::GetSceneClassBit(SceneRole::Blocker, SceneClass::Field)) == true);
}

TEST_CASE("Camera preparation publishes only complete selections with the drawing generation",
          "[scene-participation][camera-candidates]")
{
    ParticipationFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::ViewDescription& camera = fixture.Cameras[0];
    constexpr uint64 CONTENT = 17;
    camera.Preparation.Traversal = format::CameraTraversal::Compact;
    camera.Preparation.Capacity = 0;
    REQUIRE(fixture.Update(0, 1) == rhi::RasterStatus::Ready);
    const auto readSelection = [&fixture]() {
        return fixture.Graph.GetSceneParticipationReport(SceneExtraction::Drawing).Passes[0].Preparation;
    };
    CHECK(readSelection().HasOverflow == false);
    CHECK(readSelection().Retained == 0);
    REQUIRE(fixture.Update(1, 2, nullptr, CONTENT) == rhi::RasterStatus::Ready);
    CHECK(readSelection().HasOverflow == true);
    CHECK(readSelection().Retained == 1);
    CHECK(fixture.Render() == 1);

    camera.Preparation.Capacity = 1;
    camera.WorldToClip.Columns[3].X = OFF_CAMERA_X;
    REQUIRE(fixture.Update(1, 3, nullptr, CONTENT) == rhi::RasterStatus::Pending);
    CHECK(readSelection().HasOverflow == true);
    CHECK(fixture.Query(OPAQUE_ID, SceneRole::Receiver, SceneExtraction::Latest).Preparation.InputCount == 0);
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Ready);
    CHECK(readSelection().HasOverflow == false);
    CHECK(readSelection().InputCount == 1);
    CHECK(readSelection().Retained == 0);
    CHECK(fixture.Query(OPAQUE_ID, SceneRole::Receiver).IsOutsideView == true);

    // Move a mirrored receiver back under the same camera. Stale bounds would drop it.
    fixture.Items[0].MeshToWorld.Columns[0].X = -1;
    fixture.Items[0].MeshToWorld.Translation.X = -OFF_CAMERA_X;
    camera.SelectCameraGeometryOrNull = [](BorrowedView<const renderer::CameraGeometry> receivers,
                                           const math::Frustum&,
                                           float32,
                                           BorrowedView<bool> outRetained) noexcept {
        // Deliberately faulty selector rejects the transformed plate.
        for (usize index = 0; index < receivers.GetSize(); ++index)
        {
            outRetained[index] = receivers[index].SourceId != OPAQUE_ID;
        }
    };
    REQUIRE(fixture.Update(1, 4) == rhi::RasterStatus::Ready);
    const renderer::SceneParticipationRecord record = fixture.Query(OPAQUE_ID, SceneRole::Receiver);
    CHECK(record.HasBounds == true);
    CHECK(record.IsOutsideView == false);
    CHECK(record.Preparation.FirstFalseNegative.SourceId == OPAQUE_ID);
    CHECK(record.Preparation.FirstFalseNegative.BoundsWorld.Min == record.BoundsWorld.Min);
    CHECK(record.Preparation.FirstFalseNegative.BoundsWorld.Max == record.BoundsWorld.Max);
    CHECK(readSelection().Retained == 1);
    CHECK(fixture.Render() == 1);

    // An invalid traversal must not publish, and a reload cannot inherit diagnostic state.
    camera.Preparation.Traversal = static_cast<format::CameraTraversal>(255);
    CHECK(fixture.Update(1, 5) == rhi::RasterStatus::InvalidDescription);
    CHECK(readSelection().FirstFalseNegative.SourceId == OPAQUE_ID);
    fixture.Graph.Reset();
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    camera = {};
    REQUIRE(fixture.Update(1, 6) == rhi::RasterStatus::Ready);
    CHECK(readSelection().FirstFalseNegative.SourceId == 0);
    CHECK(readSelection().Retained == 0);
}

TEST_CASE("Camera selection never limits off-camera blockers or reflected surfaces",
          "[scene-participation][camera-candidates]")
{
    const renderer::internal::SceneRoleRules rules = MakeHybridRules(0);
    renderer::internal::SceneMember member;
    member.SourceId = OPAQUE_ID;
    member.HasBounds = true;
    member.BoundsWorld = {{2, 0, 0}, {3, 1, 1}};
    renderer::ViewDescription camera;
    camera.Preparation.Traversal = format::CameraTraversal::Compact;
    const auto read = [&](SceneRole role) {
        return renderer::internal::GetMemberParticipation(rules, member, role, {&camera, 1});
    };
    CHECK(read(SceneRole::Receiver).IsOutsideView == true);
    CHECK(read(SceneRole::Blocker).Status == SceneParticipation::Covered);
    CHECK(read(SceneRole::Surface).Status == SceneParticipation::Covered);
    CHECK(rules.IsRaySceneExcluded(member.Class) == false);
    camera.CullMargin = 2;
    CHECK(read(SceneRole::Receiver).IsOutsideView == false);
}

TEST_CASE("Instance bounds refitted from cached geometry agree with a cold rebuild", "[camera-candidates]")
{
    ParticipationFixture fixture;
    const BorrowedView<const renderer::RenderGraphMesh> meshes{fixture.Meshes.GetData(), 1};
    const BorrowedView<const renderer::RenderGraphItem> items{fixture.Items.GetData(), 1};
    renderer::internal::SceneMemberTablePtr initial;
    renderer::internal::SceneMemberTablePtr refitted;
    renderer::internal::SceneMemberTablePtr rebuilt;
    REQUIRE(renderer::internal::TryMakeSceneMembers(meshes, items, nullptr, 1, {}, initial) == true);
    fixture.Items[0].MeshToWorld.Columns[0].X = -1;
    fixture.Items[0].MeshToWorld.Translation.X = OFF_CAMERA_X;
    REQUIRE(renderer::internal::TryMakeSceneMembers(meshes, items, nullptr, 1, initial, refitted) == true);
    REQUIRE(renderer::internal::TryMakeSceneMembers(meshes, items, nullptr, 0, {}, rebuilt) == true);
    CHECK(refitted->Members[0].BoundsWorld.Min == rebuilt->Members[0].BoundsWorld.Min);
    CHECK(refitted->Members[0].BoundsWorld.Max == rebuilt->Members[0].BoundsWorld.Max);
    const renderer::internal::SceneRoleRules rules = MakeHybridRules(0);
    const auto isOutside = [&](const renderer::internal::SceneMemberTablePtr& table) {
        return renderer::internal::GetMemberParticipation(rules,
                                                          table->Members[0],
                                                          SceneRole::Receiver,
                                                          {fixture.Cameras.GetData(), 1})
            .IsOutsideView;
    };
    CHECK(isOutside(initial) == false);
    CHECK(isOutside(refitted) == true);
    for (math::Vector3& position : fixture.Positions)
    {
        position.X += OFF_CAMERA_X;
    }
    REQUIRE(renderer::internal::TryMakeSceneMembers(meshes, items, nullptr, 2, refitted, rebuilt) == true);
    CHECK(isOutside(rebuilt) == false);
    CHECK(isOutside(refitted) == true);
}
