// Installed-SDK evidence for the landscape budgets: the installed Ludus::WorldBudget admits the resident reference
// workload and rejects a finer spacing with the reduction the Editor shows. See
// docs/architecture/world-budgets.md#over-budget-example.
#include <ludus/content/world_budget/world_budget.h>

bool ExerciseInstalledWorldBudget() noexcept
{
    namespace budget = ludus::content::world_budget;
    const budget::WorldBudget& row = budget::GetNativeDesktopWorldBudget(budget::WorldScale::Resident);
    budget::WorldWorkload workload = budget::GetReferenceWorldWorkload(budget::WorldScale::Resident);
    budget::WorldValues values{};
    budget::WorldBudgetReport report;
    if (budget::CheckWorldBudget(workload, row, values, report) != budget::WorldBudgetStatus::Success ||
        report.OverCount != 0)
    {
        return false;
    }
    constexpr ludus::foundation::float64 OVER_BUDGET_SPACING_METRES = 0.25;
    workload.SampleSpacingMetres = OVER_BUDGET_SPACING_METRES;
    budget::WorldBudgetReduction reduction;
    return budget::TryFindWorldBudgetReduction(workload, row, reduction) == budget::WorldBudgetStatus::Success &&
           reduction.Kind == budget::WorldReductionKind::CoarserSampleSpacing &&
           reduction.LimitingMetric == budget::WorldMetric::PeakGpuBytes;
}
