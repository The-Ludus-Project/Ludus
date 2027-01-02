#include "internal/world_human_repair.h"
#include "internal/world_human_cook.h"
#include "internal/world_human_shape.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QSharedPointer>

namespace ludus::editor
{
using namespace foundation;
using content::procedural::HumanHairRegion;
using content::procedural::HumanShapeControl;
using content::procedural::HumanShapeControls;
namespace math = foundation::math;

namespace
{
/// More would be a list to read rather than a way out.
constexpr qsizetype MAX_REPAIRS = 3;
/// Halvings of the way from a control's recipe value to the rejected one. The last one is finer than a repair's step.
constexpr int32 SEARCH_STEPS = 6;
/// Steps per unit of a repaired control, which its button shows in full.
constexpr float64 REPAIR_STEPS = 100;
constexpr int32 REPAIR_DIGITS = 2;

/// The checks of one search.
class RepairSearch final
{
public:
    RepairSearch(const QString& projectRoot, const HumanRecipe& recipe, const HumanWorker::IsWanted& isWanted)
        : mProjectRoot(projectRoot), mRecipe(recipe), mIsWanted(isWanted), mSession(MakeHumanCookSession())
    {
    }

    [[nodiscard]] HumanProposal Run()
    {
        mProposal.Recipe = mRecipe;
        HumanCookFailure failure;
        if (CheckHumanCook(*mSession, mProjectRoot, mRecipe, failure) == true)
        {
            return mProposal;
        }
        mProposal.Problem = failure.Problem;
        if (failure.Stage == HumanCookStage::Files)
        {
            return mProposal;
        }
        if (failure.Stage == HumanCookStage::Shape)
        {
            HumanProposal reported;
            AddReportedShapeRepair(mRecipe, failure.Shape, reported);
            for (const HumanRepair& repair : reported.Repairs)
            {
                offer(repair.Action, repair.Recipe);
            }
        }
        if (failure.Stage == HumanCookStage::Hair)
        {
            tryStyles(failure.Region);
        }
        QString ignoredError;
        if (HumanShapeLibrary::Load(mProjectRoot, mRecipe.Folder, mShape, ignoredError) == true)
        {
            tryControls(HumanShapePart::Face);
            tryControls(HumanShapePart::Body);
        }
        return mProposal;
    }

private:
    [[nodiscard]] bool canContinue() const
    {
        return mProposal.Repairs.size() < MAX_REPAIRS && mIsWanted() == true;
    }

    [[nodiscard]] bool doesCook(const HumanRecipe& recipe)
    {
        HumanCookFailure ignoredFailure;
        return CheckHumanCook(*mSession, mProjectRoot, recipe, ignoredFailure);
    }

    bool offer(const QString& action, const HumanRecipe& recipe)
    {
        if (canContinue() == false || doesCook(recipe) == false)
        {
            return false;
        }
        mProposal.Repairs.append({action, recipe});
        return true;
    }

    /// Offer the first other style of a region that fits, or the bare region.
    void tryStyles(HumanHairRegion region)
    {
        HumanHairLibrary library;
        QString ignoredError;
        if (HumanHairLibrary::Load(mProjectRoot, mRecipe.Folder, library, ignoredError) == false)
        {
            return;
        }
        const HumanHairPick& current = mRecipe.Hair[static_cast<usize>(region)];
        const QString name = GetHumanRegionName(region);
        QStringList styles = library.GetStyles(region);
        styles.removeAll(current.Style);
        styles.append(QString());
        for (const QString& style : styles)
        {
            HumanRecipe changed = library.WithStyle(mRecipe, region, style);
            changed.Hair[static_cast<usize>(region)].IsLocked = false;
            const QString action = style.isEmpty() == true
                                       ? QStringLiteral("Set %1 to None").arg(name)
                                       : QStringLiteral("Change %1 to %2").arg(name, GetHumanChoiceName(style));
            if (offer(current.IsLocked == true ? QStringLiteral("Unlock and %1").arg(DecapitalizeHumanText(action))
                                               : action,
                      changed) == true ||
                canContinue() == false)
            {
                return;
            }
        }
    }

    /// Move each changed control towards the value of its recipe until the human cooks.
    void tryControls(HumanShapePart part)
    {
        const bool isBody = part == HumanShapePart::Body;
        const HumanControlValues changes = isBody == true ? mRecipe.BuildChanges : mRecipe.FaceChanges;
        for (HumanControlValues::const_iterator change = changes.cbegin(); change != changes.cend(); ++change)
        {
            HumanRecipe returned = mRecipe;
            (isBody == true ? returned.BuildChanges : returned.FaceChanges).remove(change.key());
            if (canContinue() == false)
            {
                return;
            }
            if (doesCook(returned) == true)
            {
                offerNearest(part, change.key(), change.value(), returned);
            }
        }
    }

    /// Offer the value nearest to the rejected one that cooks, given that the recipe's own value does.
    void offerNearest(HumanShapePart part, const QString& control, float64 rejected, const HumanRecipe& returned)
    {
        HumanShapeControls controls;
        HumanProposal ignoredProblem;
        if (mShape.Resolve(returned, controls, ignoredProblem) == false)
        {
            return;
        }
        float64 accepted = 0;
        for (const HumanShapeControl& entry : part == HumanShapePart::Body ? controls.Body : controls.Face)
        {
            accepted = QLatin1StringView(entry.Id.View()) == control ? entry.Value : accepted;
        }
        HumanRecipe best = returned;
        float64 bestValue = accepted;
        float64 nearest = rejected;
        for (int32 i = 0; i < SEARCH_STEPS && mIsWanted() == true; ++i)
        {
            const float64 middle = math::Floor(((bestValue + nearest) / 2 * REPAIR_STEPS) + 0.5) / REPAIR_STEPS;
            const HumanRecipe candidate = WithHumanControl(mShape, mRecipe, part, control, middle);
            if (middle == bestValue || middle == nearest)
            {
                break;
            }
            if (doesCook(candidate) == true)
            {
                best = candidate;
                bestValue = middle;
            }
            else
            {
                nearest = middle;
            }
        }
        const QString action = QStringLiteral("Set %1 to %2")
                                   .arg(GetHumanChoiceName(control), QString::number(bestValue, 'g', REPAIR_DIGITS));
        const bool isUnlocking = part == HumanShapePart::Face && mRecipe.IsFaceLocked == true;
        best.IsFaceLocked = isUnlocking == false && mRecipe.IsFaceLocked;
        for (const HumanRepair& repair : mProposal.Repairs)
        {
            if (MakeHumanComponent(repair.Recipe) == MakeHumanComponent(best))
            {
                return;
            }
        }
        mProposal.Repairs.append(
            {isUnlocking == true ? QStringLiteral("Unlock the face and %1").arg(DecapitalizeHumanText(action)) : action,
             best});
    }

    const QString& mProjectRoot;
    const HumanRecipe& mRecipe;
    const HumanWorker::IsWanted& mIsWanted;
    QSharedPointer<HumanCookSession> mSession;
    HumanShapeLibrary mShape;
    HumanProposal mProposal;
};

QString DescribeControl(const HumanControlValues& changes, const QString& control)
{
    constexpr int32 SIGNIFICANT_DIGITS = 4;
    return changes.contains(control) == true ? QString::number(changes.value(control), 'g', SIGNIFICANT_DIGITS)
                                             : QStringLiteral("the recipe's value");
}

QString DescribeChoice(const QString& id)
{
    return id.isEmpty() == true ? QStringLiteral("None") : GetHumanChoiceName(id);
}

/// The lines of one DescribeHumanChanges.
class ChangeList final
{
public:
    void AddControls(const HumanControlValues& before, const HumanControlValues& after)
    {
        HumanControlValues controls = before;
        controls.insert(after);
        for (const QString& control : controls.keys())
        {
            add(GetHumanChoiceName(control), DescribeControl(before, control), DescribeControl(after, control));
        }
    }

    void AddChoice(const QString& name, const QString& before, const QString& after)
    {
        add(name, DescribeChoice(before), DescribeChoice(after));
    }

    void AddLock(const QString& name, bool wasLocked, bool isLocked)
    {
        const auto describe = [](bool isOn) { return isOn == true ? QStringLiteral("on") : QStringLiteral("off"); };
        add(QStringLiteral("%1 lock").arg(name), describe(wasLocked), describe(isLocked));
    }

    void AddRevision(const QString& name, int32 before, int32 after)
    {
        add(QStringLiteral("%1 revision").arg(name), QString::number(before), QString::number(after));
    }

    [[nodiscard]] QString GetText() const
    {
        return mLines.join(u'\n');
    }

private:
    void add(const QString& name, const QString& before, const QString& after)
    {
        if (before != after)
        {
            mLines.append(QStringLiteral("• %1: %2 to %3").arg(name, before, after));
        }
    }

    QStringList mLines;
};
} // namespace

QString DescribeHumanChanges(const HumanRecipe& before, const HumanRecipe& after)
{
    ChangeList changes;
    changes.AddControls(before.BuildChanges, after.BuildChanges);
    changes.AddControls(before.FaceChanges, after.FaceChanges);
    changes.AddLock(QStringLiteral("Face"), before.IsFaceLocked, after.IsFaceLocked);
    changes.AddChoice(QStringLiteral("Hairline"), before.Hairline, after.Hairline);
    for (usize i = 0; i < before.Hair.GetSize(); ++i)
    {
        const QString name = GetHumanRegionName(static_cast<HumanHairRegion>(i));
        const HumanHairPick& old = before.Hair[i];
        const HumanHairPick& repaired = after.Hair[i];
        changes.AddChoice(name, old.Style, repaired.Style);
        changes.AddChoice(QStringLiteral("%1 dye").arg(name), old.Dye, repaired.Dye);
        changes.AddLock(name, old.IsLocked, repaired.IsLocked);
        if (old.Style == repaired.Style)
        {
            changes.AddRevision(name, old.FitRevision, repaired.FitRevision);
        }
    }
    return changes.GetText();
}

HumanProposal
FindHumanRepairs(const QString& projectRoot, const HumanRecipe& recipe, const HumanWorker::IsWanted& isWanted)
{
    return RepairSearch(projectRoot, recipe, isWanted).Run();
}
} // namespace ludus::editor
