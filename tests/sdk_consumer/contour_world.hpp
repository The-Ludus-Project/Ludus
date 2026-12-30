#pragma once

#include "slit_world.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/runtime/world_data_publication/publisher.hpp>

namespace ludus::testing::screens
{
inline constexpr usize PROJECTIONS = renderer::WorldContourDeclarations::GetSize();
using Layouts = StaticArray<staging::WorldRecordLayout, PROJECTIONS>;
using Streams = StaticArray<data::WorldDataRecords, PROJECTIONS>;
using Snapshot = SharedPtr<const data::WorldDataSnapshot>;
using Progress = runtime::variables::Progress;
inline constexpr geometry::PlanarConsumer FINITE_CONSUMER{ .HasFiniteSides = true, .HasCornerTerms = true };
inline constexpr data::WorldDataPublisherDescription PAIR_DESCRIPTION
{
    .StreamCount = PROJECTIONS,
    .MaxTransfers = 1,
    .IsSceneInputRequired = {{true, false, false}},
};

/// Visibility and row provenance have the same lifetime as the immutable GPU snapshot.
struct ContourVisibility final : data::WorldSceneInputResource
{
    renderer::WorldContourScene Scene;
};

[[nodiscard]] inline const renderer::WorldContourScene& GetScene(const Snapshot& snapshot) noexcept
{
    return static_cast<const ContourVisibility&>(*snapshot->GetSceneInput(data::WorldSceneInput::Visibility).Resource)
        .Scene;
}

inline void SetAperture(ScreenEntity& inoutEntity, bool isPlate) noexcept
{
    const ApertureNodes nodes = MakeApertureNodes(isPlate);
    SetConstruction(inoutEntity, nodes, APERTURE_NODES - 1, false);
    inoutEntity.Screen.Kind = renderer::WorldScreenKind::Contours;
}

struct ContourWorld final
{
    SlitWorld World;
    renderer::WorldBoundaryProvider Provider{World, SCREEN_COMPONENTS, renderer::WorldBoundaryDomain::FiniteSegment};
    renderer::WorldContourDeclarations Declarations = Provider.MakeContourDeclarations();
    data::WorldDataSession Session;
    data::WorldDataPublisher Publisher;
    uint64 Frame = 0;

    explicit ContourWorld(const Layouts& layouts) noexcept
    {
        SetAperture(World.Add("screen"), false);
        for (usize stream = 0; stream < PROJECTIONS; ++stream)
        {
            Declarations[stream].Query.Capacity = MAX_SCREENS;
            Declarations[stream].Layout = layouts[stream];
            Declarations[stream].Elements.MaxElements = MAX_SCREENS * content::scene_format::MAX_PLANAR_SEGMENTS;
        }
    }

    [[nodiscard]] data::WorldDataStatus Activate() noexcept
    {
        data::WorldDataError error;
        return Session.Activate(Declarations, World, nullptr, error);
    }

    [[nodiscard]] bool Commit(data::WorldChangeKind kind = data::WorldChangeKind::Component) noexcept
    {
        const data::WorldChange change{ .Entity = "screen", .Kind = kind, .Component = SCREEN_COMPONENT };
        return Session.Commit({&change, 1}) == Progress::Ready;
    }

    [[nodiscard]] Progress Submit(data::WorldElementCoverage coverage = data::WorldElementCoverage::Complete) noexcept
    {
        SharedPtr<ContourVisibility> resource;
        if (TryMakeShared(GetSystemAllocationDomain(), resource) != OwnershipStatus::Ok ||
            Provider.PrepareContours(Session, FINITE_CONSUMER, coverage, resource->Scene) !=
                data::WorldDataStatus::Ready)
        {
            return Progress::Blocked;
        }
        const uint64 revision = resource->Scene.Revision;
        const Streams records{{Session.GetRecords(0), Session.GetRecords(1)}};
        StaticArray<data::WorldSceneInputVersion, data::WORLD_SCENE_INPUT_COUNT> inputs{};
        inputs[0] = { .Version = revision, .FirstRevision = revision, .LastRevision = revision, .Resource = resource };
        return Publisher.Submit({ .Revision = revision, .Records = records, .SceneInputs = inputs });
    }
};
} // namespace ludus::testing::screens
