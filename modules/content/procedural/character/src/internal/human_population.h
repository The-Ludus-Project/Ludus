#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/addressed_random.hpp>

#include <ludus/content/procedural/character/human_population.h>

namespace ludus::content::procedural::human
{
using Styles = foundation::BorrowedView<const HumanStyle>;

/// Styles and people must be in canonical order. Locks are included in the final counts.
GenerationStatus TryAssignStyles(Styles styles,
                                 foundation::math::RandomKey key,
                                 uint32 limit,
                                 HumanPopulation& inoutCandidate,
                                 HumanPopulationReport& inoutReport) noexcept;

/// Encode recipes and resolved identities together, so replay can detect a changed catalog.
GenerationStatus TryEncodePopulation(const HumanPopulationPlan& plan, HumanPopulation& inoutCandidate) noexcept;
} // namespace ludus::content::procedural::human
