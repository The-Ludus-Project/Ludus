// Offline admission experiment for #1374. The benchmark consumes one geometry
// include from Benedikt Bitterli's CC0 Hair Curls scene, without opening a renderer.
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, pbrt-v4 Input File Format,
// https://pbrt.org/fileformat-v4#curve, for the cylindrical cubic B-spline and width
// representation. This reader accepts only the shape records used by Hair Curls.
#include "../shaders/renderer_gpu_preview_layout.h"
#include "../src/internal/reference_strand_scene.h"

#include "importers/pbrt/pbrt_tokenizer.h"
#include "importers/source_resolver.h"
#include "native_files.h"

#include <ludus/content/content.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/cubic.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <string_view>
#include <utility>

namespace
{
using namespace ludus::foundation;
namespace scene_cook = ludus::content::scene_cook;
namespace importers = scene_cook::importers;
namespace pbrt = importers::pbrt;
namespace reference = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;

constexpr usize CONTROL_CAPACITY = 128;
constexpr usize GROOM_STRAND_LIMIT = 10000;
constexpr usize CUBIC_DEGREE = 3;
constexpr usize CUBIC_CONTROL_COUNT = CUBIC_DEGREE + 1;
constexpr usize MAX_SUBDIVISION_DEPTH = 12;
constexpr float32 CHORD_ERROR_IN_RADII = 0.25F;
constexpr usize COARSE_PROXY_SIDES = 4;
constexpr usize FINE_PROXY_SIDES = 8;
constexpr uint64 GEOMETRY_BUDGET_BYTES = uint64{1} << 30;
constexpr uint64 PACKED_TRIANGLE_BYTES = LUDUS_GPU_PREVIEW_TRIANGLE_WORDS * sizeof(math::Vector4);
constexpr uint32 FIRST_CAP = 1;
constexpr uint32 LAST_CAP = 1U << 1;

using CompactSpan = reference::ReferenceStrandSpan;

struct CompactGroom final
{
    Array<CompactSpan> Spans;
    Array<math::Aabb3> Bounds;
};

// The experiment holds both host input arrays and their device copies. The
// backend's hierarchy and build scratch require separate measurements.
constexpr uint64 GEOMETRY_INPUT_BYTES_PER_SPAN = 2 * (sizeof(CompactSpan) + sizeof(math::Aabb3));

using ControlPoints = StaticArray<math::Vector3, CONTROL_CAPACITY>;

struct StrandInput final
{
    const ControlPoints& Controls;
    usize SpanCount;
    float32 Radius;
    uint32 Index;
};

struct GroomCounts final
{
    uint64 Strands = 0;
    uint64 Spans = 0;
    uint64 Segments = 0;
};

struct ProxySize final
{
    uint64 Triangles = 0;
    uint64 PackedTriangleBytes = 0;
};

// An indexed tube uses two triangles per side per longitudinal segment. Caps are
// flat polygon fans, triangulated without creating center vertices.
[[nodiscard]] constexpr ProxySize ComputeProxySize(GroomCounts counts, usize sides) noexcept
{
    const uint64 triangles = 2 * sides * counts.Segments + 2 * (sides - 2) * counts.Strands;
    return {triangles, triangles * PACKED_TRIANGLE_BYTES};
}

[[nodiscard]] constexpr math::CubicBezier3 ConvertSpan(const ControlPoints& controls, usize index) noexcept
{
    constexpr float32 MIDDLE_WEIGHT = 4;
    constexpr float32 SUM_OF_WEIGHTS = MIDDLE_WEIGHT + 2;
    constexpr float32 INTERIOR_DIVISOR = 3;
    const math::Vector3 first = controls[index];
    const math::Vector3 second = controls[index + 1];
    const math::Vector3 third = controls[index + 2];
    const math::Vector3 fourth = controls[index + CUBIC_DEGREE];
    return {{
        (first + MIDDLE_WEIGHT * second + third) / SUM_OF_WEIGHTS,
        (2 * second + third) / INTERIOR_DIVISOR,
        (second + 2 * third) / INTERIOR_DIVISOR,
        (second + MIDDLE_WEIGHT * third + fourth) / SUM_OF_WEIGHTS,
    }};
}

[[nodiscard]] bool
CountSegments(const math::CubicBezier3& span, float32 errorLimit, usize depth, uint64& inoutCount) noexcept
{
    constexpr float32 ONE_THIRD = 1.0F / CUBIC_DEGREE;
    // The difference from the chord at equal u is itself a cubic Bezier:
    // its endpoints are zero and its inner controls bound the deviation.
    const math::Vector3 chord = span.Control[CUBIC_DEGREE] - span.Control[0];
    const math::Vector3 firstDeviation = span.Control[1] - (span.Control[0] + ONE_THIRD * chord);
    const math::Vector3 secondDeviation = span.Control[2] - (span.Control[0] + 2 * ONE_THIRD * chord);
    if (math::Max(math::Length(firstDeviation), math::Length(secondDeviation)) <= errorLimit)
    {
        ++inoutCount;
        return true;
    }
    if (depth == MAX_SUBDIVISION_DEPTH)
    {
        return false;
    }
    math::CubicBezier3 left;
    math::CubicBezier3 right;
    return math::TrySplitCubic(span, 0.5, left, right) == math::MathStatus::Success &&
           CountSegments(left, errorLimit, depth + 1, inoutCount) == true &&
           CountSegments(right, errorLimit, depth + 1, inoutCount) == true;
}

void RequireToken(pbrt::Tokenizer& inoutTokens, pbrt::TokenKind kind, std::string_view text = {})
{
    REQUIRE(inoutTokens.GetCurrent().Kind == kind);
    if (text.empty() == false)
    {
        REQUIRE(inoutTokens.GetCurrent().Text.GetView() == text);
    }
    REQUIRE(inoutTokens.Advance() == pbrt::TokenizerStatus::Ok);
}

[[nodiscard]] float32 ReadNumber(pbrt::Tokenizer& inoutTokens)
{
    const pbrt::Token& token = inoutTokens.GetCurrent();
    float64 value = 0;
    REQUIRE(token.Kind == pbrt::TokenKind::Number);
    REQUIRE(importers::ParseNumber(token.Text.GetView(), value) == true);
    REQUIRE(inoutTokens.Advance() == pbrt::TokenizerStatus::Ok);
    return static_cast<float32>(value);
}

template <typename AcceptStrand>
[[nodiscard]] usize ReadGroom(importers::ByteSource& inoutSource, const AcceptStrand& acceptStrand)
{
    pbrt::Tokenizer tokens(inoutSource);
    REQUIRE(tokens.Advance() == pbrt::TokenizerStatus::Ok);
    usize strands = 0;
    while (tokens.GetCurrent().Kind != pbrt::TokenKind::End)
    {
        INFO("Source line " << tokens.GetCurrent().Line);
        REQUIRE(strands < GROOM_STRAND_LIMIT);
        RequireToken(tokens, pbrt::TokenKind::Word, "Shape");
        RequireToken(tokens, pbrt::TokenKind::String, "curve");
        RequireToken(tokens, pbrt::TokenKind::String, "string type");
        RequireToken(tokens, pbrt::TokenKind::OpenBracket);
        RequireToken(tokens, pbrt::TokenKind::String, "cylinder");
        RequireToken(tokens, pbrt::TokenKind::CloseBracket);
        RequireToken(tokens, pbrt::TokenKind::String, "string basis");
        RequireToken(tokens, pbrt::TokenKind::OpenBracket);
        RequireToken(tokens, pbrt::TokenKind::String, "bspline");
        RequireToken(tokens, pbrt::TokenKind::CloseBracket);
        RequireToken(tokens, pbrt::TokenKind::String, "point3 P");
        RequireToken(tokens, pbrt::TokenKind::OpenBracket);
        ControlPoints controls;
        usize controlCount = 0;
        while (tokens.GetCurrent().Kind != pbrt::TokenKind::CloseBracket)
        {
            REQUIRE(controlCount < CONTROL_CAPACITY);
            const float32 x = ReadNumber(tokens);
            const float32 y = ReadNumber(tokens);
            const float32 z = ReadNumber(tokens);
            controls[controlCount] = {x, y, z};
            ++controlCount;
        }
        REQUIRE(controlCount >= CUBIC_CONTROL_COUNT);
        RequireToken(tokens, pbrt::TokenKind::CloseBracket);
        RequireToken(tokens, pbrt::TokenKind::String, "float width");
        RequireToken(tokens, pbrt::TokenKind::OpenBracket);
        const float32 radius = 0.5F * ReadNumber(tokens);
        RequireToken(tokens, pbrt::TokenKind::CloseBracket);
        REQUIRE(math::IsFinite(radius) == true);
        REQUIRE(radius > 0);
        const StrandInput strand
        {
            .Controls = controls,
            .SpanCount = controlCount - CUBIC_DEGREE,
            .Radius = radius,
            .Index = static_cast<uint32>(strands),
        };
        if (acceptStrand(strand) == false)
        {
            return 0;
        }
        ++strands;
    }
    REQUIRE(strands != 0);
    return strands;
}

[[nodiscard]] GroomCounts CountGroom(importers::ByteSource& inoutSource, bool shouldCountProxy = true)
{
    GroomCounts counts;
    counts.Strands = ReadGroom(inoutSource, [&](const StrandInput& strand) {
        counts.Spans += strand.SpanCount;
        if (shouldCountProxy == false)
        {
            return true;
        }
        for (usize span = 0; span < strand.SpanCount; ++span)
        {
            REQUIRE(CountSegments(ConvertSpan(strand.Controls, span),
                                  strand.Radius * CHORD_ERROR_IN_RADII,
                                  0,
                                  counts.Segments) == true);
        }
        return true;
    });
    return counts;
}

[[nodiscard]] bool
TryCookCompactGroom(importers::ByteSource& inoutSource, usize spanCount, uint64 byteBudget, CompactGroom& inoutActive)
{
    const uint64 activeInputs =
        inoutActive.Spans.GetCapacity() * sizeof(CompactSpan) + inoutActive.Bounds.GetCapacity() * sizeof(math::Aabb3);
    if (activeInputs > byteBudget || spanCount > (byteBudget - activeInputs) / GEOMETRY_INPUT_BYTES_PER_SPAN)
    {
        return false;
    }
    CompactGroom candidate;
    if (candidate.Spans.TryEnsureCapacity(spanCount) == false || candidate.Bounds.TryEnsureCapacity(spanCount) == false)
    {
        return false;
    }
    const usize strands = ReadGroom(inoutSource, [&](const StrandInput& strand) {
        if (strand.SpanCount > spanCount - candidate.Spans.GetSize())
        {
            return false;
        }
        for (usize index = 0; index < strand.SpanCount; ++index)
        {
            const uint32 firstCap = index == 0 ? FIRST_CAP : 0;
            const uint32 lastCap = index + 1 == strand.SpanCount ? LAST_CAP : 0;
            const CompactSpan span
            {
                .CurveWorld = ConvertSpan(strand.Controls, index),
                .StartRadiusWorld = strand.Radius,
                .EndRadiusWorld = strand.Radius,
                .Strand = strand.Index,
                .Caps = firstCap | lastCap,
            };
            math::Aabb3 bounds;
            if (reference::TryBoundReferenceStrand(span, bounds) == false || candidate.Spans.TryAdd(span) == false ||
                candidate.Bounds.TryAdd(bounds) == false)
            {
                return false;
            }
        }
        return true;
    });
    if (strands == 0 || candidate.Spans.GetSize() != spanCount)
    {
        return false;
    }
    inoutActive = std::move(candidate);
    return true;
}
} // namespace

TEST_CASE("Strand proxy preflight counts a straight spline and its flat caps", "[renderer][strand-proxy]")
{
    constexpr char SOURCE[] =
        R"(Shape "curve" "string type" ["cylinder"] "string basis" ["bspline"]
          "point3 P" [0 0 0 0 1 0 0 2 0 0 3 0 0 4 0] "float width" [0.2])";
    importers::MemoryByteSource source({reinterpret_cast<const uint8*>(SOURCE), sizeof(SOURCE) - 1});
    const GroomCounts counts = CountGroom(source);
    CHECK(counts.Strands == 1);
    CHECK(counts.Spans == 2);
    CHECK(counts.Segments == 2);
    CHECK(ComputeProxySize(counts, COARSE_PROXY_SIDES).Triangles == 20);
    CHECK(ComputeProxySize(counts, FINE_PROXY_SIDES).Triangles == 44);
}

TEST_CASE("Strand proxy preflight subdivides a curved spline", "[renderer][strand-proxy]")
{
    constexpr char SOURCE[] =
        R"(Shape "curve" "string type" ["cylinder"] "string basis" ["bspline"]
          "point3 P" [0 0 0 0 1 0 1 2 0 2 2 0] "float width" [0.2])";
    importers::MemoryByteSource source({reinterpret_cast<const uint8*>(SOURCE), sizeof(SOURCE) - 1});
    const GroomCounts counts = CountGroom(source);
    CHECK(counts.Strands == 1);
    CHECK(counts.Spans == 1);
    CHECK(counts.Segments == 4);
}

TEST_CASE("Hair Curls black lock exceeds the packed triangle geometry cap", "[.strand-proxy-asset]")
{
    const char* pathOrNull = std::getenv("LUDUS_HAIR_CURLS_GEOMETRY");
    REQUIRE(pathOrNull != nullptr);
    scene_cook::detail::SequentialFile file;
    REQUIRE(file.Open(pathOrNull) == ludus::content::Status::Ok);
    importers::FileByteSource source(file);
    const uint64 start = time::NowTicks();
    const GroomCounts counts = CountGroom(source);
    CAPTURE(counts.Strands, counts.Spans, counts.Segments);
    REQUIRE(counts.Strands == GROOM_STRAND_LIMIT);
    REQUIRE(counts.Spans == 640000);

    const uint64 preflightNanoseconds = time::NowTicks() - start;
    for (const usize sides : {COARSE_PROXY_SIDES, FINE_PROXY_SIDES})
    {
        GroomCounts oneSegmentPerSpan = counts;
        oneSegmentPerSpan.Segments = counts.Spans;
        const ProxySize minimum = ComputeProxySize(oneSegmentPerSpan, sides);
        const ProxySize refined = ComputeProxySize(counts, sides);
        CAPTURE(sides, preflightNanoseconds, GEOMETRY_BUDGET_BYTES);
        CAPTURE(minimum.Triangles, minimum.PackedTriangleBytes, refined.Triangles, refined.PackedTriangleBytes);
        CHECK(minimum.PackedTriangleBytes > GEOMETRY_BUDGET_BYTES);
        CHECK(refined.PackedTriangleBytes >= minimum.PackedTriangleBytes);
        WARN("Rejected Hair Curls lock: sides="
             << sides << " strands=" << counts.Strands << " spans=" << counts.Spans << " segments=" << counts.Segments
             << " preflight_ns=" << preflightNanoseconds << " minimum_triangles=" << minimum.Triangles
             << " minimum_packed_triangle_bytes=" << minimum.PackedTriangleBytes << " refined_triangles="
             << refined.Triangles << " refined_packed_triangle_bytes=" << refined.PackedTriangleBytes
             << " budget_bytes=" << GEOMETRY_BUDGET_BYTES);
    }
}

TEST_CASE("Compact strand cook keeps stable IDs and preserves accepted data on rejection", "[renderer][strand-proxy]")
{
    constexpr char SOURCE[] =
        R"(Shape "curve" "string type" ["cylinder"] "string basis" ["bspline"]
          "point3 P" [0 0 0 0 1 0 0 2 0 0 3 0 0 4 0] "float width" [0.2]
          Shape "curve" "string type" ["cylinder"] "string basis" ["bspline"]
          "point3 P" [2 0 0 2 1 0 2 2 0 2 3 0] "float width" [0.2])";
    const BorrowedView<const uint8> bytes{reinterpret_cast<const uint8*>(SOURCE), sizeof(SOURCE) - 1};
    importers::MemoryByteSource input(bytes);
    constexpr usize SPANS = 3;
    CompactGroom groom;
    REQUIRE(TryCookCompactGroom(input, SPANS, SPANS * GEOMETRY_INPUT_BYTES_PER_SPAN, groom) == true);
    REQUIRE(groom.Spans.GetSize() == SPANS);
    REQUIRE(groom.Bounds.GetSize() == SPANS);
    CHECK(groom.Spans[0].Caps == FIRST_CAP);
    CHECK(groom.Spans[1].Caps == LAST_CAP);
    CHECK(groom.Spans[2].Caps == (FIRST_CAP | LAST_CAP));
    CHECK(groom.Spans[1].Strand == 0);
    CHECK(groom.Spans[2].Strand == 1);
    CHECK(groom.Bounds[2].Min.X < 1.9F);
    CHECK(groom.Bounds[2].Max.X > 2.1F);
    CHECK(groom.Bounds[2].Min.Y < 0.9F);
    CHECK(groom.Bounds[2].Max.Y > 2.1F);
    const CompactSpan* accepted = groom.Spans.GetData();
    importers::MemoryByteSource overBudget(bytes);
    CHECK(TryCookCompactGroom(overBudget, SPANS, SPANS * GEOMETRY_INPUT_BYTES_PER_SPAN, groom) == false);
    CHECK(groom.Spans.GetData() == accepted);
    importers::MemoryByteSource wrongCount(bytes);
    CHECK(TryCookCompactGroom(wrongCount, SPANS - 1, GEOMETRY_BUDGET_BYTES, groom) == false);
    CHECK(groom.Spans.GetData() == accepted);
}

TEST_CASE("Pack compact Hair Curls spans and conservative procedural bounds", "[.strand-compact-asset]")
{
    const char* pathOrNull = std::getenv("LUDUS_HAIR_CURLS_GEOMETRY");
    REQUIRE(pathOrNull != nullptr);
    scene_cook::detail::SequentialFile countFile;
    REQUIRE(countFile.Open(pathOrNull) == ludus::content::Status::Ok);
    importers::FileByteSource countSource(countFile);
    const uint64 start = time::NowTicks();
    const GroomCounts counts = CountGroom(countSource, false);
    REQUIRE(counts.Strands == GROOM_STRAND_LIMIT);
    REQUIRE(counts.Spans == 640000);
    const uint64 countNanoseconds = time::NowTicks() - start;
    scene_cook::detail::SequentialFile cookFile;
    REQUIRE(cookFile.Open(pathOrNull) == ludus::content::Status::Ok);
    importers::FileByteSource cookSource(cookFile);
    CompactGroom groom;
    const uint64 cookStart = time::NowTicks();
    REQUIRE(TryCookCompactGroom(cookSource, counts.Spans, GEOMETRY_BUDGET_BYTES, groom) == true);
    const uint64 cookNanoseconds = time::NowTicks() - cookStart;
    REQUIRE(groom.Spans.GetSize() == counts.Spans);
    REQUIRE(groom.Bounds.GetSize() == counts.Spans);
    const usize spanBytes = groom.Spans.GetCapacity() * sizeof(CompactSpan);
    const usize boundsBytes = groom.Bounds.GetCapacity() * sizeof(math::Aabb3);
    WARN("Packed Hair Curls lock: strands="
         << counts.Strands << " spans=" << counts.Spans << " count_ns=" << countNanoseconds
         << " cook_ns=" << cookNanoseconds << " host_span_bytes=" << spanBytes << " host_aabb_bytes=" << boundsBytes
         << " host_and_reserved_device_input_bytes=" << 2 * (spanBytes + boundsBytes));

    reference::ReferenceStrandScene scene;
    const usize sourceBytes = spanBytes + boundsBytes;
    // Include the retained offline cook while the renderer copies and builds
    // its candidate. The trace then uses only the published compact BVH.
    const uint64 buildStart = time::NowTicks();
    REQUIRE(reference::BuildReferenceStrandScene({groom.Spans.GetData(), groom.Spans.GetSize()},
                                                 GEOMETRY_BUDGET_BYTES - sourceBytes,
                                                 scene) == rhi::RasterStatus::Ready);
    const uint64 buildNanoseconds = time::NowTicks() - buildStart;
    constexpr usize TRACE_SIDE = 16;
    constexpr float32 CAMERA_PADDING_WORLD = 1;
    const math::Vector3 lowerWorld = scene.Bounds.Min;
    const math::Vector3 upperWorld = scene.Bounds.Max;
    const float32 rayRangeWorld = upperWorld.Z - lowerWorld.Z + 2 * CAMERA_PADDING_WORLD;
    usize hits = 0;
    usize unresolved = 0;
    const uint64 traceStart = time::NowTicks();
    for (usize y = 0; y < TRACE_SIDE; ++y)
    {
        for (usize x = 0; x < TRACE_SIDE; ++x)
        {
            const float32 u = (float32(x) + 0.5F) / TRACE_SIDE;
            const float32 v = (float32(y) + 0.5F) / TRACE_SIDE;
            const math::Vector3 originWorld{math::Lerp(lowerWorld.X, upperWorld.X, u),
                                            math::Lerp(lowerWorld.Y, upperWorld.Y, v),
                                            lowerWorld.Z - CAMERA_PADDING_WORLD};
            const reference::ReferenceStrandRay ray
            {
                .RayWorld = { .Origin = originWorld, .Direction = {0, 0, 1} },
                .MaximumDistanceWorld = rayRangeWorld,
            };
            reference::ReferenceStrandHit hit;
            const reference::ReferenceStrandIntersection status = reference::TraceReferenceStrandScene(scene, ray, hit);
            hits += status == reference::ReferenceStrandIntersection::Hit ? 1U : 0U;
            unresolved += status == reference::ReferenceStrandIntersection::Unresolved ? 1U : 0U;
        }
    }
    const uint64 traceNanoseconds = time::NowTicks() - traceStart;
    const usize packedBytes = reference::GetReferenceStrandSceneWordCount(scene) * sizeof(math::Vector4);
    const usize peakWithUploadAllowance = sourceBytes + scene.PeakBuildBytes + 2 * packedBytes;
    CHECK(peakWithUploadAllowance <= GEOMETRY_BUDGET_BYTES);
    CHECK(hits > 0);
    WARN("Hair Curls compact CPU BVH: nodes="
         << scene.Nodes.GetSize() << " build_ns=" << buildNanoseconds << " retained_host_bytes=" << scene.ResidentBytes
         << " incremental_peak_host_bytes=" << sourceBytes + scene.PeakBuildBytes << " rays=" << TRACE_SIDE * TRACE_SIDE
         << " packed_device_words_bytes=" << packedBytes
         << " peak_with_upload_allowance_bytes=" << peakWithUploadAllowance << " hits=" << hits
         << " unresolved=" << unresolved << " trace_ns=" << traceNanoseconds);
}
