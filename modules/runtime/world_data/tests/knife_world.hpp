#pragma once

// A small host World shared by the World Data tests: knives with parents, a light and a camera. The document
// holds authored fields. Presented poses stay in the entities, as a simulation would keep them.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/content/content.h>
#include <ludus/runtime/world_data/authored_world_source.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <string_view>

namespace ludus::runtime::world_data::tests
{
using foundation::Array;
using foundation::float32;
using foundation::float64;
using foundation::StaticArray;
using foundation::math::Affine3;
using foundation::math::Vector3;
using render_script_staging::HostType;
using render_script_staging::HostValue;
using render_script_staging::ValueType;
using render_script_staging::WorldRecordField;
using render_script_staging::WorldRecordKey;
using render_script_staging::WorldRecordLayout;
using render_script_staging::WorldRecordMapping;
using variables::Progress;

inline constexpr usize FLOAT3_LANES = 3;
inline constexpr usize KNIFE_STRIDE = 48;
inline constexpr usize KNIFE_FIELD_COUNT = 4;
inline constexpr usize KNIFE_CAPACITY = 16;
inline constexpr WorldRecordKey KNIFE_KEY{content::render_graph_format::ShaderTarget::Metal, {{1}}};
inline constexpr StaticArray<WorldRecordField, KNIFE_FIELD_COUNT> KNIFE_FIELDS{{
    {"OriginWorld", ValueType::Float32, FLOAT3_LANES, 0},
    {"Reach", ValueType::Float32, 1, 12},
    {"DirectionWorld", ValueType::Float32, FLOAT3_LANES, 16},
    {"LightPositionWorld", ValueType::Float32, FLOAT3_LANES, 32},
}};
inline constexpr StaticArray<WorldDataColumn, KNIFE_FIELD_COUNT> KNIFE_COLUMNS{{
    {
        .Input = {"Knife.OriginWorld", HostType::Float32, FLOAT3_LANES, "m", "World"},
        .Kind = WorldDataColumnKind::PositionWorld,
    },
    {
        .Input = {"Knife.DirectionWorld", HostType::Float32, FLOAT3_LANES, {}, "World"},
        .Kind = WorldDataColumnKind::AxisXWorld,
    },
    { .Input = {"Knife.Reach", HostType::Float64, 1}, .Component = "knife", .Property = "reach" },
    {
        .Input = {"Light.PositionWorld", HostType::Float32, FLOAT3_LANES, "m", "World"},
        .Kind = WorldDataColumnKind::PositionWorld,
        .Entity = "light",
    },
}};
inline constexpr StaticArray<WorldRecordMapping, KNIFE_FIELD_COUNT> KNIFE_MAPPINGS{{
    { .Destination = "OriginWorld", .Source = "Knife.OriginWorld", .Unit = "m", .Space = "World" },
    { .Destination = "DirectionWorld", .Source = "Knife.DirectionWorld", .Space = "World" },
    {
        .Destination = "Reach",
        .Source = "Knife.Reach",
        .Convert = render_script_staging::Conversion::RoundToNearest,
    },
    { .Destination = "LightPositionWorld", .Source = "Light.PositionWorld", .Unit = "m", .Space = "World" },
}};

struct TestEntity final
{
    content::ResourceId Key;
    content::ResourceId Parent;
    Vector3 Position{0, 0, 0};
    float32 Angle = 0;
    float64 Reach = 1;
    bool IsKnife = false;
    bool IsEnabled = true;
    bool HasTag = false;
};

class KnifeWorld final : public AuthoredWorldSource
{
public:
    /// Light, camera and an arm that parents knives.
    KnifeWorld();

    TestEntity& Add(std::string_view key, std::string_view parent = {}, bool isKnife = true);
    void Remove(std::string_view key);
    [[nodiscard]] TestEntity& Get(std::string_view key);
    /// Write the entities into a new document and bind it, as a committed edit does.
    void Save();
    [[nodiscard]] WorldDataStatus ReadPose(std::string_view entity, Affine3& outEntityToWorld) noexcept override;

    /// Ascending by key.
    Array<TestEntity> Entities;

private:
    [[nodiscard]] usize findIndex(std::string_view key) const noexcept;

    Array<uint8> mText;
    foundation::parsing::JsonDocument mDocument;
    foundation::parsing::JsonDocument mSchema;
};

/// Tagged knives with the light position in every row.
[[nodiscard]] WorldDataDeclaration MakeKnifeDeclaration(usize capacity = KNIFE_CAPACITY);

/// Follows published versions the way a consumer would: patch the changed rows, or copy in full.
struct Mirror final
{
    uint64 Version = 0;
    uint64 Activation = 0;
    Array<uint8> Bytes;

    void Follow(const WorldDataRecords& records);
    [[nodiscard]] bool Matches(const WorldDataRecords& records) const;
};

/// Require the published version to equal a full extraction by a new session.
void RequireFullParity(KnifeWorld& inoutWorld,
                       const WorldDataSession& session,
                       const WorldDataDeclaration& declaration);
} // namespace ludus::runtime::world_data::tests
