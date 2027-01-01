#include "../src/internal/directional_near_cascade.h"
#include "../src/internal/raster_mesh_light_grid.h"
#include "../src/internal/raster_mesh_light_shadows.h"
#include "../src/internal/raster_mesh_lights.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/deferred_layout.h>
#include <ludus/graphics/renderer/renderer.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace internal = renderer::internal;
constexpr usize CORNER_COUNT = 3;
constexpr uint32 CASTER_CORNER = renderer::MESH_LIGHT_POLYGON_HEADER_WORDS + renderer::MESH_LIGHT_SHADOW_CASTER_CORNER;
/// Distance between emitters placed far enough apart that they never share a caster, in metres.
constexpr float32 SEPARATION_METERS = 4;
/// Empty receiver bounds, which leave each caster's range at its members' culling reach.
constexpr math::Aabb3 NO_RECEIVER_BOUNDS = math::EmptyAabb3();
/// The axis of each cube face: +X, -X, +Y, -Y, +Z, -Z.
constexpr StaticArray<math::Vector3, renderer::MESH_LIGHT_SHADOW_FACE_COUNT> FACE_FORWARD_WORLD{
    {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
/// Deterministic uniform values in [0, 1).
struct Sequence final
{
    uint32 State = 0x12345678U;
    float32 Next() noexcept
    {
        State = State * 1664525U + 1013904223U;
        return static_cast<float32>(State >> 8U) / static_cast<float32>(1U << 24U);
    }
};
/// One triangle record facing normalWorld, centred near centerWorld, with its bound word (deferred_layout.h).
void AddTriangle(Array<math::Vector4>& inoutWords,
                 math::Vector3 centerWorld,
                 float32 size,
                 math::Vector3 normalWorld,
                 math::Vector3 emission,
                 bool isTwoSided)
{
    // Two in-plane axes perpendicular to the normal.
    const math::Vector3 helperWorld = math::Abs(normalWorld.Z) < .9F ? math::Vector3{0, 0, 1} : math::Vector3{1, 0, 0};
    math::Vector3 tangentWorld;
    REQUIRE(math::TryNormalize(math::Cross(helperWorld, normalWorld), tangentWorld) == math::MathStatus::Success);
    const math::Vector3 bitangentWorld = math::Cross(normalWorld, tangentWorld);
    StaticArray<math::Vector3, CORNER_COUNT> cornersWorld{{centerWorld - tangentWorld * size - bitangentWorld * size,
                                                           centerWorld + tangentWorld * size - bitangentWorld * size,
                                                           centerWorld + bitangentWorld * size}};
    // Counter-clockwise about the normal.
    if (math::Dot(math::Cross(cornersWorld[1] - cornersWorld[0], cornersWorld[2] - cornersWorld[0]), normalWorld) < 0)
    {
        const math::Vector3 first = cornersWorld[1];
        cornersWorld[1] = cornersWorld[2];
        cornersWorld[2] = first;
    }
    const math::Vector3 centroidWorld = (cornersWorld[0] + cornersWorld[1] + cornersWorld[2]) * (1.0F / CORNER_COUNT);
    float32 radius = 0;
    for (const math::Vector3& cornerWorld : cornersWorld)
    {
        radius = math::Max(radius, math::Length(cornerWorld - centroidWorld));
    }
    const float32 area =
        math::Length(math::Cross(cornersWorld[1] - cornersWorld[0], cornersWorld[2] - cornersWorld[0])) * 0.5F;
    REQUIRE(inoutWords.TryAdd({normalWorld.X, normalWorld.Y, normalWorld.Z, isTwoSided == true ? 1.0F : 0.0F}) == true);
    REQUIRE(inoutWords.TryAdd({emission.X, emission.Y, emission.Z, static_cast<float32>(CORNER_COUNT)}) == true);
    REQUIRE(inoutWords.TryAdd({centroidWorld.X, centroidWorld.Y, centroidWorld.Z, radius}) == true);
    for (usize corner = 0; corner < CORNER_COUNT; ++corner)
    {
        REQUIRE(
            inoutWords.TryAdd(
                {cornersWorld[corner].X, cornersWorld[corner].Y, cornersWorld[corner].Z, corner == 0 ? area : 0.0F}) ==
            true);
    }
}
/// The caster key (caster plus one) of the record-th triangle in a list of triangle records.
uint32 GetCasterKey(const Array<math::Vector4>& words, usize record)
{
    return static_cast<uint32>(
        words[record * (renderer::MESH_LIGHT_POLYGON_HEADER_WORDS + CORNER_COUNT) + CASTER_CORNER].W);
}
} // namespace

TEST_CASE("punctual shadow admission preserves mesh tiles and skips lights that cannot fit",
          "[mesh-light-shadows][punctual-shadows]")
{
    constexpr uint32 RESERVED_SQUARES = internal::MAX_RESERVED_SHADOW_SQUARES - 1;
    constexpr uint32 CELLS_PER_SIDE = internal::DIRECTIONAL_SHADOW_TEXELS / renderer::MIN_MESH_LIGHT_SHADOW_FACE_TEXELS;
    constexpr uint32 CUBE_FACES = renderer::MESH_LIGHT_SHADOW_FACE_COUNT;
    constexpr uint32 MESH_CASTERS = CELLS_PER_SIDE * CELLS_PER_SIDE / CUBE_FACES;
    constexpr uint32 NEGATIVE_Z_FACE = CUBE_FACES - 1;
    Array<internal::MeshLightShadowCaster> casters;
    REQUIRE(casters.TryResize(MESH_CASTERS) == true);
    for (internal::MeshLightShadowCaster& caster : casters)
    {
        caster.FaceMask = (1U << CUBE_FACES) - 1;
    }

    StaticArray<renderer::DirectLight, 2> lights{};
    lights[0].Kind = renderer::LightKind::Point;
    lights[1].Kind = renderer::LightKind::Spot;
    lights[1].Direction = {0, 0, -1};
    lights[1].InnerCos = 1;
    lights[1].OuterCos = 0.99F;

    StaticArray<uint32, renderer::MAX_DIRECT_LIGHTS> casterKeys{};
    uint32 unshadowed = 0;
    REQUIRE(internal::AppendRasterPunctualShadowCasters(lights.AsView(),
                                                        RESERVED_SQUARES,
                                                        casters,
                                                        casterKeys,
                                                        unshadowed,
                                                        true) == rhi::RasterStatus::Ready);
    CHECK(unshadowed == 1);
    CHECK(casterKeys[0] == 0);
    CHECK(casterKeys[1] == MESH_CASTERS + 1);
    REQUIRE(casters.GetSize() == MESH_CASTERS + 1);
    CHECK(casters[MESH_CASTERS].FaceMask == (1U << NEGATIVE_Z_FACE));
    CHECK(internal::AllocateRasterMeshLightShadowFaces(casters,
                                                       renderer::MESH_LIGHT_SHADOW_ATLAS_TEXELS,
                                                       { .ReservedSquareCount = RESERVED_SQUARES }) == true);
}

TEST_CASE("one point floor face spends spare atlas space after light and near tile admission",
          "[mesh-light-shadows][punctual-shadows]")
{
    constexpr uint32 FLOOR_FACE = 3;
    constexpr uint32 ATLAS = renderer::MESH_LIGHT_SHADOW_ATLAS_TEXELS;
    constexpr uint32 LARGE = renderer::MAX_MESH_LIGHT_SHADOW_FACE_TEXELS;
    constexpr uint32 BASE = LARGE / 2;
    constexpr usize LIGHT_COUNT = 3;
    StaticArray<renderer::DirectLight, LIGHT_COUNT> lights{};
    for (renderer::DirectLight& light : lights)
    {
        light.Kind = renderer::LightKind::Point;
        light.Intensity = 28;
        light.Position = {0, 2.6F, .078F};
        light.Range = 9;
    }
    renderer::DirectLight& flashlight = lights[2];
    flashlight.Kind = renderer::LightKind::Spot;
    flashlight.Intensity = 32.9F;
    flashlight.Direction = {0, 0, -1};
    flashlight.OuterCos = .99F;
    flashlight.InnerCos = 1;
    StaticArray<uint32, renderer::MAX_DIRECT_LIGHTS> keys{};
    uint32 unshadowed = 0;
    Array<internal::MeshLightShadowCaster> casters;
    const auto prepare = [&](bool canRefine = true) {
        casters.Clear();
        REQUIRE(internal::AppendRasterPunctualShadowCasters(lights.AsView(), 1, casters, keys, unshadowed, canRefine) ==
                rhi::RasterStatus::Ready);
        REQUIRE(casters.GetSize() == LIGHT_COUNT);
        REQUIRE(unshadowed == 0);
        REQUIRE(internal::AllocateRasterMeshLightShadowFaces(casters, ATLAS, { .ReservedSquareCount = 1 }) == true);
    };
    prepare(false);
    CHECK(casters[0].GetFaceTexels(FLOOR_FACE) == BASE);
    CHECK(casters[1].GetFaceTexels(FLOOR_FACE) == BASE);
    prepare();
    // Ties follow admission order. The other point and the spot have no override.
    CHECK(casters[0].RefinedFaceKey == FLOOR_FACE + 1);
    CHECK(casters[1].RefinedFaceKey == 0);
    CHECK(casters[2].RefinedFaceKey == 0);
    CHECK(casters[2].FaceTexels == LARGE);
    for (uint32 face = 0; face < renderer::MESH_LIGHT_SHADOW_FACE_COUNT; ++face)
    {
        CHECK(casters[0].GetFaceTexels(face) == (face == FLOOR_FACE ? LARGE : BASE));
        CHECK(casters[1].GetFaceTexels(face) == BASE);
    }
    Array<math::Vector4> table;
    uint32 word = 0;
    REQUIRE(internal::AppendRasterMeshLightShadowTable(table, casters.AsView(), ATLAS, word) ==
            rhi::RasterStatus::Ready);
    const usize shape = word + renderer::MESH_LIGHT_SHADOW_HEADER_WORDS + 1;
    CHECK(table[shape].X == FLOOR_FACE + 1);
    CHECK(table[shape].Z == BASE);
    CHECK(table[shape + renderer::MESH_LIGHT_SHADOW_CASTER_WORDS].X == 0);

    // Twelve base faces and one large spot exactly fill the last square. The previous upgrade must disappear.
    constexpr uint32 THREE_SQUARES = internal::MAX_RESERVED_SHADOW_SQUARES - 1;
    for (uint32 repeat = 0; repeat < 2; ++repeat)
    {
        REQUIRE(internal::AllocateRasterMeshLightShadowFaces(casters,
                                                             ATLAS,
                                                             {
                                                                 .ReservedSquareCount = THREE_SQUARES,
                                                             }) == true);
        CHECK(casters[0].RefinedFaceKey == 0);
        CHECK(casters[0].GetFaceTexels(FLOOR_FACE) == BASE);
        CHECK(casters[1].FaceTexels == BASE);
        CHECK(casters[2].FaceTexels == LARGE);
        CHECK(casters[2].FaceOrigins[renderer::MESH_LIGHT_SHADOW_FACE_COUNT - 1].X ==
              internal::DIRECTIONAL_SHADOW_TEXELS);
    }
    // Runtime flicker changes only shading. Rotating the beam adds a second face without changing priority.
    flashlight.Direction = {.70710678F, 0, -.70710678F};
    lights[0].RasterIntensityMultiplier = .2F;
    prepare();
    CHECK(casters[0].RefinedFaceKey == FLOOR_FACE + 1);
    CHECK(casters[2].FaceMask == ((1U << 0) | (1U << 5)));
    // Changing authored intensity transfers the one upgrade to the brighter point.
    lights[0].Intensity *= .2F;
    prepare();
    CHECK(casters[0].RefinedFaceKey == 0);
    CHECK(casters[1].RefinedFaceKey == FLOOR_FACE + 1);
    lights[0].Intensity = lights[1].Intensity;
    prepare();
    REQUIRE(internal::AllocateRasterMeshLightShadowFaces(casters,
                                                         ATLAS,
                                                         { .ReservedSquareCount = 2, .NearTileCount = 2 }) == true);
    CHECK(internal::HasDirectionalNearSpace(casters.AsView(), 2) == true);
    CHECK(casters[0].RefinedFaceKey == FLOOR_FACE + 1);
    // With a third beam face the upgrade fits alongside one near tile, but must yield to a second.
    casters[2].FaceMask |= 1U << 2;
    REQUIRE(internal::AllocateRasterMeshLightShadowFaces(casters,
                                                         ATLAS,
                                                         { .ReservedSquareCount = 2, .NearTileCount = 1 }) == true);
    CHECK(internal::HasDirectionalNearSpace(casters.AsView(), 1) == true);
    CHECK(casters[0].RefinedFaceKey == FLOOR_FACE + 1);
    REQUIRE(internal::AllocateRasterMeshLightShadowFaces(casters,
                                                         ATLAS,
                                                         { .ReservedSquareCount = 2, .NearTileCount = 2 }) == true);
    CHECK(internal::HasDirectionalNearSpace(casters.AsView(), 2) == true);
    CHECK(casters[0].RefinedFaceKey == 0);
    CHECK(casters[1].RefinedFaceKey == 0);
}

TEST_CASE("mesh-light shadow casters merge nearby emitters and separate distant ones",
          "[mesh-area][mesh-light-shadows]")
{
    Array<math::Vector4> words;
    // A small panel of three adjacent triangles facing down, and a bulb far away.
    for (usize piece = 0; piece < 3; ++piece)
    {
        AddTriangle(words, {.1F * static_cast<float32>(piece), 3, 0}, .05F, {0, -1, 0}, {5, 5, 5}, false);
    }
    AddTriangle(words, {SEPARATION_METERS, 3, 0}, .05F, {0, -1, 0}, {1, 1, 1}, false);
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, 4, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == 2);
    CHECK(report.Casters == 2);
    CHECK(report.ShadowedRecords == 4);
    CHECK(report.UnshadowedRecords == 0);
    // Brightest first: the panel is caster 0.
    CHECK(GetCasterKey(words, 0) == 1);
    CHECK(GetCasterKey(words, 1) == 1);
    CHECK(GetCasterKey(words, 2) == 1);
    CHECK(GetCasterKey(words, 3) == 2);
    const internal::MeshLightShadowCaster& panel = casters[0];
    // One-sided: rendered from below the downward-facing panel, with its +Y face (behind it) dropped.
    CHECK(panel.PositionWorld.Y < 3);
    CHECK((panel.FaceMask & (1U << 2)) == 0);
    CHECK((panel.FaceMask & (1U << 3)) != 0);
    CHECK(report.Faces == 10);
    // One-sided: its emitters lie behind it, so the near distance is half its offset in front of them, whatever the
    // range: faces store linear depth, whose precision does not depend on the near distance.
    CHECK(panel.NearMeters == Catch::Approx(.5F * (3 - panel.PositionWorld.Y)).margin(1e-6F));
    CHECK(panel.RangeMeters > panel.NearMeters);
    // The range covers every receiver the grid would list for a member.
    math::Vector3 reachCenterWorld;
    float32 reachRadius = 0;
    REQUIRE(internal::GetRasterMeshLightReach({words.GetData(), words.GetSize()}, 0, reachCenterWorld, reachRadius) ==
            true);
    CHECK(panel.RangeMeters >= math::Length(reachCenterWorld - panel.PositionWorld) + reachRadius - 1e-4F);
}

TEST_CASE("mesh-light shadow casters carry the light disk whose penumbra the resolve estimates",
          "[mesh-area][mesh-light-shadows]")
{
    constexpr float32 PANEL_SIZE_METERS = .2F;
    constexpr float32 PAIR_SEPARATION_METERS = .4F;
    constexpr float32 SMALL_SIZE_METERS = .02F;
    Array<math::Vector4> words;
    // A downward panel, a pair of small downward triangles within one caster's radius, and a two-sided emitter.
    AddTriangle(words, {0, 3, 0}, PANEL_SIZE_METERS, {0, -1, 0}, {4, 4, 4}, false);
    AddTriangle(words, {SEPARATION_METERS, 3, 0}, SMALL_SIZE_METERS, {0, -1, 0}, {2, 2, 2}, false);
    AddTriangle(words,
                {SEPARATION_METERS + PAIR_SEPARATION_METERS, 3, 0},
                SMALL_SIZE_METERS,
                {0, -1, 0},
                {2, 2, 2},
                false);
    AddTriangle(words, {2 * SEPARATION_METERS, 3, 0}, SMALL_SIZE_METERS, {0, 0, 1}, {1, 1, 1}, true);
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, 4, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == 3);
    const auto getArea = [&words](usize record) {
        return words[record * (renderer::MESH_LIGHT_POLYGON_HEADER_WORDS + CORNER_COUNT) +
                     renderer::MESH_LIGHT_POLYGON_HEADER_WORDS]
            .W;
    };
    // One polygon: its equal-area disk, across its normal, well inside the sphere through its corners.
    const internal::MeshLightShadowCaster& panel = casters[GetCasterKey(words, 0) - 1];
    CHECK(panel.LightNormalWorld == math::Vector3{0, -1, 0});
    CHECK(panel.DiskRadiusMeters ==
          Catch::Approx(math::Sqrt(getArea(0) / static_cast<float32>(math::kPi))).epsilon(1e-5F));
    CHECK(panel.DiskRadiusMeters < panel.LightRadiusMeters);
    // Two small emitters apart: the disk spans their spread, which the uniform disk of the same second moment of
    // area sets, rather than their tiny areas.
    REQUIRE(GetCasterKey(words, 1) == GetCasterKey(words, 2));
    const internal::MeshLightShadowCaster& pair = casters[GetCasterKey(words, 1) - 1];
    CHECK(pair.DiskRadiusMeters > PAIR_SEPARATION_METERS * .5F);
    CHECK(pair.DiskRadiusMeters <= pair.LightRadiusMeters);
    // An enclosing caster's disk faces each receiver, so it carries no normal.
    const internal::MeshLightShadowCaster& enclosing = casters[GetCasterKey(words, 3) - 1];
    CHECK(enclosing.LightNormalWorld == math::Vector3{});
    CHECK(enclosing.DiskRadiusMeters > 0);
    CHECK(enclosing.DiskRadiusMeters <= enclosing.LightRadiusMeters);

    // The table flags the disk words in its header and appends them after every caster's words, in caster order.
    Array<math::Vector4> table;
    REQUIRE(table.TryAdd({}) == true);
    uint32 tableWord = 0;
    REQUIRE(internal::AppendRasterMeshLightShadowTable(table,
                                                       {casters.GetData(), casters.GetSize()},
                                                       renderer::MESH_LIGHT_SHADOW_ATLAS_TEXELS,
                                                       tableWord) == rhi::RasterStatus::Ready);
    CHECK(tableWord == 1);
    REQUIRE(table.GetSize() == tableWord + renderer::MESH_LIGHT_SHADOW_HEADER_WORDS +
                                   casters.GetSize() * (renderer::MESH_LIGHT_SHADOW_CASTER_WORDS +
                                                        renderer::MESH_LIGHT_SHADOW_DISK_WORDS));
    CHECK(table[tableWord].X == 3);
    CHECK(table[tableWord].W == 1);
    const usize diskWord = tableWord + renderer::MESH_LIGHT_SHADOW_HEADER_WORDS +
                           casters.GetSize() * renderer::MESH_LIGHT_SHADOW_CASTER_WORDS;
    for (usize caster = 0; caster < casters.GetSize(); ++caster)
    {
        const math::Vector4 disk = table[diskWord + caster * renderer::MESH_LIGHT_SHADOW_DISK_WORDS];
        CHECK(math::Vector3{disk.X, disk.Y, disk.Z} == casters[caster].LightNormalWorld);
        CHECK(disk.W == casters[caster].DiskRadiusMeters);
        // The caster's own words still open with its position and range, then its sphere radius.
        const usize casterWord =
            tableWord + renderer::MESH_LIGHT_SHADOW_HEADER_WORDS + caster * renderer::MESH_LIGHT_SHADOW_CASTER_WORDS;
        CHECK(table[casterWord + 1].X == casters[caster].LightRadiusMeters);
    }
}

TEST_CASE("mesh-light shadow ranges stop at the receiver bounds", "[mesh-area][mesh-light-shadows]")
{
    // A bright downward panel whose culling reach is far beyond a 4 m room.
    Array<math::Vector4> words;
    AddTriangle(words, {0, 3, 0}, .2F, {0, -1, 0}, {1000, 1000, 1000}, false);
    Array<math::Vector4> unboundedWords;
    REQUIRE(unboundedWords.TryAddRange({words.GetData(), words.GetSize()}) == true);
    const math::Aabb3 roomWorld{{-2, 0, -2}, {2, 3, 2}};
    Array<internal::MeshLightShadowCaster> casters;
    Array<internal::MeshLightShadowCaster> unbounded;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, 1, roomWorld, casters, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(unboundedWords, 1, NO_RECEIVER_BOUNDS, unbounded, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == 1);
    REQUIRE(unbounded.GetSize() == 1);
    const internal::MeshLightShadowCaster& caster = casters[0];
    // The farthest room corner from the caster, which sits just below the panel.
    const math::Vector3 positionWorld = caster.PositionWorld;
    const math::Vector3 farthestWorld{math::Max(positionWorld.X - roomWorld.Min.X, roomWorld.Max.X - positionWorld.X),
                                      math::Max(positionWorld.Y - roomWorld.Min.Y, roomWorld.Max.Y - positionWorld.Y),
                                      math::Max(positionWorld.Z - roomWorld.Min.Z, roomWorld.Max.Z - positionWorld.Z)};
    const float32 farthest = math::Length(farthestWorld);
    CHECK(unbounded[0].RangeMeters > 10 * farthest);
    // Every receiver, moved by the resolve's normal offset, stays within the range; no more than an eighth beyond.
    CHECK(caster.RangeMeters >= farthest);
    CHECK(caster.RangeMeters <= 1.125F * farthest + 1e-4F);
    CHECK(caster.NearMeters == unbounded[0].NearMeters);
    // So each 16-bit linear depth code spans well under a tenth of a millimetre.
    CHECK((caster.RangeMeters - caster.NearMeters) / 65535 < 1e-4F);
}

TEST_CASE("two-sided emitters shadow every cube face and opposing normals stay apart",
          "[mesh-area][mesh-light-shadows]")
{
    Array<math::Vector4> words;
    AddTriangle(words, {0, 0, 0}, .05F, {0, 0, 1}, {1, 1, 1}, true);
    // Back to back with the first but one-sided and facing away: different sidedness and cone.
    AddTriangle(words, {0, 0, -.01F}, .05F, {0, 0, -1}, {1, 1, 1}, false);
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, 2, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == 2);
    CHECK(casters[0].FaceMask == (1U << renderer::MESH_LIGHT_SHADOW_FACE_COUNT) - 1);
    // Two-sided: the caster sits inside its emitter, which must not occlude what it lights.
    CHECK(casters[0].NearMeters >= casters[0].LightRadiusMeters);
    // Two-sided casters render from their members' sphere centre, here the first triangle's bound centre.
    CHECK(casters[0].PositionWorld == math::Vector3{words[2].X, words[2].Y, words[2].Z});
    CHECK((casters[1].FaceMask & (1U << 4)) == 0);
    CHECK(GetCasterKey(words, 0) != GetCasterKey(words, 1));
}

TEST_CASE("bulbs of opposing one-sided facets merge into enclosing casters when finer casters exceed the limit",
          "[mesh-area][mesh-light-shadows]")
{
    // Each bulb is an upper facet facing up and a lower one facing down. Clusterings with a normal cone need two
    // casters per bulb, more than the limit, so the bulbs are clustered across normals: one caster each.
    constexpr uint32 BULB_COUNT = renderer::MAX_MESH_LIGHT_SHADOW_CASTERS / 2 + 1;
    constexpr float32 FACET_OFFSET_METERS = .02F;
    Array<math::Vector4> words;
    for (uint32 bulb = 0; bulb < BULB_COUNT; ++bulb)
    {
        const math::Vector3 centerWorld{SEPARATION_METERS * static_cast<float32>(bulb), 3, 0};
        AddTriangle(words, centerWorld + math::Vector3{0, FACET_OFFSET_METERS, 0}, .03F, {0, 1, 0}, {2, 2, 2}, false);
        AddTriangle(words, centerWorld - math::Vector3{0, FACET_OFFSET_METERS, 0}, .03F, {0, -1, 0}, {2, 2, 2}, false);
    }
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, 2 * BULB_COUNT, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == BULB_COUNT);
    CHECK(report.UnshadowedRecords == 0);
    CHECK(report.ShadowedRecords == 2 * BULB_COUNT);
    CHECK(report.Faces == BULB_COUNT * renderer::MESH_LIGHT_SHADOW_FACE_COUNT);
    for (usize bulb = 0; bulb < BULB_COUNT; ++bulb)
    {
        const uint32 key = GetCasterKey(words, 2 * bulb);
        REQUIRE(key != 0);
        CHECK(GetCasterKey(words, 2 * bulb + 1) == key);
        // The caster encloses both facets: it renders from between them, every face, past their sphere.
        const internal::MeshLightShadowCaster& caster = casters[key - 1];
        // Equal facets: the sphere enclosing both is centred between their bound spheres (deferred_layout.h).
        const usize upperBound = 2 * bulb * (renderer::MESH_LIGHT_POLYGON_HEADER_WORDS + CORNER_COUNT) +
                                 renderer::MESH_LIGHT_POLYGON_BOUND_WORD;
        const usize lowerBound = upperBound + renderer::MESH_LIGHT_POLYGON_HEADER_WORDS + CORNER_COUNT;
        const math::Vector3 centerWorld =
            (math::Vector3{words[upperBound].X, words[upperBound].Y, words[upperBound].Z} +
             math::Vector3{words[lowerBound].X, words[lowerBound].Y, words[lowerBound].Z}) *
            .5F;
        CHECK(math::Length(caster.PositionWorld - centerWorld) < 1e-4F);
        CHECK(caster.FaceMask == (1U << renderer::MESH_LIGHT_SHADOW_FACE_COUNT) - 1);
        CHECK(caster.NearMeters >= caster.LightRadiusMeters);
        CHECK(caster.LightRadiusMeters > FACET_OFFSET_METERS);
    }
}

TEST_CASE("one-sided facets spread beyond the cone about their mean normal share an enclosing caster",
          "[mesh-area][mesh-light-shadows]")
{
    // Facets of a downward lamp tilted 29 degrees about z from the brightest one's normal: all lie in the cone
    // about that first member, so they form one caster.
    constexpr float32 TILT_SINE = .48480962F;
    constexpr float32 TILT_COSINE = .87461971F;
    // The brightest facet faces straight down, tiltedCount facets lean one way and one the other way.
    const auto addLamp = [](Array<math::Vector4>& outWords, usize tiltedCount) {
        AddTriangle(outWords, {0, 3, 0}, .05F, {0, -1, 0}, {5, 5, 5}, false);
        for (usize facet = 0; facet < tiltedCount; ++facet)
        {
            AddTriangle(outWords,
                        {.05F * static_cast<float32>(facet + 1), 3, 0},
                        .05F,
                        {TILT_SINE, -TILT_COSINE, 0},
                        {4, 4, 4},
                        false);
        }
        AddTriangle(outWords, {-.05F, 3, 0}, .05F, {-TILT_SINE, -TILT_COSINE, 0}, {4, 4, 4}, false);
    };
    // One facet each way: their mean points down, 29 degrees from each, so the caster renders from in front of
    // them, without the face behind them.
    Array<math::Vector4> balanced;
    addLamp(balanced, 1);
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(balanced, 3, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == 1);
    CHECK(casters[0].PositionWorld.Y < 3);
    CHECK((casters[0].FaceMask & (1U << 2)) == 0);
    // Five facets one way tilt the mean 17 degrees towards them, 46 degrees from the opposite facet: no point in
    // front of every facet sees past the others, so the caster encloses them.
    constexpr usize LOPSIDED_COUNT = 5;
    Array<math::Vector4> lopsided;
    addLamp(lopsided, LOPSIDED_COUNT);
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(lopsided,
                                                        LOPSIDED_COUNT + 2,
                                                        NO_RECEIVER_BOUNDS,
                                                        casters,
                                                        report) == rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == 1);
    CHECK(casters[0].FaceMask == (1U << renderer::MESH_LIGHT_SHADOW_FACE_COUNT) - 1);
    CHECK(casters[0].NearMeters >= casters[0].LightRadiusMeters);
}

TEST_CASE("mesh-light shadow casters stop at the limit and leave dimmer records unshadowed",
          "[mesh-area][mesh-light-shadows]")
{
    constexpr uint32 EXTRA = 6;
    constexpr uint32 COUNT = renderer::MAX_MESH_LIGHT_SHADOW_CASTERS + EXTRA;
    Array<math::Vector4> words;
    for (uint32 record = 0; record < COUNT; ++record)
    {
        // Brightness decreases with the index; the last EXTRA records are the dimmest.
        const float32 emission = static_cast<float32>(COUNT - record);
        AddTriangle(words,
                    {SEPARATION_METERS * static_cast<float32>(record), 0, 0},
                    .05F,
                    {0, 0, 1},
                    {emission, emission, emission},
                    true);
    }
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, COUNT, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    CHECK(casters.GetSize() == renderer::MAX_MESH_LIGHT_SHADOW_CASTERS);
    CHECK(report.UnshadowedRecords == EXTRA);
    for (uint32 record = 0; record < COUNT; ++record)
    {
        CHECK((GetCasterKey(words, record) == 0) == (record >= renderer::MAX_MESH_LIGHT_SHADOW_CASTERS));
    }
}

TEST_CASE("mesh-light shadow faces pack without overlap and shrink to fit", "[mesh-area][mesh-light-shadows]")
{
    Array<math::Vector4> words;
    constexpr uint32 COUNT = 12;
    for (uint32 record = 0; record < COUNT; ++record)
    {
        const float32 emission = static_cast<float32>(record + 1);
        AddTriangle(words,
                    {SEPARATION_METERS * static_cast<float32>(record), 0, 0},
                    .05F,
                    {0, 0, 1},
                    {emission, emission, emission},
                    true);
    }
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, COUNT, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    struct AllocationCase final
    {
        uint32 AtlasTexels = 0;
        uint32 DirectionalCount = 0;
    };
    constexpr usize ALLOCATION_CASE_COUNT = 3;
    constexpr uint32 SMALL_ATLAS_TEXELS = 512;
    for (const AllocationCase& allocation : StaticArray<AllocationCase, ALLOCATION_CASE_COUNT>{{
             {renderer::MESH_LIGHT_SHADOW_ATLAS_TEXELS, 1},
             {renderer::MESH_LIGHT_SHADOW_ATLAS_TEXELS, internal::MAX_DIRECTIONAL_SHADOW_REGIONS},
             {SMALL_ATLAS_TEXELS, 0},
         }})
    {
        const uint32 atlasTexels = allocation.AtlasTexels;
        const uint32 directionalCount = allocation.DirectionalCount;
        Array<internal::MeshLightShadowCaster> allocated;
        REQUIRE(allocated.TryAddRange({casters.GetData(), casters.GetSize()}) == true);
        REQUIRE(internal::AllocateRasterMeshLightShadowFaces(allocated,
                                                             atlasTexels,
                                                             { .ReservedSquareCount = directionalCount }) == true);
        Array<internal::MeshLightShadowCaster> again;
        REQUIRE(again.TryAddRange({casters.GetData(), casters.GetSize()}) == true);
        REQUIRE(internal::AllocateRasterMeshLightShadowFaces(again,
                                                             atlasTexels,
                                                             { .ReservedSquareCount = directionalCount }) == true);
        uint64 area = 0;
        for (usize first = 0; first < allocated.GetSize(); ++first)
        {
            const internal::MeshLightShadowCaster& caster = allocated[first];
            CHECK(caster.FaceTexels >= renderer::MIN_MESH_LIGHT_SHADOW_FACE_TEXELS);
            CHECK(caster.FaceTexels <= renderer::MAX_MESH_LIGHT_SHADOW_FACE_TEXELS);
            CHECK(caster.FaceTexels == again[first].FaceTexels);
            for (uint32 face = 0; face < renderer::MESH_LIGHT_SHADOW_FACE_COUNT; ++face)
            {
                const internal::MeshLightShadowFaceOrigin origin = caster.FaceOrigins[face];
                CHECK(origin.X == again[first].FaceOrigins[face].X);
                CHECK(origin.Y == again[first].FaceOrigins[face].Y);
                CHECK(origin.X % caster.FaceTexels == 0);
                CHECK(origin.Y % caster.FaceTexels == 0);
                CHECK(origin.X + caster.FaceTexels <= atlasTexels);
                CHECK(origin.Y + caster.FaceTexels <= atlasTexels);
                // Cube faces stay clear of every reserved directional square, gutters included.
                for (uint32 directional = 0; directional < directionalCount; ++directional)
                {
                    const rhi::RasterRectangle interior = internal::GetDirectionalShadowInterior(directional);
                    const uint32 squareX = interior.X - 1;
                    const uint32 squareY = interior.Y - 1;
                    CHECK(squareX + internal::DIRECTIONAL_SHADOW_TEXELS <= atlasTexels);
                    CHECK(squareY + internal::DIRECTIONAL_SHADOW_TEXELS <= atlasTexels);
                    CHECK((origin.X + caster.FaceTexels <= squareX ||
                           squareX + internal::DIRECTIONAL_SHADOW_TEXELS <= origin.X ||
                           origin.Y + caster.FaceTexels <= squareY ||
                           squareY + internal::DIRECTIONAL_SHADOW_TEXELS <= origin.Y));
                }
                area += uint64{caster.FaceTexels} * caster.FaceTexels;
                // No other face slot overlaps this one.
                for (usize second = first; second < allocated.GetSize(); ++second)
                {
                    const internal::MeshLightShadowCaster& other = allocated[second];
                    for (uint32 otherFace = second == first ? face + 1 : 0;
                         otherFace < renderer::MESH_LIGHT_SHADOW_FACE_COUNT;
                         ++otherFace)
                    {
                        const internal::MeshLightShadowFaceOrigin otherOrigin = other.FaceOrigins[otherFace];
                        const bool isSeparate = origin.X + caster.FaceTexels <= otherOrigin.X ||
                                                otherOrigin.X + other.FaceTexels <= origin.X ||
                                                origin.Y + caster.FaceTexels <= otherOrigin.Y ||
                                                otherOrigin.Y + other.FaceTexels <= origin.Y;
                        CHECK(isSeparate == true);
                    }
                }
            }
        }
        CHECK(area <= uint64{atlasTexels} * atlasTexels);
    }
    // Casters are ordered brightest first; the brightest receives the largest slot and the dimmest a smaller one.
    Array<internal::MeshLightShadowCaster> allocated;
    REQUIRE(allocated.TryAddRange({casters.GetData(), casters.GetSize()}) == true);
    REQUIRE(internal::AllocateRasterMeshLightShadowFaces(allocated, renderer::MESH_LIGHT_SHADOW_ATLAS_TEXELS) == true);
    for (const internal::MeshLightShadowCaster& caster : allocated)
    {
        CHECK(caster.FaceTexels <= allocated[0].FaceTexels);
    }
    CHECK(allocated[allocated.GetSize() - 1].FaceTexels < allocated[0].FaceTexels);
    // An atlas smaller than every minimal slot together is rejected and the casters are kept.
    const uint32 brightestTexels = allocated[0].FaceTexels;
    CHECK(internal::AllocateRasterMeshLightShadowFaces(allocated, renderer::MIN_MESH_LIGHT_SHADOW_FACE_TEXELS) ==
          false);
    CHECK(allocated[0].FaceTexels == brightestTexels);
}

TEST_CASE("mesh-light shadow lookup matches the face projections", "[mesh-area][mesh-light-shadows]")
{
    internal::MeshLightShadowCaster caster;
    caster.PositionWorld = {1, 2, 3};
    caster.NearMeters = .1F;
    caster.RangeMeters = 20;
    caster.FaceTexels = 256;
    constexpr uint32 FLOOR_FACE = 3;
    caster.RefinedFaceKey = FLOOR_FACE + 1;
    caster.FaceMask = (1U << renderer::MESH_LIGHT_SHADOW_FACE_COUNT) - 1;
    for (uint32 face = 0; face < renderer::MESH_LIGHT_SHADOW_FACE_COUNT; ++face)
    {
        caster.FaceOrigins[face] = {256 * face, 512};
    }
    Sequence sequence;
    for (usize sample = 0; sample < 500; ++sample)
    {
        math::Vector3 directionWorld;
        REQUIRE(math::TryNormalize({sequence.Next() - .5F, sequence.Next() - .5F, sequence.Next() - .5F + 1e-3F},
                                   directionWorld) == math::MathStatus::Success);
        const math::Vector3 positionWorld = caster.PositionWorld + directionWorld * (1 + 10 * sequence.Next());
        uint32 face = 0;
        math::Vector2 texel;
        float32 depth = 0;
        REQUIRE(internal::LocateRasterMeshLightShadowTexel(caster, positionWorld, face, texel, depth) == true);
        math::Matrix4 worldToClip;
        REQUIRE(internal::MakeRasterMeshLightShadowFaceToClip(caster, face, worldToClip) == rhi::RasterStatus::Ready);
        const math::Vector4 clip = worldToClip * math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
        REQUIRE(clip.W > 0);
        const float32 ndcX = clip.X / clip.W;
        const float32 ndcY = clip.Y / clip.W;
        // The receiver lies in its face's 90-degree interior, inside the gutter-widened slot.
        const float32 interior = 1.0F / internal::GetRasterMeshLightShadowTangent(caster.GetFaceTexels(face));
        CHECK(math::Abs(ndcX) <= interior + 1e-4F);
        CHECK(math::Abs(ndcY) <= interior + 1e-4F);
        // Rasterized depth stays conventional; clip z itself is the linear depth the face stores.
        CHECK(clip.Z / clip.W >= 0);
        CHECK(clip.Z / clip.W <= 1);
        CHECK(math::Abs(depth - clip.Z) < 1e-5F);
        const float32 forward = math::Dot(positionWorld - caster.PositionWorld, FACE_FORWARD_WORLD[face]);
        CHECK(math::Abs(depth - (forward - caster.NearMeters) / (caster.RangeMeters - caster.NearMeters)) < 1e-5F);
        const float32 texels = static_cast<float32>(caster.GetFaceTexels(face));
        CHECK(math::Abs(texel.X - (static_cast<float32>(caster.FaceOrigins[face].X) + (ndcX * .5F + .5F) * texels)) <
              1e-2F);
        CHECK(math::Abs(texel.Y - (static_cast<float32>(caster.FaceOrigins[face].Y) + (.5F - ndcY * .5F) * texels)) <
              1e-2F);
    }
}

TEST_CASE("mesh-light shadow depths round-trip through sixteen bits", "[mesh-area][mesh-light-shadows]")
{
    constexpr float32 HALF_STEP = .5F / 65535;
    for (const float32 depth : StaticArray<float32, 5>{{0, .25F, .5F, .999F, 1}})
    {
        CHECK(math::Abs(internal::DecodeRasterMeshLightShadowDepth(internal::EncodeRasterMeshLightShadowDepth(depth)) -
                        depth) <= HALF_STEP + 1e-7F);
    }
    CHECK(internal::EncodeRasterMeshLightShadowDepth(-1) == 0);
    CHECK(internal::EncodeRasterMeshLightShadowDepth(2) == 65535);
}

TEST_CASE("mesh-light grid cells list each caster's records together", "[mesh-area][mesh-light-shadows]")
{
    Array<math::Vector4> words;
    Sequence sequence;
    constexpr uint32 COUNT = 40;
    for (uint32 record = 0; record < COUNT; ++record)
    {
        // Interleave two lamp clusters in record order so grouping must reorder them.
        const float32 x = record % 2 == 0 ? 0.0F : SEPARATION_METERS;
        // Bright enough that both clusters reach the query point midway between them.
        const float32 emission = 100 + sequence.Next();
        AddTriangle(words, {x + .01F * sequence.Next(), 1, 0}, .01F, {0, 0, 1}, {emission, emission, emission}, true);
    }
    Array<internal::MeshLightShadowCaster> casters;
    internal::MeshLightShadowReport report;
    REQUIRE(internal::BuildRasterMeshLightShadowCasters(words, COUNT, NO_RECEIVER_BOUNDS, casters, report) ==
            rhi::RasterStatus::Ready);
    REQUIRE(casters.GetSize() == 2);
    uint32 gridWord = 0;
    REQUIRE(internal::AppendRasterMeshLightGrid(words, COUNT, {{-1, 0, -1}, {SEPARATION_METERS + 1, 2, 1}}, gridWord) ==
            rhi::RasterStatus::Ready);
    REQUIRE(gridWord != 0);
    Array<uint32> listed;
    REQUIRE(internal::GetRasterMeshLightCell({words.GetData(), words.GetSize()}, gridWord, {2, 1, 0}, listed) == true);
    REQUIRE(listed.GetSize() == COUNT);
    for (usize entry = 1; entry < listed.GetSize(); ++entry)
    {
        CHECK(words[listed[entry - 1] + CASTER_CORNER].W <= words[listed[entry] + CASTER_CORNER].W);
    }
}

TEST_CASE("directional near texels stay world anchored and include distant upstream casters",
          "[directional-near][directional-shadows]")
{
    const math::Aabb3 boundsWorld{{-9000, -8, -9000}, {9000, 120, 9000}};
    renderer::ShadowRegion whole;
    whole.Interior = internal::GetDirectionalShadowInterior(0);
    const math::Vector3 directionWorld{1, -.05F, 0};
    REQUIRE(
        renderer::BuildDirectionalShadowMatrix(boundsWorld, directionWorld, whole.Interior.Width, whole.WorldToClip) ==
        rhi::RasterStatus::Ready);
    renderer::ShadowRegion previous;
    const math::Vector3 receiverWorld{0, 0, 0};
    const math::Vector3 ridgeWorld = receiverWorld - directionWorld * 1500;
    for (int step = 0; step <= 100; ++step)
    {
        const float32 x = static_cast<float32>(step) * .07F;
        renderer::ShadowRegion near;
        REQUIRE(internal::TryFitDirectionalNearCascade(whole, boundsWorld, {{0, 1, x}, true}, 1, near) == true);
        const math::Vector4 projected = near.WorldToClip * math::Vector4{ridgeWorld.X, ridgeWorld.Y, ridgeWorld.Z, 1};
        CHECK(math::Abs(projected.X) < 1);
        CHECK(math::Abs(projected.Y) < 1);
        CHECK(projected.Z >= 0);
        CHECK(projected.Z <= 1);
        if (step != 0)
        {
            const math::Vector4 oldPoint = previous.WorldToClip * math::Vector4{0, 0, 0, 1};
            const math::Vector4 newPoint = near.WorldToClip * math::Vector4{0, 0, 0, 1};
            for (float32 delta : {oldPoint.X - newPoint.X, oldPoint.Y - newPoint.Y})
            {
                const float32 texels = delta * 0.5F * static_cast<float32>(near.Interior.Width);
                CHECK(math::Abs(texels - static_cast<float32>(math::Floor(static_cast<float64>(texels) + 0.5))) <
                      .001F);
            }
        }
        previous = near;
    }
    // Sweep the angle between the fixed light and the view from parallel to perpendicular, with a long and a wide lens.
    // The tile surrounds the eye, so neither the view direction nor the lens moves or disables it.
    renderer::ViewDescription camera;
    camera.CameraPosition = {0, 1, 0};
    constexpr uint32 ANGLE_STEP_DEGREES = 15;
    constexpr uint32 ANGLES_PER_LENS = 7;
    constexpr StaticArray<float32, 2> LENSES_RADIANS{{0.6F, 1.9F}};
    renderer::ShadowRegion reference;
    for (uint32 pose = 0; pose < ANGLES_PER_LENS * LENSES_RADIANS.GetSize(); ++pose)
    {
        const uint32 angle = pose % ANGLES_PER_LENS * ANGLE_STEP_DEGREES;
        CAPTURE(LENSES_RADIANS[pose / ANGLES_PER_LENS], angle);
        math::Matrix4 perspective;
        REQUIRE(math::TryPerspectiveReverseZ(LENSES_RADIANS[pose / ANGLES_PER_LENS], 1.5F, 0.01F, 400, perspective) ==
                math::MathStatus::Success);
        const float32 radians = math::DegreesToRadians(static_cast<float32>(angle));
        const math::Vector3 direction =
            directionWorld * math::Cos(radians) + math::Vector3{0, 0, 1} * math::Sin(radians);
        math::Matrix4 worldToView;
        REQUIRE(math::TryLookAt(camera.CameraPosition, camera.CameraPosition + direction, {0, 1, 0}, worldToView) ==
                math::MathStatus::Success);
        camera.WorldToClip = perspective * worldToView;
        renderer::ShadowRegion fitted;
        REQUIRE(internal::TryFitDirectionalNearCascade(whole,
                                                       boundsWorld,
                                                       internal::GetDirectionalNearFootprint(camera),
                                                       1,
                                                       fitted) == true);
        if (pose == 0)
        {
            reference = fitted;
        }
        CHECK(fitted.WorldToClip == reference.WorldToClip);
    }
    // The resolve reads the tile up to DIRECTIONAL_NEAR_END_METRES from the eye in every direction, and its four taps
    // reach one texel further. Move the eye across a whole snap step, where the tile's centre is furthest from it.
    constexpr uint32 EYE_STEPS = 12;
    constexpr uint32 DIRECTIONS = 32;
    const float32 tapClip = 2 / static_cast<float32>(reference.Interior.Width);
    for (uint32 step = 0; step < EYE_STEPS; ++step)
    {
        const math::Vector3 eyeWorld{0, 1, static_cast<float32>(step) * 0.25F};
        renderer::ShadowRegion fitted;
        REQUIRE(internal::TryFitDirectionalNearCascade(whole, boundsWorld, {eyeWorld, true}, 1, fitted) == true);
        for (uint32 index = 0; index < DIRECTIONS * DIRECTIONS; ++index)
        {
            const float32 azimuth = 2 * math::kPiF * static_cast<float32>(index % DIRECTIONS) / DIRECTIONS;
            const float32 polar = math::kPiF * static_cast<float32>(index / DIRECTIONS) / (DIRECTIONS - 1);
            const math::Vector3 offsetWorld = math::Vector3{math::Sin(polar) * math::Cos(azimuth),
                                                            math::Cos(polar),
                                                            math::Sin(polar) * math::Sin(azimuth)} *
                                              static_cast<float32>(renderer::DIRECTIONAL_NEAR_END_METRES);
            const math::Vector3 pointWorld = eyeWorld + offsetWorld;
            const math::Vector4 projected =
                fitted.WorldToClip * math::Vector4{pointWorld.X, pointWorld.Y, pointWorld.Z, 1};
            if (math::Abs(projected.X) > 1 - tapClip || math::Abs(projected.Y) > 1 - tapClip)
            {
                CAPTURE(step, azimuth, polar, projected.X, projected.Y);
                FAIL_CHECK("A receiver inside the near distance falls outside the tile");
            }
        }
    }
    internal::MeshLightShadowCaster caster;
    caster.FaceMask = 1;
    caster.FaceTexels = 512;
    caster.FaceOrigins[0] = {1024, 1536};
    CHECK(internal::HasDirectionalNearSpace({&caster, 1}, 1) == true);
    CHECK(internal::HasDirectionalNearSpace({&caster, 1}, 2) == false);
    caster.FaceOrigins[0] = {1536, 1536};
    CHECK(internal::HasDirectionalNearSpace({&caster, 1}, 1) == false);
    renderer::ShadowRegion near;
    REQUIRE(internal::TryFitDirectionalNearCascade(whole, boundsWorld, {}, 0, near) == false);
}

TEST_CASE("a shadow atlas asks for frames only while they draw missing maps", "[mesh-area][mesh-light-shadows]")
{
    constexpr uint32 FACE_COUNT = 3;
    internal::DeferredShadowAtlas atlas;
    atlas.DirectionalCount = 1;
    atlas.SkyCount = 1;
    REQUIRE(atlas.Faces.TryResize(FACE_COUNT) == true);
    CHECK(internal::HasDrawableShadowMaps(atlas) == true);
    const auto submit = [&](uint32 regions, uint32 faces) {
        atlas.Recording = { .NextFace = faces, .IsCleared = true, .DrawnDirectional = regions };
        internal::CommitShadowAtlasFrame(atlas, true);
        return internal::HasDrawableShadowMaps(atlas);
    };
    // Cube faces can finish while a leading map still waits for a frame with enough draws left.
    CHECK(submit(1, FACE_COUNT - 1) == true);
    CHECK(submit(1, FACE_COUNT) == true);
    // The remaining map does not fit any frame of this view.
    CHECK(submit(1, FACE_COUNT) == false);
    CHECK(internal::HasCompletedShadowAtlas(atlas) == false);
    // Another view leaves room for it.
    CHECK(submit(2, FACE_COUNT) == false);
    CHECK(internal::HasCompletedShadowAtlas(atlas) == true);

    // A frame that does not record the atlas cannot finish it either.
    internal::DeferredShadowAtlas unused;
    REQUIRE(unused.Faces.TryResize(1) == true);
    unused.Recording = { .NextFace = 1, .IsCleared = true };
    internal::CommitShadowAtlasFrame(unused, false);
    CHECK(internal::HasDrawableShadowMaps(unused) == false);
    CHECK(unused.Submitted.NextFace == 0);
}
