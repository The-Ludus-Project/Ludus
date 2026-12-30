#pragma once

// A small host World with evaluated screens, shared by the renderer's boundary tests and the installed consumer. One
// WorldBoundaryProvider supplies both the records and the visibility surfaces of a World state.

#include "planar_screen_fixture.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/identity_records/world_query.h>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/world_boundaries.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <string_view>

namespace ludus::testing::screens
{
using namespace foundation;
namespace identity = content::identity_records;
namespace renderer = graphics::renderer;
namespace staging = runtime::render_script_staging;
namespace data = runtime::world_data;

inline constexpr std::string_view SCREEN_COMPONENT = "screen";
inline constexpr StaticArray<std::string_view, 1> SCREEN_COMPONENTS{{SCREEN_COMPONENT}};
inline constexpr usize VECTOR_WIDTH = 3;
inline constexpr usize BOUNDARY_COLUMN_COUNT = 3;
inline constexpr usize MAX_SCREENS = 8;
inline constexpr usize MAX_SCREEN_BOUNDARIES = MAX_SCREENS * renderer::MAX_ANALYTIC_EDGES;
/// Boundary fields in the order of KnifeEdgeData.
inline constexpr StaticArray<data::WorldDataColumn, BOUNDARY_COLUMN_COUNT> BOUNDARY_COLUMNS{{
    {
        .Input = {"Boundary.OriginWorld", staging::HostType::Float32, VECTOR_WIDTH, "m", "World"},
        .Kind = data::WorldDataColumnKind::Element,
        .Property = renderer::BOUNDARY_ORIGIN_FIELD,
    },
    {
        .Input = {"Boundary.DirectionWorld", staging::HostType::Float32, VECTOR_WIDTH, {}, "World"},
        .Kind = data::WorldDataColumnKind::Element,
        .Property = renderer::BOUNDARY_DIRECTION_FIELD,
    },
    {
        .Input = {"Boundary.CoveredDirectionWorld", staging::HostType::Float32, VECTOR_WIDTH, {}, "World"},
        .Kind = data::WorldDataColumnKind::Element,
        .Property = renderer::BOUNDARY_COVERED_DIRECTION_FIELD,
    },
}};
inline constexpr StaticArray<staging::WorldRecordMapping, BOUNDARY_COLUMN_COUNT> BOUNDARY_MAPPINGS{{
    { .Destination = "OriginWorld", .Source = "Boundary.OriginWorld", .Unit = "m", .Space = "World" },
    { .Destination = "DirectionWorld", .Source = "Boundary.DirectionWorld", .Space = "World" },
    { .Destination = "CoveredDirectionWorld", .Source = "Boundary.CoveredDirectionWorld", .Space = "World" },
}};
/// Keep the lines that KnifeEdgeData can represent.
inline constexpr StaticArray<data::WorldElementPredicate, 1> INFINITE_LINES{{
    {
        .Field = renderer::BOUNDARY_DOMAIN_FIELD,
        .Value = static_cast<float64>(renderer::WorldBoundaryDomain::InfiniteLine),
    },
}};

struct ScreenEntity final
{
    content::ResourceId Key{};
    math::Vector3 Position{0, 0, 0};
    /// Rotation about Z in radians.
    float32 Angle = 0;
    /// Uniform scale, or a mirror along X when negative.
    float32 Scale = 1;
    renderer::WorldScreen Screen{};
};

class SlitWorld final : public data::WorldDataSource, public renderer::WorldScreenSource
{
public:
    SlitWorld() noexcept : Boundaries(*this, SCREEN_COMPONENTS) {}

    /// Add a screen in ascending key order. The key must sort after the last one.
    ScreenEntity& Add(std::string_view key) noexcept
    {
        Entities.Add({});
        ScreenEntity& entity = Entities[Entities.GetSize() - 1];
        (void)entity.Key.Set(key);
        entity.Screen.SourceId = ++mLastSourceId;
        return entity;
    }

    [[nodiscard]] ScreenEntity* FindOrNull(std::string_view key) noexcept
    {
        for (ScreenEntity& entity : Entities)
        {
            if (entity.Key.View() == key)
            {
                return &entity;
            }
        }
        return nullptr;
    }

    [[nodiscard]] identity::IdentityRecordStatus Select(const identity::WorldQuery& query,
                                                        identity::WorldQueryResult& outResult,
                                                        identity::IdentityRecordError& outError) noexcept override
    {
        if (Entities.GetSize() > query.Capacity)
        {
            (void)outError.Message.Set("Narrow the screen query");
            return identity::IdentityRecordStatus::Limit;
        }
        if (outResult.Members.TryResize(Entities.GetSize()) == false)
        {
            return identity::IdentityRecordStatus::OutOfMemory;
        }
        for (usize i = 0; i < Entities.GetSize(); ++i)
        {
            outResult.Members[i].Key = Entities[i].Key;
        }
        return identity::IdentityRecordStatus::Success;
    }

    [[nodiscard]] data::WorldDataStatus ReadParent(std::string_view entity,
                                                   content::ResourceId& outParent) noexcept override
    {
        outParent = {};
        return FindOrNull(entity) == nullptr ? data::WorldDataStatus::Unresolved : data::WorldDataStatus::Ready;
    }

    [[nodiscard]] data::WorldDataStatus ReadPose(std::string_view entity,
                                                 math::Affine3& outEntityToWorld) noexcept override
    {
        const ScreenEntity* itemOrNull = FindOrNull(entity);
        if (itemOrNull == nullptr)
        {
            return data::WorldDataStatus::Unresolved;
        }
        outEntityToWorld = GetPose(*itemOrNull);
        return data::WorldDataStatus::Ready;
    }

    [[nodiscard]] data::WorldDataStatus ReadProperty(const data::WorldPropertyPath& /*path*/,
                                                     staging::HostType /*type*/,
                                                     BorrowedView<staging::HostValue> /*outLanes*/) noexcept override
    {
        return data::WorldDataStatus::Unresolved;
    }

    [[nodiscard]] data::WorldDataStatus ReadScreen(std::string_view entity,
                                                   renderer::WorldScreen& outScreen) noexcept override
    {
        const ScreenEntity* itemOrNull = FindOrNull(entity);
        if (itemOrNull == nullptr)
        {
            return data::WorldDataStatus::Unresolved;
        }
        outScreen = itemOrNull->Screen;
        return data::WorldDataStatus::Ready;
    }

    /// Visibility of the presented World, from the evaluations that the extracted records came from.
    [[nodiscard]] bool TryMakeSurfaces(Array<renderer::AnalyticSurface>& outSurfaces) const noexcept
    {
        outSurfaces.Clear();
        for (const ScreenEntity& entity : Entities)
        {
            const renderer::EvaluatedWorldScreen* evaluationOrNull = Boundaries.GetEvaluationOrNull(entity.Key.View());
            renderer::AnalyticSurface surface;
            if (evaluationOrNull == nullptr)
            {
                return false;
            }
            for (usize i = 0; i < evaluationOrNull->GetSurfaceCount(); ++i)
            {
                if (renderer::TryMakeWorldScreenSurface(entity.Screen,
                                                        *evaluationOrNull,
                                                        GetPose(entity),
                                                        surface,
                                                        i) == false ||
                    outSurfaces.TryAdd(surface) == false)
                {
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] static math::Affine3 GetPose(const ScreenEntity& entity) noexcept
    {
        const float32 cosine = math::Cos(entity.Angle);
        const float32 sine = math::Sin(entity.Angle);
        const float32 height = math::Abs(entity.Scale);
        return {
            {{cosine * entity.Scale, sine * entity.Scale, 0}, {-sine * height, cosine * height, 0}, {0, 0, height}},
            entity.Position,
        };
    }

    /// Ascending by key.
    Array<ScreenEntity> Entities;
    renderer::WorldBoundaryProvider Boundaries;

private:
    uint64 mLastSourceId = 0;
};

/// Set the authored expression of one entity.
inline void
SetConstruction(ScreenEntity& inoutEntity, BorrowedView<const Node> nodes, usize root, bool isStrict) noexcept
{
    renderer::WorldScreen& screen = inoutEntity.Screen;
    screen.Kind = renderer::WorldScreenKind::Construction;
    screen.Nodes.Clear();
    screen.Nodes.AddRange(nodes);
    screen.Root = root;
    screen.IsStrictSlitScreen = isStrict;
    screen.MaxBytes = SCREEN_BYTES;
}

/// Plane minus an array of two strips: one entity, four boundaries.
inline void SetDoubleSlit(ScreenEntity& inoutEntity) noexcept
{
    SetConstruction(inoutEntity, CUT_SCREEN, CUT_NODES - 1, true);
}

/// The same opaque region as three entities with 1 + 2 + 1 boundaries: a half-plane on each side and a strip.
inline void AddSeparateScreens(SlitWorld& inoutWorld) noexcept
{
    constexpr usize LEFT = 0;
    constexpr usize MIDDLE = 1;
    constexpr usize RIGHT = 2;
    SetConstruction(inoutWorld.Add("left"), OPAQUE_SCREEN, LEFT, false);
    SetConstruction(inoutWorld.Add("middle"), OPAQUE_SCREEN, MIDDLE, false);
    SetConstruction(inoutWorld.Add("right"), OPAQUE_SCREEN, RIGHT, false);
}

/// Expand every screen into its boundaries, mapped to the three vectors of KnifeEdgeData.
[[nodiscard]] inline data::WorldDataDeclaration
MakeBoundaryDeclaration(SlitWorld& inoutWorld, const staging::WorldRecordLayout& layout) noexcept
{
    data::WorldDataDeclaration declaration;
    declaration.Query.Capacity = MAX_SCREENS;
    declaration.Layout = layout;
    declaration.Columns = BOUNDARY_COLUMNS;
    declaration.Mappings = BOUNDARY_MAPPINGS;
    declaration.Elements.ProviderOrNull = &inoutWorld.Boundaries;
    declaration.Elements.Operation = renderer::ENUMERATE_BOUNDARIES_OPERATION;
    declaration.Elements.InputDomain = renderer::EVALUATED_GEOMETRY_DOMAIN;
    declaration.Elements.ElementType = renderer::BOUNDARY_ELEMENT;
    declaration.Elements.MaxElements = MAX_SCREEN_BOUNDARIES;
    declaration.Elements.Filter.Predicates = INFINITE_LINES;
    return declaration;
}
} // namespace ludus::testing::screens
