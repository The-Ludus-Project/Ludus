#pragma once

#include "internal/world_human.h"
#include "internal/world_human_worker.h"

#include <QString>

namespace ludus::editor
{
/// Explain why a human does not cook and find changes that make it cook. Every repair was cooked before it is offered.
/// It tries another style for hair that does not fit, and then each changed body and face control on its way back to
/// its recipe. A repair of a locked part says that it unlocks it. This cooks the human many times, so call it away from
/// the GUI thread.
/// @param isWanted Asked between two cooks; the search ends early once it returns false.
/// @return An empty Problem when the human cooks.
[[nodiscard]] HumanProposal
FindHumanRepairs(const QString& projectRoot, const HumanRecipe& recipe, const HumanWorker::IsWanted& isWanted);
/// List what a repair replaces, a line per choice with its old and new value.
[[nodiscard]] QString DescribeHumanChanges(const HumanRecipe& before, const HumanRecipe& after);
} // namespace ludus::editor
