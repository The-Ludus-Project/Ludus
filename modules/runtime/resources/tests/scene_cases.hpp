#pragma once

#include "foliage_pages_golden.h"

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/runtime/resources/scene.h>

#include <bit>
#include <cstring>
#include <limits>

namespace
{
namespace foliageGolden = ludus::content::foliage_pages::golden;
Array<uint8> SceneFixture(uint32 version = 1)
{
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(version == 2 ? 268 : 264));
    usize offset = 0;
    auto integer = [&](uint32 value) {
        for (usize i = 0; i < 4; ++i)
        {
            bytes[offset++] = static_cast<uint8>(value >> (i * 8));
        }
    };
    auto number = [&](float32 value) {
        uint32 bits = 0;
        std::memcpy(&bits, &value, 4);
        integer(bits);
    };
    std::memcpy(bytes.GetData(), "LUSCN01\0", 8);
    offset = 8;
    for (const uint32 value : {version, 1U, 1U, 0U, 1U})
    {
        integer(value);
    }
    for (const float32 value : {0.0F, 0.0F, 3.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F})
    {
        number(value);
    }
    integer(~uint32{0});
    if (version == 2)
    {
        integer(1);
    }
    for (const float32 value : {0.0F, .5F, 1.0F, 1.0F, 1.0F})
    {
        number(value);
    }
    integer(3);
    integer(3);
    for (const auto position : {ludus::foundation::math::Vector3{0, 0, 0},
                                ludus::foundation::math::Vector3{1, 0, 0},
                                ludus::foundation::math::Vector3{0, 1, 0}})
    {
        for (const float32 value : {position.X, position.Y, position.Z, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F})
        {
            number(value);
        }
    }
    integer(0);
    integer(1);
    integer(2);
    integer(0);
    integer(0);
    for (const float32 value : {1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F})
    {
        number(value);
    }
    REQUIRE(offset == bytes.GetSize());
    return bytes;
}
} // namespace
TEST_CASE("Cooked scene decode owns arrays and malformed input preserves the last good definition",
          "[resources][scene]")
{
    auto bytes = SceneFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.Meshes.GetSize() == 1);
    REQUIRE(scene.Meshes[0].Positions[1].X == 1);
    REQUIRE(scene.Materials[0].Emission.X == 1);
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize() - 1, scene) == r::Status::Failed);
    REQUIRE(scene.Meshes[0].Positions[1].X == 1);
    bytes[196] = 3; // An out-of-range mesh index.
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Failed);
    REQUIRE(scene.Meshes[0].Indices[0] == 0);
    bytes = SceneFixture();
    bytes[232] = 0;
    bytes[233] = 0;
    bytes[234] = 0;
    bytes[235] = 0; // Singular second basis column.
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Failed);
    bytes = SceneFixture();
    REQUIRE(bytes.TryAdd(0));
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Failed);
}
TEST_CASE("Cooked scene manager requests share a definition with independent leases", "[resources][scene]")
{
    auto bytes = SceneFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    c::Resource resource;
    resource.Id = Id("scene/immutable");
    REQUIRE(resource.Path.Set("assets/scene.luscn"));
    resource.Type = c::Kind::CookedScene;
    c::Catalog catalog;
    REQUIRE(catalog.Put(resource) == c::Status::Ok);
    r::SceneDefinitionAdapter provider;
    REQUIRE(provider.Initialize(resource, scene) == r::Status::Ok);
    REQUIRE(provider.Initialize(resource, scene) == r::Status::InvalidState);
    const auto adapter = provider.Descriptor();
    r::Manager manager;
    REQUIRE(manager.Initialize(catalog, &adapter, 1) == r::Status::Ok);
    r::AssetHandle asset;
    r::ScopeHandle scope;
    REQUIRE(manager.Resolve(resource.Id, resource.Type, asset) == r::Status::Ok);
    REQUIRE(manager.OpenScope(Id("level"), scope) == r::Status::Ok);
    r::RequestHandle first, second;
    REQUIRE(manager.BeginAcquire(scope, asset, first) == r::Status::Ok);
    REQUIRE(manager.BeginAcquire(scope, asset, second) == r::Status::Ok);
    for (uint32 i = 0; i < 8; ++i)
    {
        manager.Service();
    }
    r::Lease one, two;
    REQUIRE(manager.TakeLease(first, one) == r::Status::Ok);
    REQUIRE(manager.TakeLease(second, two) == r::Status::Ok);
    const void* payload = nullptr;
    REQUIRE(manager.Borrow(one.Token(), resource.Type, payload) == r::Status::Ok);
    REQUIRE(payload == &scene);
    REQUIRE(one.Release() == r::Status::Ok);
    REQUIRE(manager.Borrow(two.Token(), resource.Type, payload) == r::Status::Ok);
    REQUIRE(manager.CloseScope(scope) == r::Status::Pending);
    REQUIRE(two.Release() == r::Status::Ok);
    for (uint32 i = 0; i < 8; ++i)
    {
        manager.Service();
    }
    REQUIRE(manager.Shutdown() == r::Status::Ok);
}

TEST_CASE("Cooked scene v2 preserves explicit sampler addressing and rejects unknown modes", "[resources][scene]")
{
    r::SceneDefinition scene;
    auto bytes = SceneFixture(2);
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.Materials[0].Repeat);
    bytes[72] = 2; // Unknown sampler mode in independently encoded v2 input.
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Failed);
    REQUIRE(scene.Materials[0].Repeat);
    bytes[72] = 0;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE_FALSE(scene.Materials[0].Repeat);
}

namespace
{
namespace sceneFormat = ludus::content::scene_format;
constexpr usize V3_VERTEX_COUNT = 3;
constexpr usize V3_LIGHT_COUNT = 2;
constexpr usize V3_PIXEL_COUNT = 2;
constexpr usize V3_MATERIAL_OFFSET = sizeof(sceneFormat::Header);
constexpr usize V3_VERTEX_OFFSET =
    V3_MATERIAL_OFFSET + sizeof(sceneFormat::MaterialRecordV3) + sizeof(sceneFormat::MeshRecord);
constexpr usize V3_OBJECT_OFFSET =
    V3_VERTEX_OFFSET + V3_VERTEX_COUNT * sizeof(sceneFormat::VertexRecordV3) + V3_VERTEX_COUNT * sizeof(uint32);
constexpr usize V3_LIGHTING_OFFSET = V3_OBJECT_OFFSET + sizeof(sceneFormat::ObjectRecordV3);
constexpr usize V3_LIGHT_OFFSET = V3_LIGHTING_OFFSET + sizeof(sceneFormat::LightingRecord);
constexpr usize V3_ENVIRONMENT_OFFSET = V3_LIGHT_OFFSET + V3_LIGHT_COUNT * sizeof(sceneFormat::LightRecord);
constexpr usize V3_BUNDLE_BYTES = V3_ENVIRONMENT_OFFSET + V3_PIXEL_COUNT * sceneFormat::ENVIRONMENT_TEXEL_BYTES;
/// Version 5 alpha terms written into every fixture material.
struct FixtureAlpha final
{
    uint32 Mode = sceneFormat::ALPHA_OPAQUE;
    float32 Cutoff = 0;
};
/// Version 3 fixture, or the same scene as version 4 (VertexRecord without stored bake UVs)
/// or version 5 (MaterialRecordV5). Each of materialCount materials has one object.
Array<uint8>
MakeLightingFixture(uint32 version = sceneFormat::VERSION_3, uint32 materialCount = 1, FixtureAlpha alpha = {})
{
    const bool hasBakeCoordinates = sceneFormat::HasStoredBakeCoordinates(version);
    const bool hasAlpha = sceneFormat::HasMaterialAlpha(version);
    const usize extraRecords =
        (materialCount - 1) * (sizeof(sceneFormat::MaterialRecordV3) + sizeof(sceneFormat::ObjectRecordV3));
    const usize alphaBytes =
        hasAlpha == true
            ? materialCount * (sizeof(sceneFormat::MaterialRecordV5) - sizeof(sceneFormat::MaterialRecordV3))
            : 0;
    const usize vertexBytes =
        hasBakeCoordinates == true
            ? 0
            : V3_VERTEX_COUNT * (sizeof(sceneFormat::VertexRecordV3) - sizeof(sceneFormat::VertexRecord));
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(V3_BUNDLE_BYTES + extraRecords + alphaBytes - vertexBytes) == true);
    usize offset = 0;
    auto writeInteger = [&](uint32 value) {
        REQUIRE(
            ludus::foundation::core::TryWriteLittleEndian<uint32>(value, {bytes.GetData() + offset, sizeof(value)}) ==
            true);
        offset += sizeof(value);
    };
    auto writeIdentity = [&](uint64 value) {
        REQUIRE(
            ludus::foundation::core::TryWriteLittleEndian<uint64>(value, {bytes.GetData() + offset, sizeof(value)}) ==
            true);
        offset += sizeof(value);
    };
    auto writeNumber = [&](float32 value) {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(value));
        writeInteger(bits);
    };
    std::memcpy(bytes.GetData(), sceneFormat::MAGIC.data(), sceneFormat::MAGIC.size());
    offset = sceneFormat::MAGIC.size();
    for (uint32 value : {version, 1U, materialCount, 0U, materialCount})
    {
        writeInteger(value);
    }
    for (float32 value : {0.F, 0.F, 3.F, 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, 1.F})
    {
        writeNumber(value);
    }
    for (uint32 material = 0; material < materialCount; ++material)
    {
        writeInteger(sceneFormat::NO_TEXTURE);
        writeInteger(sceneFormat::ADDRESS_REPEAT);
        for (float32 value : {0.F, .5F, 1.F, 2.F, 3.F})
        {
            writeNumber(value);
        }
        writeInteger(sceneFormat::EMISSION_HAS_POWER);
        writeIdentity(41);
        writeNumber(1200);
        if (hasAlpha == true)
        {
            writeInteger(alpha.Mode);
            writeNumber(alpha.Cutoff);
        }
        writeInteger(0);
    }
    writeInteger(V3_VERTEX_COUNT);
    writeInteger(V3_VERTEX_COUNT);
    for (ludus::foundation::math::Vector3 position : {ludus::foundation::math::Vector3{0, 0, 0},
                                                      ludus::foundation::math::Vector3{1, 0, 0},
                                                      ludus::foundation::math::Vector3{0, 1, 0}})
    {
        for (float32 value : {position.X, position.Y, position.Z, 0.F, 0.F, 1.F, 4.F, 5.F})
        {
            writeNumber(value);
        }
        if (hasBakeCoordinates == true)
        {
            writeNumber(.25F);
            writeNumber(.75F);
        }
    }
    for (uint32 index : {0U, 1U, 2U})
    {
        writeInteger(index);
    }
    for (uint32 object = 0; object < materialCount; ++object)
    {
        writeInteger(0);
        writeInteger(object);
        for (float32 value : {1.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F})
        {
            writeNumber(value);
        }
        writeIdentity(101 + uint64{object});
    }
    writeInteger(sceneFormat::LIGHTING_PROFILE_REC709_PHOTOMETRIC);
    writeInteger(V3_LIGHT_COUNT);
    writeInteger(V3_PIXEL_COUNT);
    writeInteger(1);
    for (float32 value : {2.F, 3.F, 4.F})
    {
        writeNumber(value);
    }
    for (uint64 identity : {201ULL, 202ULL})
    {
        writeIdentity(identity);
        writeInteger(sceneFormat::LIGHT_SPOT);
        writeInteger(identity == 201 ? sceneFormat::LIGHT_ENABLED : 0);
        for (float32 value : {100.F, 200.F, 300.F, 1.F, 2.F, 3.F, 0.F, -1.F, 0.F, 50.F, .9F, .8F})
        {
            writeNumber(value);
        }
    }
    for (float32 value : {16.F, 8.F, 4.F, 1.F, 2.F, 3.F})
    {
        writeNumber(value);
    }
    REQUIRE(offset == bytes.GetSize());
    return bytes;
}
void SetFixtureWord(Array<uint8>& inoutBytes, usize offset, uint32 value)
{
    REQUIRE(
        ludus::foundation::core::TryWriteLittleEndian<uint32>(value, {inoutBytes.GetData() + offset, sizeof(value)}) ==
        true);
}
} // namespace
TEST_CASE("Cooked v3 preserves authored photometric lights, sided emitters, separate bake UVs and HDR",
          "[resources][scene]")
{
    Array<uint8> bytes = MakeLightingFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.Materials[0].HasEmissionPower == true);
    REQUIRE(scene.Materials[0].IsEmissionTwoSided == false);
    REQUIRE(scene.Materials[0].AreaSourceId == 41);
    REQUIRE(scene.Materials[0].EmissionPower == 1200);
    REQUIRE(scene.Objects[0].SourceId == 101);
    REQUIRE(scene.Meshes[0].Texcoords[0].X == 4);
    REQUIRE(scene.Meshes[0].BakeTexcoords[0].X == .25F);
    REQUIRE(scene.Meshes[0].BakeTexcoords[0].Y == .75F);
    REQUIRE(scene.Lights.GetSize() == V3_LIGHT_COUNT);
    REQUIRE(scene.Lights[0].SourceId == 201);
    REQUIRE(scene.Lights[0].Kind == r::SceneLightKind::Spot);
    REQUIRE(scene.Lights[0].IntensityRgb.Y == 200);
    REQUIRE(scene.Lights[0].IsEnabled == true);
    REQUIRE(scene.Lights[1].IsEnabled == false);
    REQUIRE(scene.Environment.Width == 2);
    REQUIRE(scene.Environment.Height == 1);
    REQUIRE(scene.Environment.Rgb.Y == 3);
    REQUIRE(scene.Environment.Pixels[0].X == 16);
    REQUIRE(scene.Environment.Pixels[1].Z == 3);
    const uint64 expectedBytes = sizeof(r::SceneMaterial) + sizeof(r::SceneMesh) + sizeof(r::SceneObject) +
                                 V3_VERTEX_COUNT * (2 * sizeof(ludus::foundation::math::Vector3) +
                                                    2 * sizeof(ludus::foundation::math::Vector2) + sizeof(uint32)) +
                                 V3_LIGHT_COUNT * sizeof(r::SceneLight) +
                                 V3_PIXEL_COUNT * sizeof(ludus::foundation::math::Vector3);
    REQUIRE(scene.Bytes() == expectedBytes);
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
        REQUIRE(scene.Environment.Pixels[0].X == 16);
        REQUIRE(scene.Objects[0].SourceId == 101);
    }
}
TEST_CASE("Scene definition copies own every array and leave the source shared and unchanged", "[resources][scene]")
{
    Array<uint8> bytes = MakeLightingFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    r::SceneDefinition copy;
    REQUIRE(scene.TryCopyTo(copy) == r::Status::Ok);
    REQUIRE(copy.Bytes() == scene.Bytes());
    REQUIRE(copy.Meshes.GetSize() == scene.Meshes.GetSize());
    REQUIRE(copy.Objects.GetSize() == scene.Objects.GetSize());
    CHECK(copy.Meshes[0].Positions.GetData() != scene.Meshes[0].Positions.GetData());
    CHECK(copy.Meshes[0].BakeTexcoords[0].X == scene.Meshes[0].BakeTexcoords[0].X);
    CHECK(copy.Meshes[0].Indices.GetSize() == scene.Meshes[0].Indices.GetSize());
    CHECK(copy.Materials[0].AreaSourceId == 41);
    CHECK(copy.Objects[0].SourceId == 101);
    CHECK(copy.Lights[0].Kind == r::SceneLightKind::Spot);
    CHECK(copy.Environment.Width == scene.Environment.Width);
    CHECK(copy.Environment.Pixels[1].Z == scene.Environment.Pixels[1].Z);
    CHECK(copy.Eye == scene.Eye);
    CHECK(copy.VerticalFov == scene.VerticalFov);
    copy.Objects[0].Transform.Translation.X += 5;
    copy.Meshes[0].Positions[0].X += 5;
    CHECK(scene.Objects[0].Transform.Translation.X + 5 == copy.Objects[0].Transform.Translation.X);
    CHECK(scene.Meshes[0].Positions[0].X + 5 == copy.Meshes[0].Positions[0].X);
}
TEST_CASE("Cooked v3 rejects unknown contracts and invalid transport values atomically", "[resources][scene]")
{
    const Array<uint8> original = MakeLightingFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(original.GetData(), original.GetSize(), scene) == r::Status::Ok);
    struct Mutation final
    {
        usize Offset;
        uint32 Word;
    };
    for (const Mutation mutation :
         {Mutation{V3_MATERIAL_OFFSET + offsetof(sceneFormat::MaterialRecordV3, EmissionFlags), 4},
          Mutation{V3_MATERIAL_OFFSET + offsetof(sceneFormat::MaterialRecordV3, AreaSourceId), 0},
          Mutation{V3_MATERIAL_OFFSET + offsetof(sceneFormat::MaterialRecordV3, Reserved), 1},
          Mutation{V3_VERTEX_OFFSET + offsetof(sceneFormat::VertexRecordV3, BakeUv), 0x40000000U},
          Mutation{V3_OBJECT_OFFSET + offsetof(sceneFormat::ObjectRecordV3, SourceId), 0},
          Mutation{V3_LIGHTING_OFFSET + offsetof(sceneFormat::LightingRecord, Profile), 2},
          Mutation{V3_LIGHTING_OFFSET + offsetof(sceneFormat::LightingRecord, LightCount), sceneFormat::MAX_LIGHTS + 1},
          Mutation{V3_LIGHTING_OFFSET + offsetof(sceneFormat::LightingRecord, EnvironmentWidth), 0},
          Mutation{V3_LIGHT_OFFSET + offsetof(sceneFormat::LightRecord, Kind), 3},
          Mutation{V3_LIGHT_OFFSET + offsetof(sceneFormat::LightRecord, Flags), 2},
          Mutation{V3_LIGHT_OFFSET + offsetof(sceneFormat::LightRecord, IntensityRgb), 0xBF800000U},
          Mutation{V3_LIGHT_OFFSET + offsetof(sceneFormat::LightRecord, InnerCos), 0x3F4CCCCDU},
          Mutation{V3_LIGHT_OFFSET + offsetof(sceneFormat::LightRecord, PositionWorld), 0x49800000U},
          Mutation{V3_LIGHT_OFFSET + sizeof(sceneFormat::LightRecord), 201},
          Mutation{V3_ENVIRONMENT_OFFSET, 0x7FC00000U}})
    {
        Array<uint8> bytes;
        REQUIRE(bytes.TryResize(original.GetSize()) == true);
        std::memcpy(bytes.GetData(), original.GetData(), original.GetSize());
        SetFixtureWord(bytes, mutation.Offset, mutation.Word);
        CAPTURE(mutation.Offset, mutation.Word);
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Failed);
        REQUIRE(scene.Materials[0].AreaSourceId == 41);
        REQUIRE(scene.Environment.Pixels[0].X == 16);
    }
}
TEST_CASE("Cooked v4 keeps v3 lighting records with indexed meshes and implicit bake charts", "[resources][scene]")
{
    const Array<uint8> bytes = MakeLightingFixture(sceneFormat::VERSION_4);
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.Materials[0].AreaSourceId == 41);
    REQUIRE(scene.Materials[0].EmissionPower == 1200);
    REQUIRE(scene.Objects[0].SourceId == 101);
    REQUIRE(scene.Meshes[0].Texcoords[0].X == 4);
    REQUIRE(scene.Meshes[0].Indices.GetSize() == V3_VERTEX_COUNT);
    // No stored chart coordinates: consumers derive them with TryGetBakeChartUv.
    REQUIRE(scene.Meshes[0].BakeTexcoords.IsEmpty() == true);
    REQUIRE(scene.Lights.GetSize() == V3_LIGHT_COUNT);
    REQUIRE(scene.Environment.Pixels[1].Z == 3);
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
        REQUIRE(scene.Objects[0].SourceId == 101);
    }
    Array<uint8> unknown;
    REQUIRE(unknown.TryResize(bytes.GetSize()) == true);
    std::memcpy(unknown.GetData(), bytes.GetData(), bytes.GetSize());
    SetFixtureWord(unknown, sceneFormat::MAGIC.size(), sceneFormat::VERSION_5 + 1);
    REQUIRE(r::SceneDefinition::Decode(unknown.GetData(), unknown.GetSize(), scene) == r::Status::Failed);
}
TEST_CASE("Legacy cooked lighting retains two-sided emitters and deterministic scene identities", "[resources][scene]")
{
    for (uint32 version : {sceneFormat::VERSION_1, sceneFormat::VERSION_2})
    {
        const Array<uint8> bytes = SceneFixture(version);
        r::SceneDefinition scene;
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
        REQUIRE(scene.Materials[0].IsEmissionTwoSided == true);
        REQUIRE(scene.Materials[0].HasEmissionPower == false);
        REQUIRE(scene.Materials[0].AreaSourceId == 1);
        REQUIRE(scene.Objects[0].SourceId == 1);
        REQUIRE(scene.Lights.IsEmpty() == true);
        REQUIRE(scene.Environment.Pixels.IsEmpty() == true);
        REQUIRE(scene.Environment.Rgb.X == 0);
        REQUIRE(scene.Meshes[0].BakeTexcoords.IsEmpty() == true);
    }
}
TEST_CASE("Cooked v5 carries material alpha masks and admits the import profile's counts", "[resources][scene]")
{
    constexpr float32 CUTOFF = .25F;
    // More materials and objects than the resident reference profile admits.
    constexpr uint32 MATERIAL_COUNT = sceneFormat::MAX_MATERIALS + 1;
    const Array<uint8> bytes = MakeLightingFixture(sceneFormat::VERSION_5,
                                                   MATERIAL_COUNT,
                                                   { .Mode = sceneFormat::ALPHA_MASKED, .Cutoff = CUTOFF });
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.Materials.GetSize() == MATERIAL_COUNT);
    REQUIRE(scene.Objects.GetSize() == MATERIAL_COUNT);
    REQUIRE(scene.Materials[MATERIAL_COUNT - 1].IsAlphaMasked == true);
    REQUIRE(scene.Materials[MATERIAL_COUNT - 1].AlphaCutoff == CUTOFF);
    REQUIRE(scene.Objects[MATERIAL_COUNT - 1].Material == MATERIAL_COUNT - 1);
    REQUIRE(scene.Materials[0].EmissionPower == 1200);
    REQUIRE(scene.Meshes[0].BakeTexcoords.IsEmpty() == true);
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
        REQUIRE(scene.Materials[0].AlphaCutoff == CUTOFF);
    }

    // The same counts exceed the resident reference profile of version 4.
    const Array<uint8> resident = MakeLightingFixture(sceneFormat::VERSION_4, MATERIAL_COUNT);
    r::SceneDefinition rejected;
    REQUIRE(r::SceneDefinition::Decode(resident.GetData(), resident.GetSize(), rejected) == r::Status::Failed);

    const Array<uint8> opaque = MakeLightingFixture(sceneFormat::VERSION_5);
    REQUIRE(r::SceneDefinition::Decode(opaque.GetData(), opaque.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.Materials[0].IsAlphaMasked == false);
    REQUIRE(scene.Materials[0].AlphaCutoff == 0);

    // Unknown alpha modes, an opaque cutoff and out-of-range thresholds are rejected.
    for (const FixtureAlpha invalid : {FixtureAlpha{ .Mode = sceneFormat::ALPHA_MASKED + 1, .Cutoff = 0 },
                                       FixtureAlpha{ .Mode = sceneFormat::ALPHA_OPAQUE, .Cutoff = CUTOFF },
                                       FixtureAlpha{ .Mode = sceneFormat::ALPHA_MASKED, .Cutoff = -CUTOFF },
                                       FixtureAlpha{ .Mode = sceneFormat::ALPHA_MASKED, .Cutoff = 1 + CUTOFF }})
    {
        const Array<uint8> malformed = MakeLightingFixture(sceneFormat::VERSION_5, 1, invalid);
        REQUIRE(r::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) == r::Status::Failed);
        REQUIRE(scene.Materials[0].IsAlphaMasked == false);
    }
}
namespace
{
/// Layered terrain images appended after the surface-map fixture's two textures (version 22).
struct TerrainFixture final
{
    uint32 ColorAtlas = 2;
    uint32 SurfaceAtlas = 3;
    uint32 Control = 4;
    uint32 AtlasHeight = sceneFormat::GetTerrainAtlasHeight(1);
    uint8 WeightTotal = sceneFormat::TERRAIN_LAYER_WEIGHT_ONE;
};
constexpr uint32 TERRAIN_FIXTURE_TEXTURES = 3;
constexpr sceneFormat::TerrainLayerDimensions TERRAIN_FIXTURE_DIMENSIONS
{
    .CellsX = 1,
    .CellsZ = 1,
    .CellsPerPatch = 1,
    .LayerCount = 1,
    .MacroWidth = 1,
    .MacroHeight = 1,
};
/// One planar layer that covers the single patch.
Array<uint8> MakeTerrainFixtureControl(const TerrainFixture& fixture)
{
    const usize rowBytes =
        usize{sceneFormat::GetTerrainControlWidth(TERRAIN_FIXTURE_DIMENSIONS)} * sceneFormat::TERRAIN_LAYER_TEXEL_BYTES;
    Array<uint8> control;
    REQUIRE(control.TryResize(rowBytes * sceneFormat::GetTerrainControlHeight(TERRAIN_FIXTURE_DIMENSIONS)) == true);
    std::memset(control.GetData(), 0, control.GetSize());
    ludus::foundation::StaticArray<uint8, LUDUS_TERRAIN_CONTROL_HEADER_TEXELS * sceneFormat::TERRAIN_LAYER_TEXEL_BYTES>
        header{};
    sceneFormat::WriteTerrainControlHeader(TERRAIN_FIXTURE_DIMENSIONS, header);
    std::memcpy(control.GetData(), header.GetData(), header.GetSize());
    sceneFormat::WriteTerrainLayerRecord({}, 0, control.GetData() + LUDUS_TERRAIN_CONTROL_LAYER_ROW * rowBytes);
    control[LUDUS_TERRAIN_CONTROL_PALETTE_ROW * rowBytes] = 1;
    for (uint32 row = 0; row < sceneFormat::GetTerrainWeightHeight(TERRAIN_FIXTURE_DIMENSIONS); ++row)
    {
        for (uint32 column = 0; column < sceneFormat::GetTerrainWeightWidth(TERRAIN_FIXTURE_DIMENSIONS); ++column)
        {
            control[(LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + row) * rowBytes +
                    column * sceneFormat::TERRAIN_LAYER_TEXEL_BYTES] = fixture.WeightTotal;
        }
    }
    return control;
}
/// Version 6 material map terms and one vertex tangent of the surface-map fixture.
struct SurfaceFixture final
{
    uint32 Texture = 0;
    uint32 SurfaceTexture = 1;
    uint32 EmissionTexture = 0;
    float32 NormalScale = 2;
    float32 TangentW = 1;
    float32 TangentX = 1;
    float32 TangentZ = 0;
    uint32 Version = sceneFormat::VERSION_6;
    uint32 Address = sceneFormat::ADDRESS_REPEAT;
    float32 CliffRepeatMetres = 0;
    const TerrainFixture* TerrainOrNull = nullptr;
    bool HasEmptyAnalyticTrailer = true; ///< Version 22 on: end with zero analytic surfaces.
    bool HasEmptyFoliageTable = false;   ///< Version 24 on: then end with zero foliage sets and parts.
    const sceneFormat::LightRecord* LightOrNull = nullptr; ///< The only analytic light.
};
/// Two 1x1 textures, one material using them and one tangent-framed triangle (version 6).
Array<uint8> MakeSurfaceFixture(const SurfaceFixture& fixture = {})
{
    Array<uint8> bytes;
    usize offset = 0;
    auto writeInteger = [&](uint32 value) {
        REQUIRE(bytes.TryResize(offset + sizeof(value)) == true);
        REQUIRE(
            ludus::foundation::core::TryWriteLittleEndian<uint32>(value, {bytes.GetData() + offset, sizeof(value)}) ==
            true);
        offset += sizeof(value);
    };
    auto writeNumber = [&](float32 value) {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(value));
        writeInteger(bits);
    };
    REQUIRE(bytes.TryResize(sceneFormat::MAGIC.size()) == true);
    std::memcpy(bytes.GetData(), sceneFormat::MAGIC.data(), sceneFormat::MAGIC.size());
    offset = sceneFormat::MAGIC.size();
    const uint32 textureCount = fixture.TerrainOrNull == nullptr ? 2 : 2 + TERRAIN_FIXTURE_TEXTURES;
    for (uint32 value : {fixture.Version, 1U, 1U, textureCount, 1U})
    {
        writeInteger(value);
    }
    for (float32 value : {0.F, 0.F, 3.F, 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, 1.F})
    {
        writeNumber(value);
    }
    for (uint32 texel : {0xff8040c0U, 0x80ff80ffU})
    {
        writeInteger(1);
        writeInteger(1);
        writeInteger(sceneFormat::TEXEL_BYTES);
        writeInteger(texel);
    }
    if (fixture.TerrainOrNull != nullptr)
    {
        const auto writeTexture = [&](uint32 width, uint32 height, const Array<uint8>& texels) {
            writeInteger(width);
            writeInteger(height);
            writeInteger(static_cast<uint32>(texels.GetSize()));
            REQUIRE(bytes.TryResize(offset + texels.GetSize()) == true);
            std::memcpy(bytes.GetData() + offset, texels.GetData(), texels.GetSize());
            offset += texels.GetSize();
        };
        const uint32 atlasHeight = fixture.TerrainOrNull->AtlasHeight;
        Array<uint8> atlas;
        REQUIRE(atlas.TryResize(usize{sceneFormat::TERRAIN_LAYER_ATLAS_WIDTH} * atlasHeight *
                                sceneFormat::TEXEL_BYTES) == true);
        std::memset(atlas.GetData(), 0, atlas.GetSize());
        writeTexture(LUDUS_TERRAIN_LAYER_ATLAS_WIDTH, atlasHeight, atlas);
        writeTexture(LUDUS_TERRAIN_LAYER_ATLAS_WIDTH, atlasHeight, atlas);
        writeTexture(sceneFormat::GetTerrainControlWidth(TERRAIN_FIXTURE_DIMENSIONS),
                     sceneFormat::GetTerrainControlHeight(TERRAIN_FIXTURE_DIMENSIONS),
                     MakeTerrainFixtureControl(*fixture.TerrainOrNull));
    }
    writeInteger(fixture.Texture);
    writeInteger(fixture.Address);
    for (float32 value : {.5F, .5F, 0.F, 0.F, 0.F})
    {
        writeNumber(value);
    }
    writeInteger(0);
    writeInteger(0);
    writeInteger(0);
    writeNumber(0);
    writeInteger(sceneFormat::ALPHA_OPAQUE);
    writeNumber(0);
    writeInteger(fixture.SurfaceTexture);
    writeInteger(fixture.EmissionTexture);
    writeNumber(fixture.NormalScale);
    if (fixture.Version >= sceneFormat::VERSION_20)
    {
        const sceneFormat::MaterialScattering scattering{};
        writeInteger(0);
        writeInteger(0);
        for (usize i = 0; i < sceneFormat::MAX_MATERIAL_NAME_BYTES; i += sizeof(uint32))
        {
            writeInteger(0);
        }
        writeInteger(static_cast<uint32>(scattering.Model));
        for (usize i = 0; i < sceneFormat::MATERIAL_RGB_CHANNELS; ++i)
        {
            writeNumber(1);
        }
        for (float32 value : scattering.Eta)
        {
            writeNumber(value);
        }
        for (float32 value : scattering.K)
        {
            writeNumber(value);
        }
        writeNumber(scattering.AlphaU);
        writeNumber(scattering.AlphaV);
        writeNumber(scattering.CoatingEta);
        writeNumber(scattering.CoatingThickness);
        writeNumber(fixture.CliffRepeatMetres);
    }
    if (fixture.Version >= sceneFormat::VERSION_22)
    {
        const TerrainFixture* terrainOrNull = fixture.TerrainOrNull;
        writeInteger(terrainOrNull == nullptr ? sceneFormat::NO_TEXTURE : terrainOrNull->ColorAtlas);
        writeInteger(terrainOrNull == nullptr ? sceneFormat::NO_TEXTURE : terrainOrNull->SurfaceAtlas);
        writeInteger(terrainOrNull == nullptr ? sceneFormat::NO_TEXTURE : terrainOrNull->Control);
    }
    writeInteger(3);
    writeInteger(3);
    for (usize vertex = 0; vertex < 3; ++vertex)
    {
        for (float32 value : {vertex == 1 ? 1.F : 0.F, vertex == 2 ? 1.F : 0.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F})
        {
            writeNumber(value);
        }
        // The last vertex has no tangent (all zero); the others carry the fixture's frame.
        const bool hasTangent = vertex != 2;
        for (float32 value : {hasTangent == true ? fixture.TangentX : 0.F,
                              0.F,
                              hasTangent == true ? fixture.TangentZ : 0.F,
                              hasTangent == true ? fixture.TangentW : 0.F})
        {
            writeNumber(value);
        }
    }
    for (uint32 index : {0U, 1U, 2U})
    {
        writeInteger(index);
    }
    writeInteger(0);
    writeInteger(0);
    for (float32 value : {1.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F})
    {
        writeNumber(value);
    }
    writeInteger(1);
    writeInteger(0);
    writeInteger(sceneFormat::LIGHTING_PROFILE_REC709_PHOTOMETRIC);
    for (uint32 value : {fixture.LightOrNull == nullptr ? 0U : 1U, 0U, 0U})
    {
        writeInteger(value);
    }
    for (float32 value : {0.F, 0.F, 0.F})
    {
        writeNumber(value);
    }
    if (fixture.LightOrNull != nullptr)
    {
        constexpr uint32 WORD_BITS = 32;
        const sceneFormat::LightRecord& light = *fixture.LightOrNull;
        writeInteger(static_cast<uint32>(light.SourceId));
        writeInteger(static_cast<uint32>(light.SourceId >> WORD_BITS));
        writeInteger(light.Kind);
        writeInteger(light.Flags);
        for (float32 value : light.IntensityRgb)
        {
            writeNumber(value);
        }
        for (float32 value : light.PositionWorld)
        {
            writeNumber(value);
        }
        for (float32 value : light.DirectionWorld)
        {
            writeNumber(value);
        }
        writeNumber(light.Range);
        writeNumber(light.InnerCos);
        writeNumber(light.OuterCos);
    }
    if (fixture.Version >= sceneFormat::VERSION_22 && fixture.HasEmptyAnalyticTrailer == true)
    {
        writeInteger(0);
    }
    if (fixture.HasEmptyFoliageTable == true)
    {
        writeInteger(0);
        writeInteger(0);
    }
    return bytes;
}
} // namespace
TEST_CASE("Cooked cliff projection rejects invalid slots without replacing a decoded scene",
          "[resources][scene][cliff]")
{
    SurfaceFixture fixture;
    fixture.Version = sceneFormat::VERSION_20;
    fixture.EmissionTexture = sceneFormat::NO_TEXTURE;
    fixture.CliffRepeatMetres = 8;
    r::SceneDefinition scene;
    const auto decode = [&]() {
        const Array<uint8> bytes = MakeSurfaceFixture(fixture);
        return r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene);
    };
    REQUIRE(decode() == r::Status::Ok);
    REQUIRE(scene.Materials[0].CliffRepeatMetres == 8);
    SECTION("negative repeat")
    {
        fixture.CliffRepeatMetres = -1;
    }
    SECTION("clamp")
    {
        fixture.Address = sceneFormat::ADDRESS_CLAMP;
    }
    SECTION("emission map")
    {
        fixture.EmissionTexture = 0;
    }
    SECTION("missing surface")
    {
        fixture.SurfaceTexture = sceneFormat::NO_TEXTURE;
        fixture.NormalScale = 0;
    }
    REQUIRE(decode() == r::Status::Failed);
    CHECK(scene.Materials[0].CliffRepeatMetres == 8);
}

TEST_CASE("Cooked v22 carries layered terrain images and rejects any a shader could not resolve",
          "[resources][scene][terrain]")
{
    TerrainFixture terrain;
    SurfaceFixture fixture;
    fixture.Version = sceneFormat::VERSION_22;
    fixture.SurfaceTexture = sceneFormat::NO_TEXTURE;
    fixture.EmissionTexture = sceneFormat::NO_TEXTURE;
    fixture.NormalScale = 0;
    r::SceneDefinition scene;
    const auto decode = [&]() {
        const Array<uint8> bytes = MakeSurfaceFixture(fixture);
        return r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene);
    };
    // An ordinary material of the same version keeps its own maps.
    REQUIRE(decode() == r::Status::Ok);
    CHECK(scene.Materials[0].TerrainColorAtlas == sceneFormat::NO_TEXTURE);
    CHECK(scene.Materials[0].TerrainControl == sceneFormat::NO_TEXTURE);

    fixture.TerrainOrNull = &terrain;
    REQUIRE(decode() == r::Status::Ok);
    const r::SceneMaterial& material = scene.Materials[0];
    CHECK(material.Texture == 0);
    CHECK(material.TerrainColorAtlas == 2);
    CHECK(material.TerrainSurfaceAtlas == 3);
    REQUIRE(material.TerrainControl == 4);
    CHECK(scene.Textures[2].IsLinear == false);
    CHECK(scene.Textures[3].IsLinear == true);
    CHECK(scene.Textures[4].IsLinear == true);

    SECTION("missing control")
    {
        terrain.Control = sceneFormat::NO_TEXTURE;
    }
    SECTION("texture past the table")
    {
        terrain.SurfaceAtlas = 2 + TERRAIN_FIXTURE_TEXTURES;
    }
    SECTION("one atlas as colour and linear data")
    {
        terrain.SurfaceAtlas = terrain.ColorAtlas;
    }
    SECTION("atlas without a slot for the layer")
    {
        terrain.AtlasHeight = 1;
    }
    SECTION("weights that do not sum to one")
    {
        terrain.WeightTotal = 1;
    }
    SECTION("emission map")
    {
        fixture.EmissionTexture = 0;
    }
    SECTION("surface map")
    {
        fixture.SurfaceTexture = 1;
    }
    SECTION("cliff repeat")
    {
        fixture.CliffRepeatMetres = 1;
    }
    REQUIRE(decode() == r::Status::Failed);
    CHECK(scene.Materials[0].TerrainControl == 4);
}

TEST_CASE("Cooked v6 carries linear surface maps, emission maps and vertex tangents", "[resources][scene]")
{
    const Array<uint8> bytes = MakeSurfaceFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.Textures.GetSize() == 2);
    CHECK(scene.Textures[0].IsLinear == false);
    CHECK(scene.Textures[1].IsLinear == true);
    const r::SceneMaterial& material = scene.Materials[0];
    CHECK(material.SurfaceTexture == 1);
    CHECK(material.EmissionTexture == 0);
    CHECK(material.NormalScale == 2);
    CHECK(material.CliffRepeatMetres == 0);
    const r::SceneMesh& mesh = scene.Meshes[0];
    REQUIRE(mesh.Tangents.GetSize() == 3);
    CHECK(mesh.Tangents[0].X == 1);
    CHECK(mesh.Tangents[0].W == 1);
    CHECK(mesh.Tangents[2].W == 0);
    CHECK(mesh.BakeTexcoords.IsEmpty() == true);
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
        REQUIRE(scene.Materials[0].NormalScale == 2);
    }

    // A surface map is linear data: no material may sample it as colour; maps must exist;
    // the strength is bounded and needs a map; tangents need a sign and a direction.
    for (const SurfaceFixture& invalid : {SurfaceFixture{ .Texture = 1 },
                                          SurfaceFixture{ .EmissionTexture = 1 },
                                          SurfaceFixture{ .SurfaceTexture = 2 },
                                          SurfaceFixture{ .EmissionTexture = 2 },
                                          SurfaceFixture{ .NormalScale = sceneFormat::MAX_NORMAL_SCALE + 1 },
                                          SurfaceFixture{ .NormalScale = -1 },
                                          SurfaceFixture{ .SurfaceTexture = sceneFormat::NO_TEXTURE },
                                          SurfaceFixture{ .TangentW = .5F },
                                          SurfaceFixture{ .TangentW = 0 },
                                          SurfaceFixture{ .TangentX = 0 },
                                          SurfaceFixture{ .TangentX = 0, .TangentZ = 1 }})
    {
        const Array<uint8> malformed = MakeSurfaceFixture(invalid);
        REQUIRE(r::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) == r::Status::Failed);
        REQUIRE(scene.Materials[0].SurfaceTexture == 1);
    }
}

namespace
{
/// Trailer of a version 21 bundle: a sphere and a plane that use the fixture's only material.
struct AnalyticTrailerFixture final
{
    uint32 Version = sceneFormat::VERSION_21;
    uint32 Count = 2;
    uint64 SphereSourceId = 71;
    uint32 SphereKind = sceneFormat::ANALYTIC_SPHERE;
    uint32 SphereMaterial = 0;
    float32 SphereRadius = 2;
    float32 PlaneHeight = -1;
    sceneFormat::PlanarMask Mask{}; ///< Written after the surfaces when HasMask is set.
    bool HasMask = false;
    bool HasEmptyFoliageTable = true; ///< Version 24 on: end with zero foliage sets and parts.
};
constexpr uint64 PLANE_SOURCE_ID = 72;
Array<uint8> MakeAnalyticFixture(const AnalyticTrailerFixture& fixture = {})
{
    SurfaceFixture base;
    base.Version = fixture.Version;
    base.HasEmptyAnalyticTrailer = false;
    Array<uint8> bytes = MakeSurfaceFixture(base);
    const auto writeInteger = [&](uint32 value) {
        const usize offset = bytes.GetSize();
        REQUIRE(bytes.TryResize(offset + sizeof(value)) == true);
        REQUIRE(
            ludus::foundation::core::TryWriteLittleEndian<uint32>(value, {bytes.GetData() + offset, sizeof(value)}) ==
            true);
    };
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): fields in record order.
    const auto writeSurface = [&](uint64 sourceId, uint32 kind, uint32 material, float32 scale, float32 height) {
        constexpr uint32 WORD_BITS = 32;
        writeInteger(static_cast<uint32>(sourceId));
        writeInteger(static_cast<uint32>(sourceId >> WORD_BITS));
        writeInteger(kind);
        writeInteger(material);
        for (float32 value : {scale, 0.F, 0.F, 0.F, scale, 0.F, 0.F, 0.F, scale, 0.F, height, 0.F})
        {
            uint32 bits = 0;
            std::memcpy(&bits, &value, sizeof(value));
            writeInteger(bits);
        }
    };
    writeInteger(fixture.Count);
    writeSurface(fixture.SphereSourceId, fixture.SphereKind, fixture.SphereMaterial, fixture.SphereRadius, 0);
    writeSurface(PLANE_SOURCE_ID, sceneFormat::ANALYTIC_PLANE, 0, 1, fixture.PlaneHeight);
    if (fixture.HasMask == true)
    {
        writeInteger(fixture.Mask.OpeningCount);
        writeInteger(fixture.Mask.Flags);
        if (fixture.Mask.SegmentCount != 0)
        {
            writeInteger(fixture.Mask.SegmentCount);
            for (uint32 index = 0; index < fixture.Mask.SegmentCount && index < sceneFormat::MAX_PLANAR_SEGMENTS;
                 ++index)
            {
                const sceneFormat::PlanarMaskSegment& side = fixture.Mask.Segments[index];
                writeInteger(std::bit_cast<uint32>(side.BeginU));
                writeInteger(std::bit_cast<uint32>(side.BeginV));
                writeInteger(std::bit_cast<uint32>(side.EndU));
                writeInteger(std::bit_cast<uint32>(side.EndV));
            }
        }
        else
        {
            for (const sceneFormat::PlanarMaskOpening& opening : fixture.Mask.Openings)
            {
                writeInteger(std::bit_cast<uint32>(opening.BeginLocal));
                writeInteger(std::bit_cast<uint32>(opening.EndLocal));
            }
        }
    }
    if (sceneFormat::HasFoliage(fixture.Version) == true && fixture.HasEmptyFoliageTable == true)
    {
        writeInteger(0);
        writeInteger(0);
    }
    return bytes;
}
} // namespace
TEST_CASE("Cooked v21 to v23 carry analytic surfaces and reject invalid ones atomically",
          "[resources][scene][analytic-surface]")
{
    const Array<uint8> bytes = MakeAnalyticFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.AnalyticSurfaces.GetSize() == 2);
    CHECK(scene.AnalyticSurfaces[0].SourceId == 71);
    CHECK(scene.AnalyticSurfaces[0].Kind == r::SceneAnalyticSurfaceKind::Sphere);
    CHECK(scene.AnalyticSurfaces[0].Transform.Columns[1].Y == 2);
    CHECK(scene.AnalyticSurfaces[1].SourceId == PLANE_SOURCE_ID);
    CHECK(scene.AnalyticSurfaces[1].Kind == r::SceneAnalyticSurfaceKind::Plane);
    CHECK(scene.AnalyticSurfaces[1].Transform.Translation.Y == -1);
    r::SceneDefinition copy;
    REQUIRE(scene.TryCopyTo(copy) == r::Status::Ok);
    REQUIRE(copy.AnalyticSurfaces.GetSize() == 2);
    CHECK(copy.AnalyticSurfaces[1].SourceId == PLANE_SOURCE_ID);

    // Any truncation, including inside the trailer, keeps the last good definition.
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
        REQUIRE(scene.AnalyticSurfaces.GetSize() == 2);
    }
    for (const AnalyticTrailerFixture& invalid :
         {AnalyticTrailerFixture{ .Count = 1 },
          AnalyticTrailerFixture{ .Count = 3 },
          AnalyticTrailerFixture{ .Count = sceneFormat::MAX_ANALYTIC_SURFACES + 1 },
          AnalyticTrailerFixture{ .SphereSourceId = 0 },
          AnalyticTrailerFixture{ .SphereSourceId = PLANE_SOURCE_ID },
          AnalyticTrailerFixture{ .SphereSourceId = 1 },
          AnalyticTrailerFixture{ .SphereKind = 0 },
          AnalyticTrailerFixture{ .SphereKind = sceneFormat::ANALYTIC_PLANE + 1 },
          // A half-plane needs version 23, so that an older reader rejects the bundle by its version.
          AnalyticTrailerFixture{ .SphereKind = sceneFormat::ANALYTIC_HALF_PLANE },
          AnalyticTrailerFixture
          {
              .Version = sceneFormat::VERSION_22,
              .SphereKind = sceneFormat::ANALYTIC_HALF_PLANE,
          },
          AnalyticTrailerFixture
          {
              .Version = sceneFormat::VERSION_23,
              .SphereKind = sceneFormat::ANALYTIC_HALF_PLANE + 1,
          },
          AnalyticTrailerFixture{ .SphereMaterial = 1 },
          AnalyticTrailerFixture{ .SphereRadius = 0 },
          AnalyticTrailerFixture{ .SphereRadius = std::numeric_limits<float32>::infinity() },
          AnalyticTrailerFixture{ .PlaneHeight = std::numeric_limits<float32>::quiet_NaN() }})
    {
        const Array<uint8> malformed = MakeAnalyticFixture(invalid);
        REQUIRE(r::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) == r::Status::Failed);
        REQUIRE(scene.AnalyticSurfaces.GetSize() == 2);
    }

    const Array<uint8> halfPlane =
        MakeAnalyticFixture({ .Version = sceneFormat::VERSION_23, .SphereKind = sceneFormat::ANALYTIC_HALF_PLANE });
    REQUIRE(r::SceneDefinition::Decode(halfPlane.GetData(), halfPlane.GetSize(), scene) == r::Status::Ok);
    CHECK(scene.AnalyticSurfaces[0].Kind == r::SceneAnalyticSurfaceKind::HalfPlane);
    CHECK(scene.AnalyticSurfaces[1].Kind == r::SceneAnalyticSurfaceKind::Plane);

    // A mirrored transform is invertible, so it is valid.
    const Array<uint8> mirrored = MakeAnalyticFixture({ .SphereRadius = -2 });
    CHECK(r::SceneDefinition::Decode(mirrored.GetData(), mirrored.GetSize(), scene) == r::Status::Ok);
}

TEST_CASE("Cooked v26 validates the directed loops before publishing the screen",
          "[resources][scene][analytic-surface][planar-mask]")
{
    const AnalyticTrailerFixture valid
    {
        .Version = sceneFormat::VERSION_26,
        .SphereKind = sceneFormat::ANALYTIC_PLANAR_MASK,
        .Mask =
        {
            .Flags = 1,
            .SegmentCount = 4,
            .Segments = {{-1, -1, 1, -1}, {1, -1, 1, 1}, {1, 1, -1, 1}, {-1, 1, -1, -1}},
        },
        .HasMask = true,
    };
    const Array<uint8> bytes = MakeAnalyticFixture(valid);
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.AnalyticSurfaces.GetSize() == 2);
    CHECK(scene.AnalyticSurfaces[0].Mask.IsOccupiedAtInfinity == true);
    CHECK(scene.AnalyticSurfaces[0].Mask.Segments[2].EndU == -1);
    const auto reject = [&scene](const AnalyticTrailerFixture& fixture) {
        const Array<uint8> malformed = MakeAnalyticFixture(fixture);
        CHECK(r::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) == r::Status::Failed);
        CHECK(scene.AnalyticSurfaces[0].Mask.SegmentCount == 4);
    };
    AnalyticTrailerFixture invalid = valid;
    invalid.Version = sceneFormat::VERSION_25;
    reject(invalid);
    invalid = valid;
    invalid.Mask.Flags = 2;
    reject(invalid);
    invalid = valid;
    invalid.Mask.Segments[1].BeginU = 0;
    reject(invalid);
    invalid = valid;
    invalid.Mask.SegmentCount = 3;
    reject(invalid);
    invalid.Mask.SegmentCount = sceneFormat::MAX_PLANAR_SEGMENTS + 1;
    reject(invalid);
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
    }
}

TEST_CASE("Cooked v25 carries planar mask openings and rejects invalid ones atomically",
          "[resources][scene][analytic-surface][planar-mask]")
{
    const AnalyticTrailerFixture valid
    {
        .Version = sceneFormat::VERSION_25,
        .SphereKind = sceneFormat::ANALYTIC_PLANAR_MASK,
        .Mask = { .OpeningCount = 2, .Openings = {{-3, -1}, {1, 3}} },
        .HasMask = true,
    };
    const Array<uint8> bytes = MakeAnalyticFixture(valid);
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.AnalyticSurfaces.GetSize() == 2);
    r::SceneDefinition copy;
    REQUIRE(scene.TryCopyTo(copy) == r::Status::Ok);
    const r::SceneAnalyticSurface& surface = copy.AnalyticSurfaces[0];
    CHECK(surface.Kind == r::SceneAnalyticSurfaceKind::PlanarMask);
    CHECK(surface.Mask.OpeningCount == 2);
    CHECK(surface.Mask.Openings[0].BeginLocal == -3);
    CHECK(surface.Mask.Openings[1].EndLocal == 3);
    CHECK(copy.AnalyticSurfaces[1].Kind == r::SceneAnalyticSurfaceKind::Plane);
    CHECK(copy.AnalyticSurfaces[1].Mask.OpeningCount == 0);
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
    }

    const auto reject = [&scene](const AnalyticTrailerFixture& fixture) {
        const Array<uint8> malformed = MakeAnalyticFixture(fixture);
        CHECK(r::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) == r::Status::Failed);
        CHECK(scene.AnalyticSurfaces[0].Mask.OpeningCount == 2);
    };
    // An older version, a mask record that no surface claims, and a claimed record that is missing.
    AnalyticTrailerFixture invalid = valid;
    invalid.Version = sceneFormat::VERSION_24;
    reject(invalid);
    invalid = valid;
    invalid.SphereKind = sceneFormat::ANALYTIC_HALF_PLANE;
    reject(invalid);
    invalid = valid;
    invalid.HasMask = false;
    reject(invalid);
    // Overlap, contact, and stored values that the mask does not use.
    invalid = valid;
    invalid.Mask.Openings[1].BeginLocal = -2;
    reject(invalid);
    invalid.Mask.Openings[1].BeginLocal = -1;
    reject(invalid);
    invalid = valid;
    invalid.Mask.OpeningCount = 1;
    reject(invalid);
    invalid = valid;
    invalid.Mask.Flags = sceneFormat::PLANAR_MASK_OPEN_BELOW;
    reject(invalid);

    AnalyticTrailerFixture knife = valid;
    knife.Mask = { .OpeningCount = 1, .Flags = sceneFormat::PLANAR_MASK_OPEN_BELOW, .Openings = {{0, 0.5F}} };
    const Array<uint8> knifeBytes = MakeAnalyticFixture(knife);
    CHECK(r::SceneDefinition::Decode(knifeBytes.GetData(), knifeBytes.GetSize(), scene) == r::Status::Ok);
}

namespace
{
/// Trailer of a version 24 bundle: no analytic surfaces, the golden LUFOL page set and one part of its first species.
struct FoliageTrailerFixture final
{
    uint32 SetCount = 1;
    uint32 PartCount = 1;
    uint64 SourceId = 81;
    uint64 DomainId = foliageGolden::DOMAIN_ID;
    uint64 TerrainRevision = foliageGolden::TERRAIN_REVISION;
    float32 SampleMetres = 0.5F;
    uint32 PageBytes = foliageGolden::ENCODED_BYTES;
    uint64 SpeciesKey = foliageGolden::SPECIES[0].Key;
    uint32 Set = 0;
    uint32 Variant = 2;
    uint32 Mesh = 0;
    uint32 Material = 0;
    uint32 LodMesh = 0;
    float32 LodPixels = 24;
    uint32 Flags = sceneFormat::FOLIAGE_PART_COSMETIC;
    uint32 Reserved = 0;
    bool HasTrailingByte = false;
};
constexpr float32 FOLIAGE_ORIGIN_Y = 3;
/// @param surfacesOrNull Analytic surfaces that precede the foliage, without a foliage table of their own; none if
/// null.
Array<uint8> MakeFoliageFixture(const FoliageTrailerFixture& fixture = {},
                                const AnalyticTrailerFixture* surfacesOrNull = nullptr)
{
    SurfaceFixture base;
    base.Version = sceneFormat::VERSION_24;
    Array<uint8> bytes = surfacesOrNull != nullptr ? MakeAnalyticFixture(*surfacesOrNull) : MakeSurfaceFixture(base);
    const auto writeInteger = [&]<typename IntegerType>(IntegerType value) {
        const usize offset = bytes.GetSize();
        REQUIRE(bytes.TryResize(offset + sizeof(value)) == true);
        REQUIRE(ludus::foundation::core::TryWriteLittleEndian<IntegerType>(value,
                                                                           {bytes.GetData() + offset, sizeof(value)}) ==
                true);
    };
    const auto writeNumber = [&](float32 value) {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(value));
        writeInteger(bits);
    };
    writeInteger(fixture.SetCount);
    writeInteger(fixture.PartCount);
    writeInteger(fixture.SourceId);
    writeInteger(fixture.DomainId);
    writeInteger(fixture.TerrainRevision);
    for (const float32 value : {fixture.SampleMetres, 1.F, FOLIAGE_ORIGIN_Y, -2.F})
    {
        writeNumber(value);
    }
    writeInteger(fixture.PageBytes);
    const usize pageOffset = bytes.GetSize();
    REQUIRE(bytes.TryResize(pageOffset + foliageGolden::ENCODED_BYTES) == true);
    usize written = 0;
    ludus::content::foliage_pages::FoliagePageDiagnostic diagnostic;
    REQUIRE(ludus::content::foliage_pages::WriteFoliagePageSet(
                foliageGolden::MakeDescription(),
                {},
                {bytes.GetData() + pageOffset, foliageGolden::ENCODED_BYTES},
                written,
                diagnostic) == ludus::content::foliage_pages::FoliagePageStatus::Ok);
    writeInteger(fixture.SpeciesKey);
    for (const uint32 value : {fixture.Set, fixture.Variant, fixture.Mesh, fixture.Material, fixture.LodMesh})
    {
        writeInteger(value);
    }
    writeNumber(fixture.LodPixels);
    writeInteger(fixture.Flags);
    writeInteger(fixture.Reserved);
    if (fixture.HasTrailingByte == true)
    {
        REQUIRE(bytes.TryAdd(0) == true);
    }
    return bytes;
}
} // namespace
TEST_CASE("Cooked v24 carries foliage page sets and rejects invalid ones atomically", "[resources][scene][foliage]")
{
    const Array<uint8> bytes = MakeFoliageFixture();
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    r::SceneDefinition copy;
    REQUIRE(scene.TryCopyTo(copy) == r::Status::Ok);
    CHECK(copy.Bytes() == scene.Bytes());
    CHECK(scene.Bytes() > foliageGolden::ENCODED_BYTES);
    for (const r::SceneDefinition* definition : {&scene, &copy})
    {
        REQUIRE(definition->FoliageSets.GetSize() == 1);
        const r::SceneFoliageSet& set = definition->FoliageSets[0];
        CHECK(set.SourceId == 81);
        CHECK(set.DomainId == foliageGolden::DOMAIN_ID);
        CHECK(set.TerrainRevision == foliageGolden::TERRAIN_REVISION);
        CHECK(set.SampleMetres == 0.5F);
        CHECK(set.OriginWorld.Y == FOLIAGE_ORIGIN_Y);
        CHECK(foliageGolden::ComputeDigest(set.Pages.AsView()) == foliageGolden::ENCODED_DIGEST);
        REQUIRE(definition->FoliageParts.GetSize() == 1);
        const r::SceneFoliagePart& part = definition->FoliageParts[0];
        CHECK(part.SpeciesKey == foliageGolden::SPECIES[0].Key);
        CHECK(part.Variant == 2);
        CHECK(part.LodPixels == 24);
        CHECK(part.IsCosmetic == true);
    }

    // Any truncation, including inside the page set, keeps the last good definition.
    for (usize count = 0; count < bytes.GetSize(); ++count)
    {
        REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), count, scene) == r::Status::Failed);
        REQUIRE(scene.FoliageSets.GetSize() == 1);
    }
    for (const FoliageTrailerFixture& invalid :
         {FoliageTrailerFixture{ .SetCount = 0 },
          FoliageTrailerFixture{ .SetCount = 2 },
          FoliageTrailerFixture{ .SetCount = sceneFormat::MAX_FOLIAGE_SETS + 1 },
          FoliageTrailerFixture{ .PartCount = 0 },
          FoliageTrailerFixture{ .PartCount = 2 },
          FoliageTrailerFixture{ .PartCount = sceneFormat::MAX_FOLIAGE_PARTS + 1 },
          FoliageTrailerFixture{ .SourceId = 0 },
          FoliageTrailerFixture{ .DomainId = foliageGolden::DOMAIN_ID + 1 },
          FoliageTrailerFixture{ .TerrainRevision = foliageGolden::TERRAIN_REVISION + 1 },
          FoliageTrailerFixture{ .SampleMetres = 0 },
          FoliageTrailerFixture{ .SampleMetres = std::numeric_limits<float32>::infinity() },
          FoliageTrailerFixture{ .PageBytes = foliageGolden::ENCODED_BYTES - 1 },
          FoliageTrailerFixture{ .PageBytes = std::numeric_limits<uint32>::max() },
          FoliageTrailerFixture{ .SpeciesKey = 1 },
          FoliageTrailerFixture{ .Set = 1 },
          FoliageTrailerFixture{ .Variant = foliageGolden::SPECIES[0].VariantCount },
          FoliageTrailerFixture{ .Mesh = 1 },
          FoliageTrailerFixture{ .Material = 1 },
          FoliageTrailerFixture{ .LodMesh = 1 },
          FoliageTrailerFixture{ .LodPixels = -1 },
          FoliageTrailerFixture{ .Flags = sceneFormat::FOLIAGE_PART_COSMETIC << 1U },
          FoliageTrailerFixture{ .Reserved = 1 },
          FoliageTrailerFixture{ .HasTrailingByte = true }})
    {
        const Array<uint8> malformed = MakeFoliageFixture(invalid);
        REQUIRE(r::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) == r::Status::Failed);
        REQUIRE(scene.FoliageSets.GetSize() == 1);
    }
}

TEST_CASE("Cooked v25 carries a planar mask beside foliage", "[resources][scene][foliage][planar-mask]")
{
    const AnalyticTrailerFixture surfaces
    {
        .Version = sceneFormat::VERSION_25,
        .SphereKind = sceneFormat::ANALYTIC_PLANAR_MASK,
        .Mask = { .OpeningCount = 1, .Openings = {{-1, 1}} },
        .HasMask = true,
        .HasEmptyFoliageTable = false,
    };
    const Array<uint8> bytes = MakeFoliageFixture({}, &surfaces);
    r::SceneDefinition scene;
    REQUIRE(r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == r::Status::Ok);
    REQUIRE(scene.AnalyticSurfaces.GetSize() == 2);
    CHECK(scene.AnalyticSurfaces[0].Mask.OpeningCount == 1);
    CHECK(scene.AnalyticSurfaces[0].Mask.Openings[0].EndLocal == 1);
    REQUIRE(scene.FoliageSets.GetSize() == 1);
    CHECK(foliageGolden::ComputeDigest(scene.FoliageSets[0].Pages.AsView()) == foliageGolden::ENCODED_DIGEST);
    CHECK(scene.FoliageParts.GetSize() == 1);
}
TEST_CASE("Cooked v27 carries the angular size of a directional light and rejects invalid ones atomically",
          "[resources][scene][lighting]")
{
    constexpr float32 SUN_RADIUS_RADIANS = 0.005F;
    const auto decode = [](uint32 version, const sceneFormat::LightRecord& light, r::SceneDefinition& outScene) {
        SurfaceFixture fixture;
        fixture.Version = version;
        fixture.HasEmptyFoliageTable = true;
        fixture.LightOrNull = &light;
        const Array<uint8> bytes = MakeSurfaceFixture(fixture);
        return r::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), outScene);
    };
    const sceneFormat::LightRecord sun
    {
        .SourceId = sceneFormat::ENVIRONMENT_SUN_SOURCE_ID,
        .Kind = sceneFormat::LIGHT_DIRECTIONAL,
        .Flags = sceneFormat::LIGHT_ENABLED | sceneFormat::LIGHT_ANGULAR_RADIUS,
        .IntensityRgb = {3, 2, 1},
        .PositionWorld = {SUN_RADIUS_RADIANS, 0, 0},
        .DirectionWorld = {0, -1, 0},
        .Range = 1,
        .InnerCos = 0.9F,
        .OuterCos = 0.8F,
    };
    r::SceneDefinition scene;
    REQUIRE(decode(sceneFormat::VERSION_27, sun, scene) == r::Status::Ok);
    REQUIRE(scene.Lights.GetSize() == 1);
    CHECK(scene.Lights[0].AngularRadiusRadians == SUN_RADIUS_RADIANS);
    CHECK(scene.Lights[0].PositionWorld == ludus::foundation::math::Vector3{});
    CHECK(scene.Lights[0].IsEnabled == true);
    CHECK(scene.Lights[0].SourceId == sceneFormat::ENVIRONMENT_SUN_SOURCE_ID);

    const auto reject = [&](uint32 version, const sceneFormat::LightRecord& light) {
        CHECK(decode(version, light, scene) == r::Status::Failed);
        CHECK(scene.Lights[0].AngularRadiusRadians == SUN_RADIUS_RADIANS);
    };
    // An older reader rejects the bundle by its version, so an older bundle cannot hold the flag.
    reject(sceneFormat::VERSION_26, sun);
    for (const float32 radius : {0.0F,
                                 -SUN_RADIUS_RADIANS,
                                 2 * sceneFormat::MAX_LIGHT_ANGULAR_RADIUS_RADIANS,
                                 std::numeric_limits<float32>::quiet_NaN()})
    {
        sceneFormat::LightRecord invalid = sun;
        invalid.PositionWorld[0] = radius;
        reject(sceneFormat::VERSION_27, invalid);
    }
    sceneFormat::LightRecord invalid = sun;
    invalid.PositionWorld[1] = 1;
    reject(sceneFormat::VERSION_27, invalid);
    invalid = sun;
    invalid.Kind = sceneFormat::LIGHT_SPOT;
    reject(sceneFormat::VERSION_27, invalid);
    invalid = sun;
    invalid.Flags = sceneFormat::LIGHT_FLAGS + 1;
    reject(sceneFormat::VERSION_27, invalid);

    // Without the flag, a directional light keeps its unused authored position and stays a parallel light.
    sceneFormat::LightRecord parallel = sun;
    parallel.Flags = sceneFormat::LIGHT_ENABLED;
    REQUIRE(decode(sceneFormat::VERSION_27, parallel, scene) == r::Status::Ok);
    CHECK(scene.Lights[0].AngularRadiusRadians == 0);
    CHECK(scene.Lights[0].PositionWorld.X == SUN_RADIUS_RADIANS);
}
