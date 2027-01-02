#include "internal/world_human_shape.h"
#include "internal/biome_files.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/content/procedural/core/generation_executor.h>

namespace ludus::editor
{
using namespace foundation;
using namespace content::procedural;
namespace math = foundation::math;

namespace
{
/// Component keys hold this many characters, and none of them is a slash (world_document.cpp).
constexpr qsizetype MAX_STORED_CONTROL_CHARACTERS = 64;
/// Steps per unit of a repaired value. A repair is rounded to what its button says, always to the side that passes.
constexpr float64 REPAIR_STEPS = 1000;

QString FormatValue(float64 value)
{
    constexpr int32 SIGNIFICANT_DIGITS = 4;
    return QString::number(value, 'g', SIGNIFICANT_DIGITS);
}

QString GetControlName(const content::ResourceId& control)
{
    return GetHumanChoiceName(ToQString(control.View()));
}

/// The nearest step at or below a value. A value that is a step but for its arithmetic stays that step.
float64 RoundDown(float64 value)
{
    constexpr float64 ROUNDING = 1e-6;
    return math::Floor((value * REPAIR_STEPS) + ROUNDING) / REPAIR_STEPS;
}

float64 RoundTowardZero(float64 value)
{
    const float64 steps = RoundDown(math::Abs(value));
    return value < 0 ? -steps : steps;
}

QString DescribeBodyReport(const HumanBodyReport& report)
{
    const QString control = GetControlName(report.FirstControl);
    const QString measurement = GetControlName(report.Measurement).toLower();
    switch (report.Issue)
    {
        case HumanBodyIssue::InvalidDocument:
            return QStringLiteral("The family, body or body recipe is malformed. Restore the folder's files.");
        case HumanBodyIssue::StaleTargets:
            return QStringLiteral("The body files come from different revisions. Restore the folder's files from one "
                                  "revision.");
        case HumanBodyIssue::UnknownControl:
            return QStringLiteral("The body recipe sets “%1”, which this body does not have. Remove it or choose "
                                  "another body.")
                .arg(control);
        case HumanBodyIssue::ControlOutOfRange:
            return QStringLiteral("%1 is %2, and this body supports %3 to %4.")
                .arg(control,
                     FormatValue(report.Value),
                     FormatValue(report.SupportedMinimum),
                     FormatValue(report.SupportedMaximum));
        case HumanBodyIssue::UnknownMeasurement:
            return QStringLiteral("The body recipe asks for the measurement “%1”, which no control of this body sets. "
                                  "Remove it or choose another body.")
                .arg(measurement);
        case HumanBodyIssue::DuplicateRequest:
            return QStringLiteral("The body recipe sets %1 and also measures %2, which decides it. Remove one of them.")
                .arg(control, measurement);
        case HumanBodyIssue::UnreachableMeasurement:
            return QStringLiteral("The body recipe asks for a %1 of %2 m. With its other controls this body reaches %3 "
                                  "to %4 m.")
                .arg(measurement,
                     FormatValue(report.Value),
                     FormatValue(report.SupportedMinimum),
                     FormatValue(report.SupportedMaximum));
        case HumanBodyIssue::IncompatibleControls:
            return QStringLiteral("%1 and %2 add up to %3, and this body supports at most %4 together.")
                .arg(control,
                     GetControlName(report.SecondControl).toLower(),
                     FormatValue(report.Value),
                     FormatValue(report.Limit));
        case HumanBodyIssue::None:
            return QStringLiteral("The body could not be cooked. Free memory, then try again.");
        default:
            break;
    }
    return report.HasRepair == true
               ? QStringLiteral("The body does not keep its shape. Set %1 to %2, or choose another body.")
                     .arg(GetControlName(report.RepairControl), FormatValue(RoundTowardZero(report.RepairValue)))
               : QStringLiteral("The body does not keep its shape. Choose another body.");
}

const HumanShapeControl* FindOrNull(const HumanShapeControlList& controls, const QString& id)
{
    for (const HumanShapeControl& control : controls)
    {
        if (ToQString(control.Id.View()) == id)
        {
            return &control;
        }
    }
    return nullptr;
}

const HumanShapeControlList& GetControls(const HumanShapeControls& controls, HumanShapePart part)
{
    return part == HumanShapePart::Body ? controls.Body : controls.Face;
}

HumanControlValues& GetChanges(HumanRecipe& inoutRecipe, HumanShapePart part)
{
    return part == HumanShapePart::Body ? inoutRecipe.BuildChanges : inoutRecipe.FaceChanges;
}

/// What a rejected shape offers to change, from either recipe's report.
struct ShapeRepair final
{
    HumanShapePart Part = HumanShapePart::Face;
    /// Control whose Value repairs the shape; empty when the report knows none.
    QString Control;
    float64 Value = 0;
    /// Control that the folder does not have; empty for every other problem.
    QString Unknown;
};

ShapeRepair ReadRepair(const HumanFaceReport& report)
{
    ShapeRepair repair;
    if (report.Issue != HumanFaceIssue::RejectedBody)
    {
        repair.Control = report.HasRepair == true ? ToQString(report.RepairControl.View()) : QString();
        repair.Value = report.Issue == HumanFaceIssue::ControlOutOfRange ? report.RepairValue
                                                                         : RoundTowardZero(report.RepairValue);
        repair.Unknown =
            report.Issue == HumanFaceIssue::UnknownControl ? ToQString(report.FirstControl.View()) : QString();
        return repair;
    }
    const HumanBodyReport& body = report.Body;
    repair.Part = HumanShapePart::Body;
    repair.Control = body.HasRepair == true ? ToQString(body.RepairControl.View()) : QString();
    repair.Unknown = body.Issue == HumanBodyIssue::UnknownControl ? ToQString(body.FirstControl.View()) : QString();
    switch (body.Issue)
    {
        case HumanBodyIssue::ControlOutOfRange:
        case HumanBodyIssue::UnreachableMeasurement:
            // An end of the declared range.
            repair.Value = body.RepairValue;
            break;
        case HumanBodyIssue::IncompatibleControls:
            // A sum passes below its limit.
            repair.Value = RoundDown(body.RepairValue);
            break;
        default:
            repair.Value = RoundTowardZero(body.RepairValue);
            break;
    }
    return repair;
}

/// The stored recipe with a control set, whatever the recipe file says.
HumanRecipe WithChange(const HumanRecipe& recipe, HumanShapePart part, const QString& control, float64 value)
{
    HumanRecipe changed = recipe;
    GetChanges(changed, part).insert(control, value);
    return changed;
}
} // namespace

QString DecapitalizeHumanText(const QString& text)
{
    return text.left(1).toLower() + text.mid(1);
}

void AddReportedShapeRepair(const HumanRecipe& recipe, const HumanFaceReport& report, HumanProposal& inoutProposal)
{
    const ShapeRepair repair = ReadRepair(report);
    const bool isUnlocking = repair.Part == HumanShapePart::Face && recipe.IsFaceLocked == true;
    const QString& control = repair.Unknown.isEmpty() == true ? repair.Control : repair.Unknown;
    if (control.isEmpty() == true)
    {
        return;
    }
    HumanRecipe repaired = WithChange(recipe, repair.Part, control, repair.Value);
    QString action = QStringLiteral("Set %1 to %2").arg(GetHumanChoiceName(control), FormatValue(repair.Value));
    if (repair.Unknown.isEmpty() == false)
    {
        repaired = recipe;
        if (GetChanges(repaired, repair.Part).remove(control) == 0)
        {
            // The recipe file names it, which only an edit of that file repairs.
            return;
        }
        action = QStringLiteral("Forget the change to %1").arg(GetHumanChoiceName(control));
    }
    if (isUnlocking == true)
    {
        repaired.IsFaceLocked = false;
        action = QStringLiteral("Unlock the face and %1").arg(DecapitalizeHumanText(action));
    }
    inoutProposal.Repairs.append({action, repaired});
}

QString DescribeHumanFaceReport(const HumanFaceReport& report)
{
    const QString control = GetControlName(report.FirstControl);
    switch (report.Issue)
    {
        case HumanFaceIssue::InvalidDocument:
            return QStringLiteral("The family, face or face recipe is malformed. Restore the folder's files.");
        case HumanFaceIssue::StaleTargets:
            return QStringLiteral("The face files come from different revisions. Restore the folder's files from one "
                                  "revision.");
        case HumanFaceIssue::UnknownControl:
            return QStringLiteral("The face recipe sets “%1”, which this face does not have. Remove it or choose "
                                  "another face.")
                .arg(control);
        case HumanFaceIssue::ControlOutOfRange:
            return QStringLiteral("%1 is %2, and this face supports %3 to %4.")
                .arg(control,
                     FormatValue(report.Value),
                     FormatValue(report.SupportedMinimum),
                     FormatValue(report.SupportedMaximum));
        case HumanFaceIssue::RejectedBody:
            return DescribeBodyReport(report.Body);
        case HumanFaceIssue::None:
            return QStringLiteral("The face could not be cooked. Free memory, then try again.");
        default:
            break;
    }
    return report.HasRepair == true
               ? QStringLiteral("The face does not keep its shape. Set %1 to %2, or choose another face.")
                     .arg(GetControlName(report.RepairControl), FormatValue(RoundTowardZero(report.RepairValue)))
               : QStringLiteral("The face does not keep its shape. Choose another face or body.");
}

QString DescribeHumanAppearanceReport(const HumanAppearanceReport& report)
{
    const QString file = ToQString(report.File.View());
    const QString choice = ToQString(report.Choice.View());
    const QString slot = ToQString(GetHumanSlotName(report.Slot));
    switch (report.Issue)
    {
        case HumanAppearanceIssue::InvalidFace:
            return DescribeHumanFaceReport(report.Face);
        case HumanAppearanceIssue::InvalidDocument:
            return QStringLiteral("The surface or appearance recipe is malformed. Restore the folder's files.");
        case HumanAppearanceIssue::StaleSurface:
            return QStringLiteral("The surface was made for another face. Restore the folder's files from one "
                                  "revision.");
        case HumanAppearanceIssue::UnknownChoice:
            return QStringLiteral("The surface has no “%1” for %2. Edit the appearance recipe or choose another "
                                  "appearance.")
                .arg(choice, slot);
        case HumanAppearanceIssue::StrengthOutOfRange:
            return QStringLiteral("The appearance recipe sets “%1” to %2. Use %3, or choose another appearance.")
                .arg(choice)
                .arg(report.Value)
                .arg(report.RepairValue);
        case HumanAppearanceIssue::MissingMap:
            return QStringLiteral("%1 needs %2, which is missing. Restore the file or choose another appearance.")
                .arg(slot, file);
        case HumanAppearanceIssue::ChangedMap:
            return QStringLiteral("%1 changed after the surface recorded it. Restore the file or choose another "
                                  "appearance.")
                .arg(file);
        case HumanAppearanceIssue::WrongUvRevision:
        case HumanAppearanceIssue::WrongEncoding:
        case HumanAppearanceIssue::InvalidMap:
            return QStringLiteral("%1 does not match the surface's description of it. Restore the file or choose "
                                  "another appearance.")
                .arg(file);
        case HumanAppearanceIssue::None:
            return QStringLiteral("The skin and eyes could not be cooked. Free memory, then try again.");
        default:
            break;
    }
    return QStringLiteral(
        "The skin folds or stretches too far on this face. Change its shape, or choose another face.");
}

bool HumanShapeLibrary::Load(const QString& projectRoot,
                             const QString& folder,
                             HumanShapeLibrary& outLibrary,
                             QString& outError)
{
    constexpr QByteArrayView NEUTRAL_FACE_RECIPE{R"({"schema":1,"controls":{}})"};
    constexpr QByteArrayView NEUTRAL_BODY_RECIPE{R"({"schema":1,"controls":{},"measurements":{}})"};
    HumanShapeLibrary library;
    library.mProjectRoot = projectRoot;
    if (ReadHumanFamilyFiles(projectRoot, folder, HasHumanBodyFiles(projectRoot, folder), library.mFiles, outError) ==
        false)
    {
        return false;
    }
    library.mFiles.FaceRecipe = NEUTRAL_FACE_RECIPE.toByteArray();
    library.mFiles.BodyRecipe = library.HasBody() == true ? NEUTRAL_BODY_RECIPE.toByteArray() : QByteArray();
    HumanFaceReport report;
    if (TryReadHumanShapeControls(library.mFiles.Borrow(), library.mNeutral, report) != GenerationStatus::Success)
    {
        outError = DescribeHumanFaceReport(report);
        return false;
    }
    for (const Array<HumanShapeControl>* controls : {&library.mNeutral.Body, &library.mNeutral.Face})
    {
        for (const HumanShapeControl& control : *controls)
        {
            const QString id = ToQString(control.Id.View());
            if (id.size() > MAX_STORED_CONTROL_CHARACTERS || id.contains(u'/') == true)
            {
                outError = QStringLiteral("World cannot store changes to the control “%1”. Give it a name of at most "
                                          "%2 characters without a slash.")
                               .arg(id)
                               .arg(MAX_STORED_CONTROL_CHARACTERS);
                return false;
            }
        }
    }
    outLibrary = Move(library);
    outError.clear();
    return true;
}

bool HumanShapeLibrary::Resolve(const HumanRecipe& recipe,
                                HumanShapeControls& outControls,
                                HumanProposal& outProblem) const
{
    HumanProposal problem;
    problem.Recipe = recipe;
    HumanShapeFiles files = mFiles;
    HumanFaceReport report;
    const bool isRead = ReadHumanFaceRecipe(mProjectRoot, recipe, files, problem.Problem) == true &&
                        ReadHumanBodyRecipe(mProjectRoot, recipe, files, problem.Problem) == true;
    const bool isResolved =
        isRead == true && TryReadHumanShapeControls(files.Borrow(), outControls, report) == GenerationStatus::Success;
    outProblem = isRead == true && isResolved == false ? Explain(recipe, report) : problem;
    return isResolved;
}

bool HumanShapeLibrary::ResolvePart(const HumanRecipe& recipe,
                                    HumanShapePart part,
                                    HumanShapeControlList& outControls,
                                    HumanFaceReport& outReport) const
{
    const bool isBody = part == HumanShapePart::Body;
    HumanShapeFiles files = mFiles;
    QString error;
    bool isRead = true;
    if (isBody == true)
    {
        isRead = ReadHumanBodyRecipe(mProjectRoot, recipe, files, error);
    }
    else if (recipe.Face.isEmpty() == true)
    {
        MergeHumanFaceChanges(recipe.FaceChanges, files);
    }
    else
    {
        isRead = ReadHumanFaceRecipe(mProjectRoot, recipe, files, error);
    }
    if (isRead == false)
    {
        outReport = {};
        outReport.Issue = isBody == true ? HumanFaceIssue::RejectedBody : HumanFaceIssue::InvalidDocument;
        outReport.Body.Issue = isBody == true ? HumanBodyIssue::InvalidDocument : HumanBodyIssue::None;
        return false;
    }
    HumanShapeControls controls;
    if (TryReadHumanShapeControls(files.Borrow(), controls, outReport) != GenerationStatus::Success)
    {
        return false;
    }
    outControls = isBody == true ? Move(controls.Body) : Move(controls.Face);
    return true;
}

HumanShapeControlList HumanShapeLibrary::ListControls(const HumanRecipe& recipe, HumanShapePart part) const
{
    HumanShapeControlList controls = GetControls(mNeutral, part);
    HumanFaceReport ignoredReport;
    if (ResolvePart(recipe, part, controls, ignoredReport) == true)
    {
        return controls;
    }
    HumanRecipe authored = recipe;
    GetChanges(authored, part).clear();
    HumanControlValues written;
    if (ResolvePart(authored, part, controls, ignoredReport) == false)
    {
        HumanShapeFiles files;
        QString ignoredError;
        files.Body = mFiles.Body;
        const bool isRead = part == HumanShapePart::Body
                                ? ReadHumanBodyRecipe(mProjectRoot, authored, files, ignoredError)
                                : ReadHumanFaceRecipe(mProjectRoot, authored, files, ignoredError);
        if (isRead == true)
        {
            written = ReadHumanRecipeControls(part == HumanShapePart::Body ? files.BodyRecipe : files.FaceRecipe);
        }
    }
    written.insert(part == HumanShapePart::Body ? recipe.BuildChanges : recipe.FaceChanges);
    for (HumanShapeControl& control : controls)
    {
        const HumanControlValues::const_iterator value = written.constFind(ToQString(control.Id.View()));
        if (value != written.cend())
        {
            control.Value = value.value();
            control.Measurement = {};
        }
    }
    return controls;
}

HumanProposal HumanShapeLibrary::Explain(const HumanRecipe& recipe, const HumanFaceReport& report) const
{
    HumanProposal problem;
    problem.Recipe = recipe;
    problem.Problem = DescribeHumanFaceReport(report);
    AddReportedShapeRepair(recipe, report, problem);
    if (report.Body.Issue == HumanBodyIssue::IncompatibleControls)
    {
        // The report repairs one of the two controls; the other is as good a choice.
        const bool isFirst = report.Body.RepairControl.View() == report.Body.FirstControl.View();
        const QString other =
            ToQString(isFirst == true ? report.Body.SecondControl.View() : report.Body.FirstControl.View());
        const HumanShapeControl* boundsOrNull = FindOrNull(mNeutral.Body, other);
        // RepairValue is the limit less the other control, and Value is the sum of both.
        const float64 repairedControlValue = report.Body.Value - report.Body.Limit + report.Body.RepairValue;
        const float64 value = RoundDown(report.Body.Limit - repairedControlValue);
        if (boundsOrNull != nullptr && report.Body.HasRepair == true && value >= boundsOrNull->Minimum &&
            value <= boundsOrNull->Maximum)
        {
            problem.Repairs.append({QStringLiteral("Set %1 to %2").arg(GetHumanChoiceName(other), FormatValue(value)),
                                    WithChange(recipe, HumanShapePart::Body, other, value)});
        }
    }
    return problem;
}

HumanRecipe WithHumanControl(const HumanShapeLibrary& library,
                             const HumanRecipe& recipe,
                             HumanShapePart part,
                             const QString& control,
                             float64 value)
{
    HumanRecipe unchanged = recipe;
    GetChanges(unchanged, part).remove(control);
    HumanRecipe authored = unchanged;
    GetChanges(authored, part).clear();
    HumanShapeControlList controls;
    HumanFaceReport ignoredReport;
    if (library.ResolvePart(authored, part, controls, ignoredReport) == true)
    {
        const HumanShapeControl* authoredOrNull = FindOrNull(controls, control);
        if (authoredOrNull != nullptr && authoredOrNull->Value == value)
        {
            return unchanged;
        }
    }
    return WithChange(recipe, part, control, value);
}

namespace
{
/// One control and the value a person asks for.
struct ControlEdit final
{
    HumanShapePart Part = HumanShapePart::Face;
    QString Control;
    float64 Value = 0;
    /// The value shown before.
    float64 Previous = 0;
};

/// Whether a problem comes from the edit rather than from what was stored before it.
/// @param recipe The recipe the report is about, which has the edit.
bool IsCausedByEdit(const HumanShapeLibrary& library,
                    const HumanRecipe& current,
                    const HumanRecipe& recipe,
                    const ControlEdit& edit,
                    const HumanFaceReport& report)
{
    if (report.Issue != HumanFaceIssue::RejectedBody)
    {
        return report.Issue == HumanFaceIssue::ControlOutOfRange &&
               ToQString(report.FirstControl.View()) == edit.Control;
    }
    const bool isFirst = ToQString(report.Body.FirstControl.View()) == edit.Control;
    switch (report.Body.Issue)
    {
        case HumanBodyIssue::ControlOutOfRange:
            return isFirst;
        case HumanBodyIssue::IncompatibleControls:
            // A lower value only takes from the sum.
            return edit.Value > edit.Previous &&
                   (isFirst == true || ToQString(report.Body.SecondControl.View()) == edit.Control);
        case HumanBodyIssue::UnreachableMeasurement: {
            // The other controls decide what a measurement reaches.
            HumanRecipe before = recipe;
            HumanControlValues& changes = GetChanges(before, edit.Part);
            changes.remove(edit.Control);
            const HumanControlValues::const_iterator stored = current.BuildChanges.constFind(edit.Control);
            if (stored != current.BuildChanges.cend())
            {
                changes.insert(edit.Control, stored.value());
            }
            HumanShapeControlList ignoredControls;
            HumanFaceReport previous;
            return library.ResolvePart(before, edit.Part, ignoredControls, previous) == true ||
                   previous.Body.Issue != HumanBodyIssue::UnreachableMeasurement ||
                   previous.Body.Measurement.View() != report.Body.Measurement.View();
        }
        default:
            return false;
    }
}

/// Take a stored problem out of the recipe, so that it hides no other. The edited control keeps its value.
/// @return False when nothing is left to take out.
bool TryRemoveStoredProblem(const HumanShapeLibrary& library,
                            const ControlEdit& edit,
                            const HumanFaceReport& report,
                            HumanRecipe& inoutRecipe)
{
    HumanControlValues& changes = GetChanges(inoutRecipe, edit.Part);
    ShapeRepair repair = ReadRepair(report);
    if (repair.Unknown.isEmpty() == false && changes.remove(repair.Unknown) > 0)
    {
        return true;
    }
    if (repair.Control == edit.Control && report.Body.Issue == HumanBodyIssue::IncompatibleControls)
    {
        const bool isFirst = ToQString(report.Body.FirstControl.View()) == edit.Control;
        repair.Control =
            ToQString(isFirst == true ? report.Body.SecondControl.View() : report.Body.FirstControl.View());
        const HumanShapeControl* boundsOrNull =
            FindOrNull(GetControls(library.GetNeutral(), edit.Part), repair.Control);
        repair.Value = boundsOrNull != nullptr ? boundsOrNull->Minimum : 0;
    }
    const bool isRepairable = repair.Control.isEmpty() == false && repair.Control != edit.Control;
    const HumanControlValues::const_iterator set = changes.constFind(repair.Control);
    if (isRepairable == true && (set == changes.cend() || set.value() != repair.Value))
    {
        changes.insert(repair.Control, repair.Value);
        return true;
    }
    // Only another recipe file repairs the rest.
    QString& file = edit.Part == HumanShapePart::Body ? inoutRecipe.Build : inoutRecipe.Face;
    const bool hasFile = file.isEmpty() == false;
    file.clear();
    return hasFile;
}
} // namespace

HumanProposal ProposeHumanControl(const HumanShapeLibrary& library,
                                  const HumanRecipe& current,
                                  HumanShapePart part,
                                  const QString& control,
                                  float64 value)
{
    /// Far more than the rules can report about the controls of one part.
    constexpr usize MAX_STORED_PROBLEMS = 4 * MAX_HUMAN_CONTROLS;
    HumanProposal proposal;
    proposal.Recipe = WithHumanControl(library, current, part, control, value);
    const HumanShapeControlList shown = library.ListControls(current, part);
    const HumanShapeControl* shownOrNull = FindOrNull(shown, control);
    const ControlEdit edit{part, control, value, shownOrNull != nullptr ? shownOrNull->Value : 0};
    // The rules report one problem at a time. Properties already explains a stored one, and this change may be part of
    // the way out of it, so it is taken out of a copy until the change shows a problem of its own or none is left.
    HumanRecipe repaired = proposal.Recipe;
    for (usize i = 0; i < MAX_STORED_PROBLEMS; ++i)
    {
        HumanShapeControlList ignoredControls;
        HumanFaceReport report;
        if (library.ResolvePart(repaired, part, ignoredControls, report) == true)
        {
            break;
        }
        if (IsCausedByEdit(library, current, repaired, edit, report) == true)
        {
            return library.Explain(proposal.Recipe, report);
        }
        if (TryRemoveStoredProblem(library, edit, report, repaired) == false)
        {
            break;
        }
    }
    return proposal;
}
} // namespace ludus::editor
