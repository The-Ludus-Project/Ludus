#include "internal/world_human.h"
#include "internal/biome_files.h"
#include "internal/render_scene.h"
#include "internal/world_human_files.h"
#include "internal/world_properties.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
using content::procedural::GenerationStatus;
using content::procedural::HUMAN_HAIR_REGION_COUNT;
using content::procedural::HumanHairIssue;
using content::procedural::HumanHairRegion;
using content::procedural::HumanHairReport;
using content::procedural::HumanHairStyle;

namespace
{
const QString FOLDER = QStringLiteral("folder");
const QString BUILD = QStringLiteral("build");
const QString BUILD_CHANGES = QStringLiteral("buildControls");
const QString FACE = QStringLiteral("face");
const QString FACE_CHANGES = QStringLiteral("faceControls");
const QString FACE_LOCKED = QStringLiteral("faceLocked");
const QString APPEARANCE = QStringLiteral("appearance");
const QString HAIRLINE = QStringLiteral("hairline");
const QString HAIR_REROLL = QStringLiteral("hairReroll");
const QString ROSTER = QStringLiteral("roster");
const QString ROSTER_PERSON = QStringLiteral("rosterPerson");
const QString HAIR_LIBRARY_FILE = QStringLiteral("hair.json");

/// Component property prefixes in HumanHairRegion order.
constexpr StaticArray<QLatin1StringView, HUMAN_HAIR_REGION_COUNT> REGION_KEYS{
    {"scalp"_L1, "brows"_L1, "lashes"_L1, "facialHair"_L1}};

/// Most changes a picture makes to the other regions and the hairline: each region is refreshed, dyed and left out at
/// most once.
constexpr usize MAX_PICTURE_STEPS = 1 + (3 * HUMAN_HAIR_REGION_COUNT);

QString GetRegionKey(usize region, QLatin1StringView property)
{
    return QString(REGION_KEYS[region]) + property;
}

HumanControlValues ReadChanges(const QJsonValue& list)
{
    HumanControlValues changes;
    for (const QJsonValue entry : list.toArray())
    {
        const QJsonObject change = entry.toObject();
        changes.insert(change.value(WORLD_NUMBER_LIST_KEY).toString(),
                       change.value(WORLD_NUMBER_LIST_VALUE).toDouble());
    }
    return changes;
}

QJsonArray MakeChangeList(const HumanControlValues& changes)
{
    QJsonArray list;
    for (HumanControlValues::const_iterator change = changes.cbegin(); change != changes.cend(); ++change)
    {
        list.append(QJsonObject{{WORLD_NUMBER_LIST_KEY, change.key()}, {WORLD_NUMBER_LIST_VALUE, change.value()}});
    }
    return list;
}

/// The region a choice belongs to, by its index in HumanRecipe::Hair.
HumanHairPick& GetPick(HumanRecipe& inoutRecipe, HumanHairRegion region)
{
    return inoutRecipe.Hair[static_cast<usize>(region)];
}

/// `Bob (Hair)`, or `Bob (Hair, locked)`.
QString DescribeStyle(const HumanRecipe& recipe, HumanHairRegion region)
{
    const HumanHairPick& pick = recipe.Hair[static_cast<usize>(region)];
    return (pick.IsLocked == true ? QStringLiteral("%1 (%2, locked)") : QStringLiteral("%1 (%2)"))
        .arg(GetHumanChoiceName(pick.Style), GetHumanRegionName(region));
}

/// Whether the report is about the region itself rather than a problem between other regions.
bool IsAbout(const HumanHairReport& report, HumanHairRegion region)
{
    return report.Region == region ||
           (report.Issue == HumanHairIssue::ConflictingStyles && report.OtherRegion == region);
}

/// The recipe with problems that a single choice neither causes nor solves removed: outdated fits, and styles, dyes or
/// a hairline the library no longer has. What remains tells whether the chosen parts go together.
HumanRecipe MakeProbe(const HumanHairLibrary& library, const HumanRecipe& recipe)
{
    HumanRecipe probe = recipe;
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const HumanHairRegion region = static_cast<HumanHairRegion>(i);
        const bool isLocked = probe.Hair[i].IsLocked;
        const bool isKnown = library.GetStyles(region).contains(probe.Hair[i].Style);
        probe = library.WithStyle(probe, region, isKnown == true ? probe.Hair[i].Style : QString());
        probe.Hair[i].IsLocked = isKnown == true && isLocked == true;
        probe.Hair[i].Dye = ToQString(library.GetCatalogue().Dyes[0].Id.View());
    }
    bool hasHairline = false;
    for (const content::ResourceId& hairline : library.GetCatalogue().Hairlines)
    {
        hasHairline = hasHairline == true || ToQString(hairline.View()) == probe.Hairline;
    }
    if (hasHairline == false)
    {
        probe.Hairline = ToQString(library.GetCatalogue().Hairlines[0].View());
    }
    return probe;
}

/// Lock every region that has a style except one, so that a reported repair can change only that one.
HumanRecipe LockOthers(const HumanRecipe& recipe, HumanHairRegion region)
{
    HumanRecipe locked = recipe;
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        locked.Hair[i].IsLocked = i != static_cast<usize>(region) && locked.Hair[i].Style.isEmpty() == false;
    }
    return locked;
}

/// Offer a repair unless it repeats the current recipe or does not resolve the problem.
void AddRepair(const HumanHairLibrary& library,
               const HumanRecipe& current,
               const QString& action,
               const HumanRecipe& repaired,
               HumanProposal& inoutProposal)
{
    HumanHairReport report;
    if (library.Check(MakeProbe(library, repaired), report) == true &&
        MakeHumanComponent(repaired) != MakeHumanComponent(current))
    {
        inoutProposal.Repairs.append({action, repaired});
    }
}
} // namespace

HumanRecipe ReadHumanRecipe(const QJsonObject& component)
{
    HumanRecipe recipe;
    recipe.Folder = component.value(FOLDER).toString();
    recipe.Build = component.value(BUILD).toString();
    recipe.BuildChanges = ReadChanges(component.value(BUILD_CHANGES));
    recipe.Face = component.value(FACE).toString();
    recipe.FaceChanges = ReadChanges(component.value(FACE_CHANGES));
    recipe.IsFaceLocked = component.value(FACE_LOCKED).toBool();
    recipe.Appearance = component.value(APPEARANCE).toString();
    recipe.Hairline = component.value(HAIRLINE).toString();
    recipe.HairReroll = component.value(HAIR_REROLL).toInt(0);
    recipe.Roster = component.value(ROSTER).toString();
    recipe.RosterPerson = component.value(ROSTER_PERSON).toString();
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        HumanHairPick& pick = recipe.Hair[i];
        pick.Style = component.value(GetRegionKey(i, "Style"_L1)).toString();
        pick.Dye = component.value(GetRegionKey(i, "Dye"_L1)).toString();
        pick.FitRevision = component.value(GetRegionKey(i, "Fit"_L1)).toInt(1);
        pick.IsLocked = component.value(GetRegionKey(i, "Locked"_L1)).toBool();
    }
    return recipe;
}

bool IsNewHumanProperty(const QString& property)
{
    return property == BUILD || property == BUILD_CHANGES || property == FACE_CHANGES || property == FACE_LOCKED ||
           property == ROSTER || property == ROSTER_PERSON;
}

QJsonObject MakeHumanComponent(const HumanRecipe& recipe)
{
    QJsonObject component{{FOLDER, recipe.Folder},
                          {BUILD, recipe.Build},
                          {BUILD_CHANGES, MakeChangeList(recipe.BuildChanges)},
                          {FACE, recipe.Face},
                          {FACE_CHANGES, MakeChangeList(recipe.FaceChanges)},
                          {FACE_LOCKED, recipe.IsFaceLocked},
                          {APPEARANCE, recipe.Appearance},
                          {HAIRLINE, recipe.Hairline},
                          {HAIR_REROLL, recipe.HairReroll},
                          {ROSTER, recipe.Roster},
                          {ROSTER_PERSON, recipe.RosterPerson}};
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const HumanHairPick& pick = recipe.Hair[i];
        component.insert(GetRegionKey(i, "Style"_L1), pick.Style);
        component.insert(GetRegionKey(i, "Dye"_L1), pick.Dye);
        component.insert(GetRegionKey(i, "Fit"_L1), pick.FitRevision);
        component.insert(GetRegionKey(i, "Locked"_L1), pick.IsLocked);
    }
    return component;
}

QByteArray MakeHumanHairDocument(const HumanRecipe& recipe)
{
    QJsonObject document{{QStringLiteral("schema"), 1}, {HAIRLINE, recipe.Hairline}};
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        const HumanHairPick& pick = recipe.Hair[i];
        const QString region = ToQString(content::procedural::GetHumanHairRegionId(static_cast<HumanHairRegion>(i)));
        document.insert(region,
                        pick.Style.isEmpty() == true ? QJsonObject{{QStringLiteral("excluded"), true}}
                                                     : QJsonObject{{QStringLiteral("style"), pick.Style},
                                                                   {QStringLiteral("fitRevision"), pick.FitRevision},
                                                                   {QStringLiteral("locked"), pick.IsLocked},
                                                                   {QStringLiteral("dye"), pick.Dye}});
    }
    return QJsonDocument(document).toJson(QJsonDocument::Compact);
}

QString GetHumanFilePath(const QString& folder, const QString& file)
{
    // The libraries may lie in the project folder itself, which cleanPath spells without a leading "./".
    return QDir::cleanPath(folder + u'/' + file);
}

QString GetHumanChoiceName(const QString& id)
{
    QString name = id;
    name.replace(u'-', u' ');
    return name.isEmpty() == true ? name : name.left(1).toUpper() + name.mid(1);
}

QString GetHumanRegionName(HumanHairRegion region)
{
    return ToQString(content::procedural::GetHumanHairSlotName(region));
}

QString DescribeHumanHairReport(const HumanHairReport& report)
{
    const QString region = GetHumanRegionName(report.Region);
    const QString style = GetHumanChoiceName(ToQString(report.Style.View()));
    const QString file = ToQString(report.File.View());
    switch (report.Issue)
    {
        case HumanHairIssue::UnknownStyle:
            return QStringLiteral("The hair library has no %1 style named “%2”.")
                .arg(region, ToQString(report.Style.View()));
        case HumanHairIssue::UnknownDye:
            return QStringLiteral("The hair library has no dye named “%1”, which %2 uses.")
                .arg(ToQString(report.Dye.View()), region);
        case HumanHairIssue::UnknownHairline:
            return QStringLiteral("The hair library has no hairline named “%1”.")
                .arg(ToQString(report.Hairline.View()));
        case HumanHairIssue::StaleFit:
            return QStringLiteral("%1 (%2) changed after it was chosen: revision %3 is now %4.")
                .arg(style, region)
                .arg(report.Value)
                .arg(report.RepairRevision);
        case HumanHairIssue::IncompatibleHairline:
            return QStringLiteral("%1 (%2%3) grows on the %4, which the %5 hairline leaves bare.")
                .arg(style,
                     region,
                     report.IsLocked == true ? QStringLiteral(", locked") : QString(),
                     GetHumanChoiceName(ToQString(report.Coverage.View())).toLower(),
                     GetHumanChoiceName(ToQString(report.Hairline.View())).toLower());
        case HumanHairIssue::ConflictingStyles:
            return QStringLiteral("%1 (%2) and %3 (%4) grow on the same skin.")
                .arg(style,
                     region,
                     GetHumanChoiceName(ToQString(report.OtherStyle.View())),
                     GetHumanRegionName(report.OtherRegion));
        case HumanHairIssue::StaleLibrary:
            return QStringLiteral("The hair library was made for another face or surface. Restore the folder's files "
                                  "from one revision.");
        case HumanHairIssue::MissingFile:
            return QStringLiteral("%1 needs %2, which is missing. Restore the file or choose another style.")
                .arg(style.isEmpty() == true ? QStringLiteral("The hair") : style, file);
        case HumanHairIssue::ChangedFile:
            return QStringLiteral("%1 changed after the hair library recorded it. Restore the file or choose another "
                                  "style.")
                .arg(file);
        case HumanHairIssue::InvalidMap:
            return QStringLiteral("%1 is not a valid strand map. Restore the file.").arg(file);
        case HumanHairIssue::RootGap:
        case HumanHairIssue::RootPenetration:
        case HumanHairIssue::CardPenetration:
        case HumanHairIssue::EyePenetration:
        case HumanHairIssue::Silhouette:
        case HumanHairIssue::DegenerateFrame:
            return QStringLiteral(
                       "%1 (%2) does not fit this body and face%3. Choose another style, or change the shape.")
                .arg(style,
                     region,
                     report.Pose.View().empty() == true
                         ? QString()
                         : QStringLiteral(" in the “%1” expression").arg(ToQString(report.Pose.View())));
        case HumanHairIssue::InvalidAppearance:
            return QStringLiteral("The hair does not match the face and surface in the folder.");
        case HumanHairIssue::InvalidDocument:
            return QStringLiteral("The hair library or a hair part is malformed. Restore the folder's files.");
        case HumanHairIssue::None:
            break;
    }
    return QStringLiteral("The hair could not be cooked. Free memory, then try again.");
}

bool HumanHairLibrary::Load(const QString& projectRoot,
                            const QString& folder,
                            HumanHairLibrary& outLibrary,
                            QString& outError)
{
    HumanHairLibrary library;
    HumanHairReport report;
    const QString path = GetHumanFilePath(folder, HAIR_LIBRARY_FILE);
    if (ReadProjectAsset(projectRoot,
                         path,
                         library.mBytes,
                         outError,
                         static_cast<int64>(content::procedural::MAX_HUMAN_HAIR_BYTES)) == false)
    {
        return false;
    }
    const GenerationStatus status =
        content::procedural::TryReadHumanHairCatalogue(BorrowBytes(library.mBytes), library.mCatalogue, report);
    if (status != GenerationStatus::Success)
    {
        outError =
            QStringLiteral("%1 is not a valid hair library. Restore it or choose another human folder.").arg(path);
        return false;
    }
    for (const HumanHairStyle& style : library.mCatalogue.Styles)
    {
        // World stores a fit revision as int32, while the format allows any positive uint64.
        int32 storedRevision = 0;
        if (TryIntegerCast(style.Revision, storedRevision) == false)
        {
            outError = QStringLiteral("%1 gives %2 revision %3, but World stores revisions up to %4. Lower it.")
                           .arg(path, GetHumanChoiceName(ToQString(style.Id.View())))
                           .arg(style.Revision)
                           .arg(INT32_MAX);
            return false;
        }
    }
    outLibrary = Move(library);
    outError.clear();
    return true;
}

QStringList HumanHairLibrary::GetStyles(HumanHairRegion region) const
{
    QStringList styles;
    for (const HumanHairStyle& style : mCatalogue.Styles)
    {
        if (style.Region == region)
        {
            styles.append(ToQString(style.Id.View()));
        }
    }
    return styles;
}

bool HumanHairLibrary::Check(const HumanRecipe& recipe, HumanHairReport& outReport) const
{
    const QByteArray document = MakeHumanHairDocument(recipe);
    return content::procedural::TryCheckHumanHairRecipe(BorrowBytes(mBytes), BorrowBytes(document), outReport) ==
           GenerationStatus::Success;
}

HumanRecipe HumanHairLibrary::WithStyle(const HumanRecipe& recipe, HumanHairRegion region, const QString& style) const
{
    HumanRecipe changed = recipe;
    HumanHairPick& pick = GetPick(changed, region);
    pick.Style = style;
    pick.FitRevision = 1;
    if (style.isEmpty() == true)
    {
        pick.IsLocked = false;
        return changed;
    }
    for (const HumanHairStyle& entry : mCatalogue.Styles)
    {
        if (ToQString(entry.Id.View()) == style)
        {
            pick.FitRevision = static_cast<int32>(entry.Revision);
        }
    }
    if (pick.Dye.isEmpty() == true)
    {
        pick.Dye = ToQString(mCatalogue.Dyes[0].Id.View());
    }
    return changed;
}

HumanProposal ProposeHumanStyle(const HumanHairLibrary& library,
                                const HumanRecipe& current,
                                HumanHairRegion region,
                                const QString& style)
{
    HumanProposal proposal;
    proposal.Recipe = library.WithStyle(current, region, style);
    const HumanRecipe probe = MakeProbe(library, proposal.Recipe);
    HumanHairReport report;
    if (library.Check(probe, report) == true || IsAbout(report, region) == false)
    {
        return proposal;
    }
    const HumanRecipe keepOthers = LockOthers(probe, region);
    static_cast<void>(library.Check(keepOthers, report));
    const QString alternative = ToQString(report.RepairStyle.View());
    if (report.Issue == HumanHairIssue::ConflictingStyles)
    {
        const HumanHairRegion blocker = report.Region == region ? report.OtherRegion : report.Region;
        proposal.Problem = QStringLiteral("%1 grows on the same skin as %2.")
                               .arg(GetHumanChoiceName(style), DescribeStyle(proposal.Recipe, blocker));
        proposal.Note = QStringLiteral("blocked by %1")
                            .arg(GetHumanChoiceName(proposal.Recipe.Hair[static_cast<usize>(blocker)].Style));
    }
    else
    {
        proposal.Problem = DescribeHumanHairReport(report);
        proposal.Note = QStringLiteral("needs another hairline");
    }
    if (report.Region == region && alternative.isEmpty() == false)
    {
        AddRepair(library,
                  current,
                  QStringLiteral("Use %1").arg(GetHumanChoiceName(alternative)),
                  library.WithStyle(current, region, alternative),
                  proposal);
    }
    const QString hairline = ToQString(report.RepairHairline.View());
    if (hairline.isEmpty() == false)
    {
        HumanRecipe repaired = proposal.Recipe;
        repaired.Hairline = hairline;
        AddRepair(library,
                  current,
                  QStringLiteral("Use the %1 hairline").arg(GetHumanChoiceName(hairline).toLower()),
                  repaired,
                  proposal);
    }
    // Keep the requested style instead, and change what blocks it if that is unlocked.
    HumanRecipe keepRequest = probe;
    GetPick(keepRequest, region).IsLocked = true;
    if (library.Check(keepRequest, report) == false && report.Region != region &&
        report.RepairStyle.View().empty() == false)
    {
        const QString replacement = ToQString(report.RepairStyle.View());
        AddRepair(
            library,
            current,
            QStringLiteral("Change %1 to %2").arg(GetHumanRegionName(report.Region), GetHumanChoiceName(replacement)),
            library.WithStyle(proposal.Recipe, report.Region, replacement),
            proposal);
    }
    return proposal;
}

HumanProposal ProposeHumanHairline(const HumanHairLibrary& library, const HumanRecipe& current, const QString& hairline)
{
    HumanProposal proposal;
    proposal.Recipe = current;
    proposal.Recipe.Hairline = hairline;
    HumanHairReport report;
    if (library.Check(MakeProbe(library, proposal.Recipe), report) == true ||
        report.Issue != HumanHairIssue::IncompatibleHairline)
    {
        return proposal;
    }
    proposal.Problem = DescribeHumanHairReport(report);
    // Several regions may grow where the hairline is bare; one repair changes them all or is not offered.
    HumanRecipe repaired = proposal.Recipe;
    QStringList changes;
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT && report.RepairStyle.View().empty() == false; ++i)
    {
        const QString style = ToQString(report.RepairStyle.View());
        repaired = library.WithStyle(repaired, report.Region, style);
        changes.append(QStringLiteral("%1 to %2").arg(GetHumanRegionName(report.Region), GetHumanChoiceName(style)));
        if (library.Check(MakeProbe(library, repaired), report) == true)
        {
            break;
        }
    }
    if (changes.isEmpty() == false)
    {
        AddRepair(library,
                  current,
                  QStringLiteral("Change %1").arg(changes.join(QStringLiteral(" and "))),
                  repaired,
                  proposal);
    }
    return proposal;
}

HumanProposal InspectHumanHair(const HumanHairLibrary& library, const HumanRecipe& recipe)
{
    HumanProposal proposal;
    proposal.Recipe = recipe;
    HumanHairReport report;
    if (library.Check(recipe, report) == true)
    {
        return proposal;
    }
    proposal.Problem = DescribeHumanHairReport(report);
    const QString region = GetHumanRegionName(report.Region);
    if (report.RepairStyle.View().empty() == false)
    {
        const QString style = ToQString(report.RepairStyle.View());
        proposal.Repairs.append({QStringLiteral("Change %1 to %2").arg(region, GetHumanChoiceName(style)),
                                 library.WithStyle(recipe, report.Region, style)});
    }
    if (report.RepairHairline.View().empty() == false)
    {
        HumanRecipe repaired = recipe;
        repaired.Hairline = ToQString(report.RepairHairline.View());
        proposal.Repairs.append(
            {QStringLiteral("Use the %1 hairline").arg(GetHumanChoiceName(repaired.Hairline).toLower()), repaired});
    }
    if (report.RepairDye.View().empty() == false)
    {
        HumanRecipe repaired = recipe;
        GetPick(repaired, report.Region).Dye = ToQString(report.RepairDye.View());
        proposal.Repairs.append(
            {QStringLiteral("Dye %1 %2").arg(region, GetHumanChoiceName(GetPick(repaired, report.Region).Dye)),
             repaired});
    }
    if (report.RepairRevision != 0)
    {
        HumanRecipe repaired = recipe;
        GetPick(repaired, report.Region).FitRevision = static_cast<int32>(report.RepairRevision);
        proposal.Repairs.append({QStringLiteral("Use revision %1 of %2")
                                     .arg(report.RepairRevision)
                                     .arg(GetHumanChoiceName(ToQString(report.Style.View()))),
                                 repaired});
    }
    return proposal;
}

HumanPictureRecipe MakeHumanPictureRecipe(const HumanHairLibrary& library,
                                          const HumanRecipe& current,
                                          HumanHairRegion region,
                                          const QString& style)
{
    HumanPictureRecipe picture;
    picture.Recipe = library.WithStyle(current, region, style);
    picture.Recipe.HairReroll = 0;
    picture.Recipe.IsFaceLocked = false;
    picture.Recipe.Roster.clear();
    picture.Recipe.RosterPerson.clear();
    for (HumanHairPick& pick : picture.Recipe.Hair)
    {
        pick.IsLocked = false;
    }
    QStringList without;
    QString hairline;
    // Each step removes one problem of another region or the hairline, so the steps are bounded. What remains is about
    // the style itself, and its cook explains it.
    for (usize step = 0; step < MAX_PICTURE_STEPS; ++step)
    {
        HumanHairReport report;
        if (library.Check(picture.Recipe, report) == true)
        {
            break;
        }
        if (report.Issue == HumanHairIssue::UnknownHairline ||
            (report.Issue == HumanHairIssue::IncompatibleHairline && report.Region == region &&
             report.RepairHairline.View().empty() == false))
        {
            picture.Recipe.Hairline = report.Issue == HumanHairIssue::UnknownHairline
                                          ? ToQString(library.GetCatalogue().Hairlines[0].View())
                                          : ToQString(report.RepairHairline.View());
            hairline = GetHumanChoiceName(picture.Recipe.Hairline).toLower();
            continue;
        }
        const HumanHairRegion other = report.Issue == HumanHairIssue::ConflictingStyles && report.Region == region
                                          ? report.OtherRegion
                                          : report.Region;
        if (other == region)
        {
            break;
        }
        const QString otherStyle = GetPick(picture.Recipe, other).Style;
        if (report.Issue == HumanHairIssue::StaleFit)
        {
            picture.Recipe = library.WithStyle(picture.Recipe, other, otherStyle);
        }
        else if (report.Issue == HumanHairIssue::UnknownDye)
        {
            GetPick(picture.Recipe, other).Dye = ToQString(library.GetCatalogue().Dyes[0].Id.View());
        }
        else if (otherStyle.isEmpty() == false)
        {
            picture.Recipe = library.WithStyle(picture.Recipe, other, {});
            without.append(GetHumanChoiceName(otherStyle));
        }
        else
        {
            break;
        }
    }
    if (hairline.isEmpty() == false)
    {
        picture.Note = QStringLiteral("Shown with the %1 hairline.").arg(hairline);
    }
    if (without.isEmpty() == false)
    {
        picture.Note += picture.Note.isEmpty() == true ? QString() : QStringLiteral(" ");
        picture.Note += QStringLiteral("Shown without %1.").arg(without.join(QStringLiteral(" and ")));
    }
    return picture;
}

QStringList ListHumanFiles(const QString& projectRoot, const QString& folder, const QString& kind)
{
    QStringList files;
    if (folder.isEmpty() == true)
    {
        return files;
    }
    const QDir directory(QDir(projectRoot).absoluteFilePath(GetHumanFilePath(folder, kind)));
    for (const QString& name : directory.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name))
    {
        files.append(kind + u'/' + name);
    }
    return files;
}

bool MakeInitialHumanRecipe(const QString& projectRoot,
                            const QString& folder,
                            HumanRecipe& outRecipe,
                            QString& outError)
{
    HumanHairLibrary library;
    if (HumanHairLibrary::Load(projectRoot, folder, library, outError) == false)
    {
        return false;
    }
    const auto choose =
        [&projectRoot, &folder, &outError](const QString& kind, const QString& preferred, QString& outFile) {
            const QStringList files = ListHumanFiles(projectRoot, folder, kind);
            if (files.isEmpty() == true)
            {
                outError = QStringLiteral("%1 has no recipe. Add one, or choose another human folder.")
                               .arg(GetHumanFilePath(folder, kind));
                return false;
            }
            const QString file = kind + u'/' + preferred;
            outFile = files.contains(file) == true ? file : files.first();
            return true;
        };
    HumanRecipe recipe;
    recipe.Folder = QDir::cleanPath(folder);
    recipe.Hairline = ToQString(library.GetCatalogue().Hairlines[0].View());
    if (choose(QStringLiteral("faces"), QStringLiteral("neutral.json"), recipe.Face) == false ||
        choose(QStringLiteral("appearances"), QStringLiteral("plain.json"), recipe.Appearance) == false)
    {
        return false;
    }
    // A folder without body controls keeps the family's own body.
    if (HasHumanBodyFiles(projectRoot, folder) == true &&
        choose(QStringLiteral("builds"), QStringLiteral("neutral.json"), recipe.Build) == false)
    {
        return false;
    }
    for (const HumanHairRegion region : {HumanHairRegion::Scalp, HumanHairRegion::Brows, HumanHairRegion::Lashes})
    {
        for (const QString& style : library.GetStyles(region))
        {
            const HumanProposal proposal = ProposeHumanStyle(library, recipe, region, style);
            if (proposal.Problem.isEmpty() == true)
            {
                recipe = proposal.Recipe;
                break;
            }
        }
    }
    outRecipe = Move(recipe);
    outError.clear();
    return true;
}
} // namespace ludus::editor
