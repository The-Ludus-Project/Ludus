#pragma once

// Edge visibility (scene_edge_visibility.slang, issue 3942): raw GPU records of the edge_visibility fixture against
// each case's authored answer and the CPU answer (EvaluateEdgeVisibilityCase) to the same encoded case.
// Classifications, first failure reasons and charged queries match exactly, by position from Slang and by name from
// LUSL, at every placement. Test-only; each suite cooks the configurations its backend runs.

#include "../src/internal/reference_data.h"
#include "../src/internal/scene_edge_hit.h"
#include "edge_visibility_cases.luslh"
#include "edge_visibility_scene.h"
#include "render_graph_record_run.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <new>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
// A scene revision with both 32-bit halves nonzero, so both generation words are checked.
inline constexpr uint64 EDGE_VISIBILITY_SCENE_REVISION = (uint64{3} << 32) | 5;
inline constexpr uint32 EDGE_VISIBILITY_REVISION_HIGH_SHIFT = 32;
inline constexpr uint32 EDGE_VISIBILITY_VECTOR_WORDS = 4;

// One case's records, as EdgeVisibilityCaseRecord and EdgeVisibilityNamedRecord lay them out.
struct EdgeVisibilityRecord final
{
    StaticArray<uint32, EDGE_VISIBILITY_VECTOR_WORDS> Result{};
    StaticArray<uint32, EDGE_VISIBILITY_VECTOR_WORDS> Queries{};
    StaticArray<uint32, EDGE_VISIBILITY_VECTOR_WORDS> Point{};
    StaticArray<uint32, EDGE_VISIBILITY_VECTOR_WORDS> Receiver{};
};
struct EdgeVisibilityNamedRecord final
{
    StaticArray<uint32, EDGE_VISIBILITY_VECTOR_WORDS> Result{};
};
static_assert(sizeof(EdgeVisibilityRecord) ==
              usize{EDGE_VISIBILITY_VECTOR_WORDS} * EDGE_VISIBILITY_VECTOR_WORDS * sizeof(uint32));
static_assert(sizeof(EdgeVisibilityNamedRecord) == usize{EDGE_VISIBILITY_VECTOR_WORDS} * sizeof(uint32));
struct EdgeVisibilityPlacementRecords final
{
    StaticArray<EdgeVisibilityRecord, EDGE_VISIBILITY_CASE_CAPACITY> Cases{};
    StaticArray<EdgeVisibilityNamedRecord, EDGE_VISIBILITY_CASE_CAPACITY> Named{};
};

using EdgeVisibilityRecordTable = StaticArray<EdgeVisibilityPlacementRecords, EDGE_VISIBILITY_PLACEMENTS>;

/// Run one cooked configuration of the edge_visibility fixture, once per placed scene in one graph, and compare every
/// record with the CPU and authored answers.
inline void CheckEdgeVisibilityParity(const RecordPackage& location)
{
    const EdgeVisibilityCases cases = MakeEdgeVisibilityCases();
    using SceneOwner = core::UniquePtr<EdgeVisibilityScene>;
    using JobOwner = core::UniquePtr<internal::ReferenceJob>;
    using CaseWords = StaticArray<EdgeVisibilityCaseWords, EDGE_VISIBILITY_CASES>;
    StaticArray<SceneOwner, EDGE_VISIBILITY_PLACEMENTS> sources;
    StaticArray<JobOwner, EDGE_VISIBILITY_PLACEMENTS> jobs;
    StaticArray<CaseWords, EDGE_VISIBILITY_PLACEMENTS> words{};
    for (usize placement = 0; placement < sources.GetSize(); ++placement)
    {
        const EdgeVisibilityPlacement& where = EDGE_VISIBILITY_PLACEMENT_TABLE[placement];
        EdgeVisibilityScene* allocationOrNull = new (std::nothrow) EdgeVisibilityScene{where};
        sources[placement] = SceneOwner{allocationOrNull};
        REQUIRE(sources[placement].Get() != nullptr);
        jobs[placement] = BuildEdgeVisibilityReferenceScene(*sources[placement]);
        for (usize index = 0; index < cases.GetSize(); ++index)
        {
            words[placement][index] = EncodeEdgeVisibilityCase(jobs[placement]->Scene, where, cases[index]);
            WriteEdgeVisibilityCase(words[placement][index], index, *sources[placement]);
        }
    }
    // Tens of KiB, so it stays off a browser's small stack.
    EdgeVisibilityRecordTable* recordsOrNull = new (std::nothrow) EdgeVisibilityRecordTable{};
    const core::UniquePtr<EdgeVisibilityRecordTable> recordOwner{recordsOrNull};
    REQUIRE(recordOwner.Get() != nullptr);
    EdgeVisibilityRecordTable& records = *recordOwner;
    {
        RecordRun run;
        run.Open(location);
        // The Slang pass comes first in the graph.
        const uint32 caseResource =
            run.FindRecordResource({ .WorkItemCount = EDGE_VISIBILITY_CASE_CAPACITY, .Ordinal = 0 });
        const uint32 namedResource =
            run.FindRecordResource({ .WorkItemCount = EDGE_VISIBILITY_CASE_CAPACITY, .Ordinal = 1 });
        for (usize placement = 0; placement < sources.GetSize(); ++placement)
        {
            CAPTURE(placement);
            const EdgeVisibilityScene& scene = *sources[placement];
            EdgeVisibilityPlacementRecords& placed = records[placement];
            run.Draw(
            {
                .Meshes = {scene.Meshes.GetData(), scene.Meshes.GetSize()},
                .Items = {scene.Items.GetData(), scene.Items.GetSize()},
                .Inputs = &scene.Inputs,
                .Revision = EDGE_VISIBILITY_SCENE_REVISION + placement,
            });
            run.Read<EdgeVisibilityRecord>(caseResource, {placed.Cases.GetData(), placed.Cases.GetSize()});
            run.Read<EdgeVisibilityNamedRecord>(namedResource, {placed.Named.GetData(), placed.Named.GetSize()});
        }
    }

    for (usize placement = 0; placement < sources.GetSize(); ++placement)
    {
        const uint64 revision = EDGE_VISIBILITY_SCENE_REVISION + placement;
        const internal::EdgeHitGeneration generation{
            {static_cast<uint32>(revision), static_cast<uint32>(revision >> EDGE_VISIBILITY_REVISION_HIGH_SHIFT)}};
        for (usize index = 0; index < cases.GetSize(); ++index)
        {
            const EdgeVisibilityCase& testCase = cases[index];
            CAPTURE(placement, testCase.Name);
            const EdgeVisibilityRecord& record = records[placement].Cases[index];
            CHECK(record.Queries[2] == index + 1);
            const math::Vector3 receiverWorld{std::bit_cast<float32>(record.Receiver[0]),
                                              std::bit_cast<float32>(record.Receiver[1]),
                                              std::bit_cast<float32>(record.Receiver[2])};
            const EdgeVisibilityResult expected =
                EvaluateEdgeVisibilityCase(jobs[placement]->Scene, generation, words[placement][index], receiverWorld);
            CHECK(record.Result[0] == static_cast<uint32>(expected.Construction));
            CHECK(record.Result[1] == expected.Answer.Query);
            CHECK(record.Result[2] == expected.Answer.Reason);
            CHECK(record.Result[3] == (expected.Answer.Query == EDGE_VISIBILITY_FAILURE ? 1U : 0U));
            CHECK(record.Queries[0] == expected.Answer.VisibilityQueries);
            CHECK(record.Queries[1] == 0);
            CHECK(record.Queries[3] == expected.Edge.FaceCount);
            // No query moves the diffraction point that a caller's phase reads.
            CHECK(record.Point[0] == std::bit_cast<uint32>(expected.Edge.PositionWorld.X));
            CHECK(record.Point[1] == std::bit_cast<uint32>(expected.Edge.PositionWorld.Y));
            CHECK(record.Point[2] == std::bit_cast<uint32>(expected.Edge.PositionWorld.Z));
            if (testCase.IsOriginOnly == false || EDGE_VISIBILITY_PLACEMENT_TABLE[placement].OffsetWorld.X == 0)
            {
                CHECK(record.Result[1] == testCase.Expected.Query);
                CHECK(record.Result[2] == testCase.Expected.Reason);
                CHECK(record.Queries[0] == testCase.Expected.VisibilityQueries);
            }
            if (testCase.Edit == EDGE_VISIBILITY_EDIT_NONE || testCase.Edit == EDGE_VISIBILITY_EDIT_CLEARED)
            {
                const EdgeVisibilityNamedRecord& named = records[placement].Named[index];
                CHECK(named.Result[0] == record.Result[1]);
                CHECK(named.Result[1] == record.Result[2]);
                CHECK(named.Result[2] == record.Queries[0]);
                CHECK(named.Result[3] == index + 1);
            }
        }
    }
}
} // namespace ludus::graphics::renderer::testing
