#pragma once

// Expected records of the scene_query_v2 fixture, shared by the GPU graph test and the CPU kernel test. The values come
// from the independent float64 full-scan oracle (scene_query_oracle.h), never from another traversal. Test-only.

#include "scene_query_scene.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::renderer::testing
{
/// uint words of one record: five uint4 values.
inline constexpr foundation::usize SCENE_QUERY_CASE_RECORD_UINTS = 20;
/// Scene revision to submit, with both 32-bit halves nonzero, so the record's generation words are both checked.
inline constexpr foundation::uint64 SCENE_QUERY_CASE_REVISION = (foundation::uint64{3} << 32) | 5;

/// One case's record, as the fixture's SceneQueryCaseRecord lays it out.
struct CaseRecord final
{
    foundation::StaticArray<foundation::uint32, SCENE_QUERY_CASE_RECORD_UINTS> Words{};
    [[nodiscard]] foundation::uint32 Get(foundation::uint32 word, foundation::uint32 component) const
    {
        return Words[foundation::usize{word} * 4 + component];
    }
};
static_assert(sizeof(CaseRecord) == SCENE_QUERY_CASE_RECORD_UINTS * sizeof(foundation::uint32));

/// Check every record of the fixture's cases: status, failure reason, charged queries, hit identity, distance and
/// barycentrics, scene generation, sample index and slot.
/// @param records One record per case, in case order.
/// @param source Scene that the records were traced in, submitted as SCENE_QUERY_CASE_REVISION.
/// @param hasPackedTieOrder The traversal resolves v1 ties to the lowest packed triangle, as both compute ones do.
void CheckSceneQueryCases(const foundation::Array<CaseRecord>& records,
                          const SceneQueryScene& source,
                          bool hasPackedTieOrder);
} // namespace ludus::graphics::renderer::testing
