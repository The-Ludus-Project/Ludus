#include "internal/human_population.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/status.hpp>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::StaticArray;
using namespace foundation::math;

struct Options final
{
    usize Person = 0;
    StaticArray<usize, MAX_HUMAN_STYLES> Order{};
    usize Count = 0;
};

bool DoesFit(const HumanStyle& style, const HumanResident& person) noexcept
{
    return person.Stature >= style.MinimumStature &&
           (style.MaximumStature == 0 || person.Stature <= style.MaximumStature);
}

// Weighted sampling without replacement. Each rank has its own dimension, so backtracking
// never consumes another draw or changes any other person's preferences.
bool TryRank(Styles styles, RandomKey key, uint64 person, Options& inoutOptions) noexcept
{
    uint32 weight = 0;
    for (usize i = 0; i < inoutOptions.Count; ++i)
    {
        weight += styles[inoutOptions.Order[i]].Weight;
    }
    for (usize i = 0; i + 1 < inoutOptions.Count; ++i)
    {
        RandomAddress address;
        uint32 draw = 0;
        if (TryMakeRandomAddress({person, 0, i}, address) != MathStatus::Success ||
            TrySampleBounded(key, address, weight, draw) != MathStatus::Success)
        {
            return false;
        }
        for (usize j = i; j < inoutOptions.Count; ++j)
        {
            const usize selected = inoutOptions.Order[j];
            const uint32 share = styles[selected].Weight;
            if (draw < share)
            {
                inoutOptions.Order[j] = inoutOptions.Order[i];
                inoutOptions.Order[i] = selected;
                weight -= share;
                break;
            }
            draw -= share;
        }
    }
    return true;
}

using StyleTotals = StaticArray<usize, MAX_HUMAN_STYLES>;

struct Shortfall final
{
    uint32 Style;
    usize Required;
    usize Available;
};

struct Assignment final
{
    Styles Groups;
    uint32 Limit;
    HumanPopulation& Candidate;
    HumanPopulationReport& Report;
    StaticArray<Options, MAX_HUMAN_PEOPLE> Rows{};
    usize RowCount = 0;
    // Suffix eligibility excludes reserved people and is independent of search history.
    StaticArray<StyleTotals, MAX_HUMAN_PEOPLE + 1> Eligible{};

    GenerationStatus Reject(Shortfall conflict) noexcept
    {
        Report.Style = conflict.Style;
        Report.Required = conflict.Required;
        Report.Available = conflict.Available;
        return GenerationStatus::ConstraintFailed;
    }

    GenerationStatus Prepare(RandomKey key) noexcept
    {
        for (usize i = 0; i < Groups.GetSize(); ++i)
        {
            Candidate.Counts[i].Style = Groups[i].Id;
        }
        for (usize i = 0; i < Candidate.People.GetSize(); ++i)
        {
            HumanResident& person = Candidate.People[i];
            Report.Person = person.Recipe.Id;
            const uint32 lock = person.Recipe.LockedStyle;
            Options& row = Rows[RowCount];
            row.Person = i;
            for (usize j = 0; j < Groups.GetSize(); ++j)
            {
                if (lock != 0 && lock != Groups[j].Id)
                {
                    continue;
                }
                if (DoesFit(Groups[j], person) == false)
                {
                    if (lock != 0)
                    {
                        return Reject({ .Style = lock, .Required = 1, .Available = 0 });
                    }
                    continue;
                }
                if (lock != 0)
                {
                    person.Style = lock;
                    ++Candidate.Counts[j].Count;
                }
                else
                {
                    row.Order[row.Count++] = j;
                }
            }
            if (lock != 0)
            {
                if (person.Style == 0)
                {
                    Report.Style = lock;
                    return GenerationStatus::InvalidInput;
                }
                continue;
            }
            if (row.Count == 0)
            {
                return Reject({ .Style = 0, .Required = 1, .Available = 0 });
            }
            if (TryRank(Groups, key, person.Recipe.Id, row) == false)
            {
                return GenerationStatus::SearchExhausted;
            }
            ++RowCount;
        }
        Report.Person = 0;
        for (usize i = RowCount; i > 0; --i)
        {
            Eligible[i - 1] = Eligible[i];
            const Options& row = Rows[i - 1];
            for (usize j = 0; j < row.Count; ++j)
            {
                ++Eligible[i - 1][row.Order[j]];
            }
        }
        return GenerationStatus::Success;
    }

    GenerationStatus Search(usize depth) noexcept
    {
        Report.Person = 0;
        usize needed = 0;
        usize flexible = 0;
        for (usize i = 0; i < Groups.GetSize(); ++i)
        {
            const HumanStyle& style = Groups[i];
            const usize count = Candidate.Counts[i].Count;
            const usize available = Eligible[depth][i];
            if (style.HasQuota == false)
            {
                flexible += available;
            }
            else if (count > style.Quota)
            {
                return Reject({ .Style = style.Id, .Required = count, .Available = style.Quota });
            }
            else if (count + available < style.Quota)
            {
                return Reject({ .Style = style.Id, .Required = style.Quota, .Available = count + available });
            }
            else
            {
                needed += style.Quota - count;
            }
        }
        const usize remaining = RowCount - depth;
        if (needed > remaining)
        {
            return Reject({ .Style = 0, .Required = needed, .Available = remaining });
        }
        if (needed + flexible < remaining)
        {
            return Reject({ .Style = 0, .Required = remaining, .Available = needed + flexible });
        }
        if (remaining == 0)
        {
            return GenerationStatus::Success;
        }
        const Options& row = Rows[depth];
        HumanResident& person = Candidate.People[row.Person];
        const uint32 previousAttempts = Report.Attempts;
        for (usize i = 0; i < row.Count; ++i)
        {
            const usize index = row.Order[i];
            const HumanStyle& style = Groups[index];
            usize& count = Candidate.Counts[index].Count;
            if (style.HasQuota == true && count == style.Quota)
            {
                continue;
            }
            if (Report.Attempts == Limit)
            {
                Report.Person = person.Recipe.Id;
                Report.Style = style.Id;
                Report.Required = style.HasQuota == true ? style.Quota - count : 1;
                Report.Available = Eligible[depth][index];
                return GenerationStatus::SearchExhausted;
            }
            ++Report.Attempts;
            ++count;
            person.Style = style.Id;
            const GenerationStatus status = Search(depth + 1);
            if (status != GenerationStatus::ConstraintFailed)
            {
                return status;
            }
            --count;
        }
        // Keep the last failed branch's witness when every alternative failed.
        if (Report.Attempts != previousAttempts)
        {
            return GenerationStatus::ConstraintFailed;
        }
        Report.Person = person.Recipe.Id;
        return Reject({ .Style = 0, .Required = 1, .Available = 0 });
    }
};
} // namespace

GenerationStatus TryAssignStyles(Styles styles,
                                 RandomKey key,
                                 uint32 limit,
                                 HumanPopulation& inoutCandidate,
                                 HumanPopulationReport& inoutReport) noexcept
{
    Assignment search{styles, limit, inoutCandidate, inoutReport};
    GenerationStatus status = search.Prepare(key);
    if (status == GenerationStatus::Success)
    {
        status = search.Search(0);
    }
    if (status == GenerationStatus::Success)
    {
        inoutReport.Person = 0;
        inoutReport.Style = 0;
        inoutReport.Required = 0;
        inoutReport.Available = 0;
    }
    return status;
}
} // namespace ludus::content::procedural::human
