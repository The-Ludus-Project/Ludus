// Hair reroll of a Generated Human: a seeded draw over the styles and dyes that go together.
// Contract: docs/architecture/human-character-generation.md#reroll-hair-in-world.

#include "internal/world_human.h"

#include <ludus/foundation/math/addressed_random.hpp>

#include <QCryptographicHash>

#include <climits>

namespace ludus::editor
{
using namespace foundation;
namespace math = foundation::math;
using content::procedural::HUMAN_HAIR_REGION_COUNT;
using content::procedural::HumanHairRegion;
using content::procedural::HumanHairReport;
using content::procedural::MAX_HUMAN_HAIR_PARTS;

namespace
{
/// Persistent random domain of a World human's hair reroll. HWHR.
constexpr uint32 HAIR_REROLL_DOMAIN = 0x48574852;
/// Each region owns as many draw dimensions as a library can have styles; the dye's follow the last region's.
constexpr usize DYE_DIMENSION = HUMAN_HAIR_REGION_COUNT * MAX_HUMAN_HAIR_PARTS;
/// Most recipes one reroll checks. A library rarely needs more than a few, and the limit keeps the Editor responsive
/// with one whose styles exclude each other almost everywhere.
constexpr uint32 MAX_REROLL_CHECKS = 1024;

/// The addresses of one reroll of one person.
struct RerollDraw final
{
    math::RandomKey Key;
    uint64 Person = 0;
    uint32 Occurrence = 0;
};

uint64 GetPersonScope(const QString& person)
{
    const QByteArray digest = QCryptographicHash::hash(person.toUtf8(), QCryptographicHash::Sha256);
    uint64 scope = 0;
    for (usize i = 0; i < sizeof(scope); ++i)
    {
        scope = (scope << static_cast<uint32>(CHAR_BIT)) | static_cast<uint8>(digest[static_cast<qsizetype>(i)]);
    }
    return scope;
}

/// Shuffle by an unbiased draw per place. The input is sorted first, so a library's order does not matter.
[[nodiscard]] bool TryShuffle(const RerollDraw& draw, usize firstDimension, QStringList& inoutIds)
{
    inoutIds.sort();
    for (qsizetype remaining = inoutIds.size(); remaining > 1; --remaining)
    {
        math::RandomAddress address;
        uint32 index = 0;
        const usize dimension = firstDimension + static_cast<usize>(remaining) - 1;
        if (math::TryMakeRandomAddress({draw.Person, draw.Occurrence, dimension}, address) !=
                math::MathStatus::Success ||
            math::TrySampleBounded(draw.Key, address, static_cast<uint32>(remaining), index) !=
                math::MathStatus::Success)
        {
            return false;
        }
        inoutIds.swapItemsAt(static_cast<qsizetype>(index), remaining - 1);
    }
    return true;
}

/// Fills the drawn regions one after another and steps back from a style that leaves a later region without one.
class RerollSearch final
{
public:
    RerollSearch(const HumanHairLibrary& library, const HumanRecipe& current) : mLibrary(library), mCurrent(current) {}
    /// Styles of a region that is drawn, in the order to try them.
    void SetStyles(usize region, const QStringList& styles)
    {
        mStyles[region] = styles;
    }
    /// Complete a recipe whose drawn regions are bare, with one dye for all of them.
    [[nodiscard]] bool TryFill(const HumanRecipe& draft, const QString& dye, usize region, HumanRecipe& outRecipe)
    {
        if (region == HUMAN_HAIR_REGION_COUNT)
        {
            if (hasSameHair(draft) == true)
            {
                return false;
            }
            outRecipe = draft;
            return true;
        }
        if (mStyles[region].isEmpty() == true)
        {
            return TryFill(draft, dye, region + 1, outRecipe);
        }
        for (const QString& style : mStyles[region])
        {
            if (mChecks == MAX_REROLL_CHECKS)
            {
                return false;
            }
            ++mChecks;
            HumanRecipe next = mLibrary.WithStyle(draft, static_cast<HumanHairRegion>(region), style);
            next.Hair[region].Dye = dye;
            HumanHairReport report;
            if (mLibrary.Check(next, report) == true && TryFill(next, dye, region + 1, outRecipe) == true)
            {
                return true;
            }
        }
        return false;
    }

private:
    [[nodiscard]] bool hasSameHair(const HumanRecipe& recipe) const
    {
        for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
        {
            if (recipe.Hair[i].Style != mCurrent.Hair[i].Style || recipe.Hair[i].Dye != mCurrent.Hair[i].Dye)
            {
                return false;
            }
        }
        return true;
    }

    const HumanHairLibrary& mLibrary;
    const HumanRecipe& mCurrent;
    StaticArray<QStringList, HUMAN_HAIR_REGION_COUNT> mStyles;
    uint32 mChecks = 0;
};
} // namespace

HumanHairProposal RerollHumanHair(const HumanHairLibrary& library, const HumanRecipe& current, const QString& person)
{
    HumanHairProposal proposal;
    proposal.Recipe = current;
    HumanRecipe draft = current;
    draft.HairReroll = current.HairReroll == INT32_MAX ? 0 : current.HairReroll + 1;
    RerollDraw draw{ .Key = {}, .Person = GetPersonScope(person), .Occurrence = static_cast<uint32>(draft.HairReroll) };
    bool isDrawn = math::TryMakeRandomKey(0, HAIR_REROLL_DOMAIN, draw.Key) == math::MathStatus::Success;
    RerollSearch search(library, current);
    bool hasUnlocked = false;
    QString keptDye;
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        HumanHairPick& pick = draft.Hair[i];
        if (pick.Style.isEmpty() == true)
        {
            continue;
        }
        if (pick.IsLocked == true)
        {
            keptDye = keptDye.isEmpty() == true ? pick.Dye : keptDye;
            continue;
        }
        hasUnlocked = true;
        pick.Style.clear();
        QStringList styles = library.GetStyles(static_cast<HumanHairRegion>(i));
        isDrawn = isDrawn == true && TryShuffle(draw, i * MAX_HUMAN_HAIR_PARTS, styles) == true;
        search.SetStyles(i, styles);
    }
    if (hasUnlocked == false)
    {
        proposal.Problem = QStringLiteral("Every hair region is locked or set to None, so there is nothing to reroll. "
                                          "Unlock a region or choose a style first.");
        return proposal;
    }
    HumanHairReport report;
    if (library.Check(draft, report) == false)
    {
        // What stays is already a problem, which no draw can solve.
        proposal.Problem = QStringLiteral("%1 Fix this before you reroll.").arg(DescribeHumanHairReport(report));
        return proposal;
    }
    QStringList dyes;
    for (const content::procedural::HumanHairDye& dye : library.GetCatalogue().Dyes)
    {
        dyes.append(QString::fromUtf8(dye.Id.View().data(), static_cast<qsizetype>(dye.Id.View().size())));
    }
    isDrawn = isDrawn == true && TryShuffle(draw, DYE_DIMENSION, dyes) == true;
    if (keptDye.isEmpty() == false)
    {
        dyes.removeAll(keptDye);
        dyes.prepend(keptDye);
    }
    for (const QString& dye : dyes)
    {
        if (isDrawn == true && search.TryFill(draft, dye, 0, proposal.Recipe) == true)
        {
            return proposal;
        }
    }
    proposal.Problem = QStringLiteral("No other styles and dyes fit together with the locked regions and this "
                                      "hairline. Unlock a region, change the hairline or add styles to the hair "
                                      "library.");
    return proposal;
}
} // namespace ludus::editor
