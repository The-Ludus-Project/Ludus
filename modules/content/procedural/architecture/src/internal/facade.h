#pragma once
#include <ludus/content/procedural/architecture/building_plan.h>

namespace ludus::content::procedural::internal
{
[[nodiscard]] GenerationStatus
TrySplitFacade(const BuildingInput& input, GenerationCacheStore& inoutCache, BuildingPlan& inoutPlan) noexcept;
}
