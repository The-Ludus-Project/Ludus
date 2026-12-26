// CPU checks of bounded distance fields (issue 3686): the public march against the closed-form rounded-box reference,
// its budget and gradient failures, and the admission of fields into the frozen ray scene. No GPU is used.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "bounded_field_reference.h"
#include "mixed_query_scene.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cmath>
#include <limits>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace testing = ludus::graphics::renderer::testing;

namespace
{
using renderer::BoundedField;
using renderer::BoundedFieldHit;
using renderer::BoundedFieldRay;
using renderer::BoundedFieldStatus;
constexpr float64 UNBOUNDED = std::numeric_limits<float64>::infinity();
constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
constexpr usize SHAPE_COUNT = 7;
/// Binary64 rounding of a step over the few metres these rays cover.
constexpr float64 STEP_ROUNDING_METRES = 1e-12;

math::Vector3d Normalize(math::Vector3d value) noexcept
{
    return value * (1 / std::sqrt(math::Dot(value, value)));
}
BoundedField MakeField(math::Vector3 halfExtent, float32 radius, const math::Affine3& fieldToWorld = {}) noexcept
{
    BoundedField field;
    field.SourceId = 1;
    field.HalfExtent = halfExtent;
    field.Radius = radius;
    field.FieldToWorld = fieldToWorld;
    return field;
}
BorrowedView<const BoundedField> View(const BoundedField& field) noexcept
{
    return {&field, 1};
}
/// Shapes that a rounded box covers, under rigid, uneven, sheared and mirroring transforms.
StaticArray<BoundedField, SHAPE_COUNT> MakeShapes() noexcept
{
    const math::Affine3 uneven{{{2, 0, 0}, {0, 0.25F, 0}, {0, 0, 1}}, {1, -2, 3}};
    const math::Affine3 mirrored{{{-1, 0, 0}, {0, 0.6F, 0.8F}, {0, -0.8F, 0.6F}}, {-1, 0, 2}};
    const math::Affine3 sheared{{{1, 0, 0}, {0.5F, 1, 0}, {0, 0.25F, 0.5F}}, {0, 1, 0}};
    return {{MakeField({1, 0.5F, 0.25F}, 0),
             MakeField({0.5F, 0.4F, 0.3F}, 0.2F),
             MakeField({0, 0, 0}, 1),
             MakeField({0.8F, 0, 0}, 0.3F),
             MakeField({0.5F, 0.5F, 0.5F}, 0.25F, uneven),
             MakeField({0.5F, 0.3F, 0.7F}, 0.1F, mirrored),
             MakeField({0.4F, 0.6F, 0.5F}, 0.15F, sheared)}};
}
/// Deterministic rays: origins on and inside a shell around the field, aimed at points of its neighborhood.
BoundedFieldRay MakeRay(const BoundedField& field, uint32 index) noexcept
{
    // The golden angle in radians spreads directions over the sphere; the ratios below are irrational strides.
    constexpr float64 GOLDEN_ANGLE = 2.399963229728653;
    constexpr float64 FIRST_STRIDE = 0.7548776662466927;
    constexpr float64 SECOND_STRIDE = 0.5698402909980532;
    constexpr float64 PERIOD = 97;
    const float64 step = index;
    const float64 height = 1 - 2 * std::fmod((step + 0.5) * FIRST_STRIDE, 1.0);
    const float64 ring = std::sqrt(math::Max(0.0, 1 - height * height));
    const math::Vector3d outward{ring * std::cos(step * GOLDEN_ANGLE), ring * std::sin(step * GOLDEN_ANGLE), height};
    const math::Vector3d target{1.5 * std::sin(step * SECOND_STRIDE),
                                1.5 * std::sin(step * FIRST_STRIDE + 1),
                                1.5 * std::cos(step * SECOND_STRIDE + 2)};
    const math::Vector3d center = testing::ToFieldDouble(field.FieldToWorld.Translation);
    const math::Vector3d origin = center + outward * (4 * std::fmod(step, PERIOD) / PERIOD);
    return {origin, Normalize(center + target - origin), 0, UNBOUNDED};
}
rhi::RasterStatus Build(const testing::MixedQueryScene& source,
                        BorrowedView<const BoundedField> fields,
                        bool areErrorsAllowed,
                        renderer::SceneShaderDiagnostics& outDiagnostics,
                        core::UniquePtr<renderer::internal::ReferenceJob>& outJob)
{
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.Inputs.Fields = fields;
    description.HasMaterialInterface = true;
    description.AreErrorsAllowed = areErrorsAllowed;
    description.DiagnosticsOrNull = &outDiagnostics;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    return renderer::internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, outJob);
}
} // namespace

TEST_CASE("Bounded field marches agree with the closed-form rounded box", "[renderer][bounded-field]")
{
    constexpr uint32 RAYS = 4096;
    // Distance error allowed away from grazing incidence, and the convergence band in metres.
    constexpr float64 DISTANCE_TOLERANCE = 1e-4;
    constexpr float64 GRAZING_COSINE = 0.2;
    constexpr float64 NORMAL_TOLERANCE = 2e-3;
    const StaticArray<BoundedField, SHAPE_COUNT> shapes = MakeShapes();
    uint32 hits = 0;
    uint32 insideHits = 0;
    uint32 bandHits = 0;
    uint32 largestSteps = 0;
    for (usize shape = 0; shape < shapes.GetSize(); ++shape)
    {
        const BoundedField& field = shapes[shape];
        for (uint32 index = 0; index < RAYS; ++index)
        {
            CAPTURE(shape, index);
            const BoundedFieldRay ray = MakeRay(field, index);
            const testing::FieldReferenceHit expected = testing::IntersectFieldReference(field, ray);
            BoundedFieldHit actual;
            const BoundedFieldStatus status = renderer::TraceBoundedFields(View(field), ray, actual);
            REQUIRE(status != BoundedFieldStatus::StepBudget);
            REQUIRE(status != BoundedFieldStatus::DegenerateNormal);
            if (expected.IsHit == false)
            {
                // Only a ray that passes within the convergence tolerance may report a surface it does not cross.
                if (status == BoundedFieldStatus::Hit)
                {
                    const math::Vector3d local = testing::SolveFieldLocal(
                        field,
                        actual.PositionWorld - testing::ToFieldDouble(field.FieldToWorld.Translation));
                    REQUIRE(math::Abs(renderer::EvaluateBoundedField(field, local)) < DISTANCE_TOLERANCE);
                    ++bandHits;
                }
                continue;
            }
            REQUIRE(status == BoundedFieldStatus::Hit);
            ++hits;
            insideHits += expected.IsFrontFace == true ? 0U : 1U;
            largestSteps = math::Max(largestSteps, actual.Steps);
            const float64 cosine = math::Abs(math::Dot(expected.NormalWorld, ray.DirectionWorld));
            if (cosine > GRAZING_COSINE)
            {
                REQUIRE(math::Abs(actual.DistanceWorld - expected.DistanceWorld) < DISTANCE_TOLERANCE);
                REQUIRE(actual.IsFrontFace == expected.IsFrontFace);
            }
            // The gradient jumps across the edges of the sharp box, so only rounded shapes bound the normal everywhere.
            if (cosine > GRAZING_COSINE && field.Radius > 0)
            {
                REQUIRE(math::Dot(actual.NormalWorld, expected.NormalWorld) > 1 - NORMAL_TOLERANCE);
            }
            REQUIRE(math::Abs(math::Dot(actual.NormalWorld, actual.NormalWorld) - 1) < DISTANCE_TOLERANCE);
        }
    }
    constexpr uint32 MINIMUM_HITS = 8000;
    constexpr uint32 MINIMUM_INSIDE_HITS = 1000;
    CHECK(hits > MINIMUM_HITS);
    CHECK(insideHits > MINIMUM_INSIDE_HITS);
    CHECK(bandHits < RAYS / 100); // ludus-style: magic-number one percent
    // The default budget has room to spare for every shape.
    CHECK(largestSteps < renderer::DEFAULT_BOUNDED_FIELD_STEPS);
}
TEST_CASE("Bounded field marches decide inside, tangent, grazing and clipped rays", "[renderer][bounded-field]")
{
    // A unit cube with corners rounded by a quarter, stretched to half extents 2, 0.25 and 1 along world axes.
    const math::Affine3 stretch{{{4, 0, 0}, {0, 0.5F, 0}, {0, 0, 2}}, {0, 0, 0}};
    const BoundedField field = MakeField({0.25F, 0.25F, 0.25F}, 0.25F, stretch);
    constexpr float64 NEAR = 1e-5;
    const auto trace = [&field](const BoundedFieldRay& ray, BoundedFieldHit& outHit) noexcept {
        return renderer::TraceBoundedFields(View(field), ray, outHit);
    };
    BoundedFieldHit hit;
    REQUIRE(trace({{0, -3, 0}, {0, 1, 0}, 0, UNBOUNDED}, hit) == BoundedFieldStatus::Hit);
    CHECK(math::Abs(hit.DistanceWorld - 2.75) < NEAR);
    CHECK(hit.IsFrontFace == true);
    CHECK(hit.NormalWorld.Y == -1);
    // From the centre the far side answers, as a back face with the same outward normal.
    REQUIRE(trace({{0, 0, 0}, {1, 0, 0}, 0, UNBOUNDED}, hit) == BoundedFieldStatus::Hit);
    CHECK(math::Abs(hit.DistanceWorld - 2) < NEAR);
    CHECK(hit.IsFrontFace == false);
    CHECK(hit.NormalWorld.X == 1);
    // The interval is closed at both ends and clips the entry and the exit.
    CHECK(trace({{0, -3, 0}, {0, 1, 0}, 0, 2.7}, hit) == BoundedFieldStatus::Miss);
    REQUIRE(trace({{0, -3, 0}, {0, 1, 0}, 2.9, UNBOUNDED}, hit) == BoundedFieldStatus::Hit);
    CHECK(math::Abs(hit.DistanceWorld - 3.25) < NEAR);
    CHECK(hit.IsFrontFace == false);
    CHECK(trace({{0, -3, 0}, {0, 1, 0}, 3.3, UNBOUNDED}, hit) == BoundedFieldStatus::Miss);
    CHECK(trace({{0, -3, 0}, {0, -1, 0}, 0, UNBOUNDED}, hit) == BoundedFieldStatus::Miss);
    // A ray that leaves a point of the surface never meets that point again.
    CHECK(trace({{0, 0.25 + NEAR * 2, 0}, {0, 1, 0}, 0, UNBOUNDED}, hit) == BoundedFieldStatus::Miss);

    // A line tangent to a unit sphere: just inside, on it, and just outside. The march converges in every case.
    const BoundedField sphere = MakeField({0, 0, 0}, 1);
    constexpr float64 CLEARANCE = 1e-4;
    const auto graze = [&sphere](float64 height, BoundedFieldHit& outHit) noexcept {
        return renderer::TraceBoundedFields(View(sphere), {{-4, 0, height}, {1, 0, 0}, 0, UNBOUNDED}, outHit);
    };
    constexpr float64 CHORD = 0.05;
    REQUIRE(graze(1 - CLEARANCE, hit) == BoundedFieldStatus::Hit);
    CHECK(math::Abs(hit.DistanceWorld - 4) < CHORD);
    CHECK(hit.NormalWorld.Z > 1 - CHORD);
    REQUIRE(graze(1, hit) == BoundedFieldStatus::Hit);
    CHECK(hit.Steps < renderer::DEFAULT_BOUNDED_FIELD_STEPS);
    CHECK(graze(1 + CLEARANCE, hit) == BoundedFieldStatus::Miss);
    // A line that slides along a face at a height the box does not reach.
    const BoundedField box = MakeField({1, 1, 0.5F}, 0);
    CHECK(renderer::TraceBoundedFields(View(box), {{-4, 0, 0.5 + CLEARANCE}, {1, 0, 0}, 0, UNBOUNDED}, hit) ==
          BoundedFieldStatus::Miss);
    REQUIRE(renderer::TraceBoundedFields(View(box), {{-4, 0, 0.5 - CLEARANCE}, {1, 0, 0}, 0, UNBOUNDED}, hit) ==
            BoundedFieldStatus::Hit);
    CHECK(math::Abs(hit.DistanceWorld - 3) < NEAR);
}
TEST_CASE("A spent step budget is a failure and never a miss", "[renderer][bounded-field]")
{
    constexpr uint32 RAYS = 512;
    constexpr uint32 LARGEST_BUDGET = 12;
    StaticArray<BoundedField, SHAPE_COUNT> shapes = MakeShapes();
    uint32 spent = 0;
    for (usize shape = 0; shape < shapes.GetSize(); ++shape)
    {
        for (uint32 index = 0; index < RAYS; ++index)
        {
            BoundedField field = shapes[shape];
            const BoundedFieldRay ray = MakeRay(field, index);
            BoundedFieldHit full;
            const BoundedFieldStatus expected = renderer::TraceBoundedFields(View(field), ray, full);
            for (uint32 budget = 1; budget <= LARGEST_BUDGET; ++budget)
            {
                CAPTURE(shape, index, budget);
                field.MaximumSteps = budget;
                BoundedFieldHit limited;
                const BoundedFieldStatus status = renderer::TraceBoundedFields(View(field), ray, limited);
                const BoundedFieldStatus visibility = renderer::TestBoundedFieldVisibility(View(field), ray);
                REQUIRE((status == BoundedFieldStatus::StepBudget) == (visibility == BoundedFieldStatus::StepBudget));
                if (status != BoundedFieldStatus::StepBudget)
                {
                    REQUIRE(status == expected);
                    REQUIRE(limited.DistanceWorld == full.DistanceWorld);
                    continue;
                }
                ++spent;
                REQUIRE(limited.Steps <= budget);
                REQUIRE(limited.SourceId == field.SourceId);
                // The certified part of the ray really is clear, up to the rounding of one tangent step.
                CAPTURE(limited.DistanceWorld - full.DistanceWorld);
                REQUIRE((expected != BoundedFieldStatus::Hit ||
                         limited.DistanceWorld <= full.DistanceWorld + STEP_ROUNDING_METRES));
            }
        }
    }
    CHECK(spent > RAYS);
}
TEST_CASE("An undecided field fails a closest query only where it could hide the answer", "[renderer][bounded-field]")
{
    constexpr float64 NEAR = 1e-5;
    // The rounded corner needs several steps; the flat box in front of or behind it needs few.
    BoundedField hard = MakeField({0.5F, 0.5F, 0.5F}, 0.5F, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0, 5, 0}});
    hard.MaximumSteps = 1;
    hard.SourceId = 2;
    const BoundedFieldRay ray{{0.9, 0, 0.9}, {0, 1, 0}, 0, UNBOUNDED};
    BoundedFieldHit hit;
    REQUIRE(renderer::TraceBoundedFields(View(hard), ray, hit) == BoundedFieldStatus::StepBudget);
    CHECK(hit.Index == 0);
    CHECK(hit.SourceId == hard.SourceId);
    const float64 clearWorld = hit.DistanceWorld;
    for (const float32 distance : {2.0F, 9.0F})
    {
        const BoundedField easy =
            MakeField({1, 0.25F, 1}, 0, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0, distance + 0.25F, 0}});
        for (const bool isHardFirst : {false, true})
        {
            CAPTURE(distance, isHardFirst);
            const StaticArray<BoundedField, 2> fields{
                {isHardFirst == true ? hard : easy, isHardFirst == true ? easy : hard}};
            const BorrowedView<const BoundedField> view{fields.GetData(), fields.GetSize()};
            const BoundedFieldStatus status = renderer::TraceBoundedFields(view, ray, hit);
            if (static_cast<float64>(distance) < clearWorld)
            {
                REQUIRE(status == BoundedFieldStatus::Hit);
                CHECK(hit.SourceId == easy.SourceId);
                CHECK(math::Abs(hit.DistanceWorld - static_cast<float64>(distance)) < NEAR);
            }
            else
            {
                REQUIRE(status == BoundedFieldStatus::StepBudget);
                CHECK(hit.SourceId == hard.SourceId);
            }
            // One certified blocker is enough for a shadow ray, wherever the undecided march stopped.
            CHECK(renderer::TestBoundedFieldVisibility(view, ray) == BoundedFieldStatus::Hit);
        }
    }
    CHECK(renderer::TestBoundedFieldVisibility(View(hard), ray) == BoundedFieldStatus::StepBudget);
}
TEST_CASE("A sheet without thickness blocks light but has no normal", "[renderer][bounded-field]")
{
    const BoundedField sheet = MakeField({1, 1, 0}, 0);
    const BoundedFieldRay ray{{0.25, 0.25, 3}, {0, 0, -1}, 0, UNBOUNDED};
    BoundedFieldHit hit;
    REQUIRE(renderer::TraceBoundedFields(View(sheet), ray, hit) == BoundedFieldStatus::DegenerateNormal);
    CHECK(hit.SourceId == sheet.SourceId);
    CHECK(hit.NormalWorld == math::Vector3d{});
    CHECK(renderer::TestBoundedFieldVisibility(View(sheet), ray) == BoundedFieldStatus::Hit);
    // A radius the march can resolve restores the normal.
    BoundedField plate = sheet;
    plate.Radius = 0.01F;
    REQUIRE(renderer::TraceBoundedFields(View(plate), ray, hit) == BoundedFieldStatus::Hit);
    CHECK(hit.NormalWorld.Z == 1);
}
TEST_CASE("Equal bounded field distances resolve to the smaller source", "[renderer][bounded-field]")
{
    BoundedField high = MakeField({1, 1, 1}, 0);
    BoundedField low = high;
    high.SourceId = 9;
    low.SourceId = 4;
    const BoundedFieldRay ray{{0, 0, 5}, {0, 0, -1}, 0, UNBOUNDED};
    for (const bool isLowFirst : {false, true})
    {
        const StaticArray<BoundedField, 2> fields{{isLowFirst == true ? low : high, isLowFirst == true ? high : low}};
        BoundedFieldHit hit;
        REQUIRE(renderer::TraceBoundedFields({fields.GetData(), fields.GetSize()}, ray, hit) ==
                BoundedFieldStatus::Hit);
        CHECK(hit.SourceId == low.SourceId);
    }
}
TEST_CASE("Bounded field admission rejects malformed shapes and materials", "[renderer][bounded-field]")
{
    using renderer::BoundedFieldError;
    const testing::MixedQueryScene source;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    renderer::SceneShaderDiagnostics diagnostics;
    BoundedField valid = MakeField({0.5F, 0.25F, 0}, 0.125F, {{{0, 2, 0}, {-1, 0, 0}, {0, 0, 1}}, {1, 2, 3}});
    valid.MaterialIndex = testing::MixedQueryScene::Green;
    valid.SourceId = (uint64{5} << 32U) | 7U;
    REQUIRE(renderer::IsBoundedFieldValid(valid) == true);
    CHECK(renderer::GetBoundedFieldExtent(valid) == math::Vector3{0.625F, 0.375F, 0.125F});

    StaticArray<BoundedField, 9> malformed{};
    for (BoundedField& field : malformed)
    {
        field = valid;
    }
    usize next = 0;
    malformed[next++].SourceId = 0;
    malformed[next++].HalfExtent.Y = -1;
    malformed[next++].Radius = -0.5F;
    malformed[next].HalfExtent = {};
    malformed[next++].Radius = 0;
    malformed[next++].HalfExtent.X = std::numeric_limits<float32>::infinity();
    malformed[next++].FieldToWorld.Columns[1] = {0, 4, 0};
    malformed[next++].FieldToWorld.Translation.X = std::numeric_limits<float32>::quiet_NaN();
    malformed[next++].MaximumSteps = 0;
    malformed[next++].MaximumSteps = renderer::MAX_BOUNDED_FIELD_STEPS + 1;
    REQUIRE(next == malformed.GetSize());
    for (usize index = 0; index < malformed.GetSize(); ++index)
    {
        CAPTURE(index);
        CHECK(renderer::IsBoundedFieldValid(malformed[index]) == false);
        BoundedFieldHit hit;
        CHECK(renderer::TraceBoundedFields(View(malformed[index]), {{0, 0, 9}, {0, 0, -1}, 0, UNBOUNDED}, hit) ==
              BoundedFieldStatus::Miss);
        CHECK(Build(source, View(malformed[index]), false, diagnostics, job) == rhi::RasterStatus::InvalidDescription);
        CHECK(diagnostics.FieldError == BoundedFieldError::Shape);
        CHECK(diagnostics.ErrorSourceId == malformed[index].SourceId);
        CHECK(job.Get() == nullptr);
    }
    BoundedField unlit = valid;
    unlit.MaterialIndex = testing::MixedQueryScene::MaterialCount;
    CHECK(Build(source, View(unlit), false, diagnostics, job) == rhi::RasterStatus::InvalidDescription);
    CHECK(diagnostics.FieldError == BoundedFieldError::MissingMaterial);
    CHECK(diagnostics.ErrorMaterial == unlit.MaterialIndex);
    for (const uint32 material : {uint32{testing::MixedQueryScene::Masked}, uint32{testing::MixedQueryScene::Lamp}})
    {
        unlit.MaterialIndex = material;
        CHECK(Build(source, View(unlit), false, diagnostics, job) == rhi::RasterStatus::Unsupported);
        CHECK(diagnostics.FieldError == BoundedFieldError::UnsupportedMaterial);
    }
    Array<BoundedField> many;
    REQUIRE(many.TryResize(renderer::MAX_BOUNDED_FIELDS + 1) == true);
    CHECK(Build(source, many.AsView(), false, diagnostics, job) == rhi::RasterStatus::CapacityExceeded);
    CHECK(diagnostics.FieldError == BoundedFieldError::Capacity);
    REQUIRE(job.Get() == nullptr);

    REQUIRE(Build(source, View(valid), false, diagnostics, job) == rhi::RasterStatus::Ready);
    CHECK(diagnostics.FieldError == BoundedFieldError::None);
    REQUIRE(job->FieldWords.GetSize() == 1 + LUDUS_FIELD_WORDS);
    const math::Vector4& directory = job->FieldWords[0];
    CHECK(std::bit_cast<uint32>(directory.X) == 1);
    CHECK(std::bit_cast<uint32>(directory.Y) ==
          testing::MixedQueryScene::MESH_COUNT + testing::MixedQueryScene::ANALYTIC_COUNT);
    const math::Vector4& identity = job->FieldWords[1 + LUDUS_FIELD_SOURCE_WORD];
    CHECK(std::bit_cast<uint32>(identity.X) == 7);
    CHECK(std::bit_cast<uint32>(identity.Y) == 5);
    const uint32 surface = std::bit_cast<uint32>(identity.Z);
    REQUIRE(surface < job->Scene.InstanceCount);
    CHECK(job->Scene.Instances[surface].SourceId == valid.SourceId);
    CHECK(job->Scene.Instances[surface].Surface->Bsdf.BaseColor ==
          source.Materials[testing::MixedQueryScene::Green].BaseColor);
    CHECK(std::bit_cast<uint32>(job->FieldWords[1 + LUDUS_FIELD_MATERIAL_KIND_WORD].X) ==
          LUDUS_SCENE_MATERIAL_KIND_ASSIGNED);
    // A diagnostic scene keeps the field and draws the error material.
    job = {};
    REQUIRE(Build(source, View(unlit), true, diagnostics, job) == rhi::RasterStatus::Ready);
    CHECK(diagnostics.FieldError == BoundedFieldError::UnsupportedMaterial);
    CHECK(std::bit_cast<uint32>(job->FieldWords[1 + LUDUS_FIELD_MATERIAL_KIND_WORD].X) ==
          LUDUS_SCENE_MATERIAL_KIND_ERROR);
}
