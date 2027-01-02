#include "internal/world_human_roster.h"
#include "internal/render_scene.h"
#include "internal/world_human_files.h"
#include "internal/world_human_shape.h"

#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/procedural/character/human_population.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/procedural/core/generation_trace.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <limits>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
using namespace content::procedural;

namespace
{
/// Room for the largest roster: 64 people, 16 styles and 32 entries in every list.
constexpr int64 MAX_ROSTER_BYTES = int64{256} * 1024;
constexpr int32 ROSTER_VERSION = 1;
/// People share their bodies, faces and skins, so a roster's cook keeps what it has made until it ends.
constexpr GenerationCacheLimits ROSTER_CACHE_LIMITS{256, usize{64} << 20U};
/// More stages than the cooks of the largest roster run.
constexpr usize TRACE_CAPACITY = 1024;
constexpr int32 DECIMAL = 10;

/// A list entry that names a recipe file by a persistent ID.
struct RosterFile final
{
    uint32 Id = 0;
    QString File;
    QByteArray Recipe;
};
struct RosterStage final
{
    QString Name;
    uint32 Body = 0;
    uint32 Variant = 0;
};
struct RosterStyle final
{
    uint32 Id = 0;
    QString Name;
    uint16 Weight = 1;
    bool HasQuota = false;
    uint32 Quota = 0;
    float64 MinimumStature = 0;
    float64 MaximumStature = 0;
    QVector<RosterFile> Appearances;
};
struct RosterPerson final
{
    uint64 Id = 0;
    QString Name;
    uint32 Body = 0;
    uint32 Face = 0;
    uint32 Style = 0;
    uint32 Reroll = 0;
    QString Stage;
};
struct Roster final
{
    uint64 Seed = 0;
    uint64 Revision = 0;
    QVector<RosterFile> Bodies;
    QVector<RosterFile> Faces;
    QVector<RosterStage> Stages;
    QVector<RosterStyle> Styles;
    QVector<RosterPerson> People;
};

template <typename Record>
const Record* FindOrNull(const QVector<Record>& records, uint32 id)
{
    for (const Record& record : records)
    {
        if (record.Id == id)
        {
            return &record;
        }
    }
    return nullptr;
}

/// Reads one roster document and keeps the first problem, which names the entry to change.
class RosterReader final
{
public:
    [[nodiscard]] bool Read(const QByteArray& bytes, Roster& outRoster, QString& outProblem)
    {
        QJsonParseError parse;
        const QJsonObject root = QJsonDocument::fromJson(bytes, &parse).object();
        Roster roster;
        if (parse.error != QJsonParseError::NoError)
        {
            fail(QStringLiteral("it is not valid JSON at byte %1: %2").arg(parse.offset).arg(parse.errorString()));
        }
        else if (root.value("schema"_L1) != QJsonValue(ROSTER_VERSION))
        {
            fail(QStringLiteral("its “schema” is not %1").arg(ROSTER_VERSION));
        }
        else
        {
            checkFields(root,
                        QStringLiteral("the roster"),
                        {"schema"_L1,
                         "seed"_L1,
                         "revision"_L1,
                         "bodies"_L1,
                         "faces"_L1,
                         "stages"_L1,
                         "styles"_L1,
                         "people"_L1});
            roster.Seed = readIdentity(root, "seed"_L1, QStringLiteral("the roster"), 0);
            roster.Revision = readIdentity(root, "revision"_L1, QStringLiteral("the roster"), 1);
            roster.Bodies = readFiles(root.value("bodies"_L1), QStringLiteral("bodies"));
            roster.Faces = readFiles(root.value("faces"_L1), QStringLiteral("faces"));
            if (root.contains("stages"_L1) == true && root.value("stages"_L1).isArray() == false)
            {
                fail(QStringLiteral("“stages” needs a list"));
            }
            readStages(root.value("stages"_L1).toArray(), roster);
            readStyles(root.value("styles"_L1).toArray(), roster);
            readPeople(root.value("people"_L1).toArray(), roster);
        }
        outProblem = mProblem;
        if (mProblem.isEmpty() == false)
        {
            return false;
        }
        outRoster = Move(roster);
        return true;
    }

private:
    void fail(const QString& problem)
    {
        if (mProblem.isEmpty() == true)
        {
            mProblem = problem;
        }
    }

    /// A misspelled field would otherwise silently use its default.
    void checkFields(const QJsonObject& record, const QString& where, std::initializer_list<QLatin1StringView> known)
    {
        for (const QString& field : record.keys())
        {
            bool isKnown = false;
            for (const QLatin1StringView name : known)
            {
                isKnown = isKnown == true || field == name;
            }
            if (isKnown == false)
            {
                fail(QStringLiteral("%1 has an unknown field “%2”").arg(where, field));
            }
        }
    }

    /// A 64-bit number, which JSON readers round unless it is text.
    uint64 readIdentity(const QJsonObject& record, QLatin1StringView field, const QString& where, uint64 minimum)
    {
        bool isNumber = false;
        const uint64 value = record.value(field).toString().toULongLong(&isNumber, DECIMAL);
        if (isNumber == false || value < minimum)
        {
            fail(QStringLiteral("%1 needs “%2” as a whole number in quotes, at least %3")
                     .arg(where, field)
                     .arg(minimum));
        }
        return value;
    }

    /// An optional whole number.
    uint32 readNumber(const QJsonObject& record,
                      QLatin1StringView field,
                      const QString& where,
                      uint32 fallback,
                      uint32 maximum = std::numeric_limits<uint32>::max())
    {
        if (record.contains(field) == false)
        {
            return fallback;
        }
        const float64 value = record.value(field).toDouble(-1);
        if (value < 0 || value > static_cast<float64>(maximum) ||
            value != static_cast<float64>(static_cast<uint32>(value)))
        {
            fail(QStringLiteral("%1 needs “%2” as a whole number from 0 to %3").arg(where, field).arg(maximum));
            return fallback;
        }
        return static_cast<uint32>(value);
    }

    /// An optional height in metres; 0 for no bound.
    float64 readStature(const QJsonObject& record, QLatin1StringView field, const QString& where)
    {
        const float64 value = record.contains(field) == true ? record.value(field).toDouble(-1) : 0;
        if (value < 0)
        {
            fail(QStringLiteral("%1 needs “%2” as a number of metres, without quotes and not below 0")
                     .arg(where, field));
        }
        return value;
    }

    /// An optional text.
    QString readText(const QJsonObject& record, QLatin1StringView field, const QString& where, const QString& fallback)
    {
        const QJsonValue value = record.value(field);
        if (record.contains(field) == true && value.isString() == false)
        {
            fail(QStringLiteral("%1 needs “%2” as text in quotes").arg(where, field));
        }
        return value.toString(fallback);
    }

    template <typename Record>
    uint32 readId(const QJsonObject& record, const QString& list, const QVector<Record>& previous)
    {
        const uint32 id = readNumber(record, "id"_L1, list, 0);
        if (id == 0)
        {
            fail(QStringLiteral("an entry of “%1” has no “id” above 0").arg(list));
        }
        else if (FindOrNull(previous, id) != nullptr)
        {
            fail(QStringLiteral("“%1” has the id %2 twice").arg(list).arg(id));
        }
        return id;
    }

    QVector<RosterFile> readFiles(const QJsonValue& value, const QString& list)
    {
        QVector<RosterFile> files;
        const QJsonArray entries = value.toArray();
        if (entries.isEmpty() == true || static_cast<usize>(entries.size()) > MAX_HUMAN_PRESETS)
        {
            fail(QStringLiteral("“%1” needs 1 to %2 entries").arg(list).arg(MAX_HUMAN_PRESETS));
            return files;
        }
        for (const QJsonValue entry : entries)
        {
            const QJsonObject record = entry.toObject();
            checkFields(record, QStringLiteral("an entry of “%1”").arg(list), {"id"_L1, "file"_L1});
            RosterFile file;
            file.Id = readId(record, list, files);
            file.File = record.value("file"_L1).toString();
            if (file.File.isEmpty() == true)
            {
                fail(QStringLiteral("entry %1 of “%2” has no “file”").arg(file.Id).arg(list));
            }
            files.append(file);
        }
        return files;
    }

    void readStages(const QJsonArray& entries, Roster& inoutRoster)
    {
        for (const QJsonValue entry : entries)
        {
            const QJsonObject record = entry.toObject();
            RosterStage stage;
            stage.Name = record.value("name"_L1).toString();
            const QString where = QStringLiteral("stage “%1”").arg(stage.Name);
            checkFields(record, where, {"name"_L1, "body"_L1, "variant"_L1});
            stage.Body = readNumber(record, "body"_L1, where, 0);
            stage.Variant = readNumber(record, "variant"_L1, where, 0);
            if (stage.Name.isEmpty() == true || FindOrNull(inoutRoster.Bodies, stage.Body) == nullptr ||
                FindOrNull(inoutRoster.Bodies, stage.Variant) == nullptr)
            {
                fail(QStringLiteral("%1 needs a name, and a “body” and “variant” from “bodies”").arg(where));
            }
            inoutRoster.Stages.append(stage);
        }
    }

    void readStyles(const QJsonArray& entries, Roster& inoutRoster)
    {
        if (entries.isEmpty() == true || static_cast<usize>(entries.size()) > MAX_HUMAN_STYLES)
        {
            fail(QStringLiteral("“styles” needs 1 to %1 entries").arg(MAX_HUMAN_STYLES));
            return;
        }
        for (const QJsonValue entry : entries)
        {
            const QJsonObject record = entry.toObject();
            RosterStyle style;
            style.Id = readId(record, QStringLiteral("styles"), inoutRoster.Styles);
            const QString fallbackName = QStringLiteral("Style %1").arg(style.Id);
            style.Name = readText(record, "name"_L1, fallbackName, fallbackName);
            const QString where = QStringLiteral("style “%1”").arg(style.Name);
            checkFields(record,
                        where,
                        {"id"_L1,
                         "name"_L1,
                         "weight"_L1,
                         "quota"_L1,
                         "minimumStature"_L1,
                         "maximumStature"_L1,
                         "appearances"_L1});
            style.Weight =
                static_cast<uint16>(readNumber(record, "weight"_L1, where, 1, std::numeric_limits<uint16>::max()));
            style.HasQuota = record.contains("quota"_L1);
            style.Quota = readNumber(record, "quota"_L1, where, 0);
            style.MinimumStature = readStature(record, "minimumStature"_L1, where);
            style.MaximumStature = readStature(record, "maximumStature"_L1, where);
            if (style.Weight == 0 || (style.MaximumStature != 0 && style.MaximumStature < style.MinimumStature))
            {
                fail(QStringLiteral("%1 needs a “weight” above 0 and a “maximumStature” above its “minimumStature”")
                         .arg(where));
            }
            style.Appearances =
                readFiles(record.value("appearances"_L1), QStringLiteral("appearances of %1").arg(style.Name));
            inoutRoster.Styles.append(style);
        }
    }

    void readPeople(const QJsonArray& entries, Roster& inoutRoster)
    {
        if (entries.isEmpty() == true || static_cast<usize>(entries.size()) > MAX_HUMAN_PEOPLE)
        {
            fail(QStringLiteral("“people” needs 1 to %1 entries").arg(MAX_HUMAN_PEOPLE));
            return;
        }
        for (const QJsonValue entry : entries)
        {
            const QJsonObject record = entry.toObject();
            RosterPerson person;
            person.Name = record.value("name"_L1).toString();
            const QString where = person.Name.isEmpty() == true ? QStringLiteral("a person without a name")
                                                                : QStringLiteral("person “%1”").arg(person.Name);
            checkFields(record, where, {"id"_L1, "name"_L1, "body"_L1, "stage"_L1, "face"_L1, "style"_L1, "reroll"_L1});
            person.Id = readIdentity(record, "id"_L1, where, 1);
            person.Body = readNumber(record, "body"_L1, where, 0);
            person.Face = readNumber(record, "face"_L1, where, 0);
            person.Style = readNumber(record, "style"_L1, where, 0);
            person.Reroll = readNumber(record, "reroll"_L1, where, 0);
            person.Stage = readText(record, "stage"_L1, where, QString());
            checkPerson(person, where, inoutRoster);
            inoutRoster.People.append(person);
        }
    }

    void checkPerson(const RosterPerson& person, const QString& where, const Roster& roster)
    {
        if (person.Name.isEmpty() == true)
        {
            fail(QStringLiteral("%1 has the id %2. Give it a “name”").arg(where).arg(person.Id));
        }
        if (FindOrNull(roster.Bodies, person.Body) == nullptr)
        {
            fail(QStringLiteral("%1 has the body %2, which “bodies” does not list").arg(where).arg(person.Body));
        }
        if (person.Face != 0 && FindOrNull(roster.Faces, person.Face) == nullptr)
        {
            fail(QStringLiteral("%1 has the face %2, which “faces” does not list").arg(where).arg(person.Face));
        }
        if (person.Style != 0 && FindOrNull(roster.Styles, person.Style) == nullptr)
        {
            fail(QStringLiteral("%1 has the style %2, which “styles” does not list").arg(where).arg(person.Style));
        }
        bool hasStage = person.Stage.isEmpty();
        for (const RosterStage& stage : roster.Stages)
        {
            hasStage = hasStage == true || (stage.Body == person.Body && stage.Name == person.Stage);
        }
        if (hasStage == false)
        {
            fail(QStringLiteral("%1 has the stage “%2”, which “stages” does not give to the body %3")
                     .arg(where, person.Stage)
                     .arg(person.Body));
        }
        for (const RosterPerson& other : roster.People)
        {
            if (other.Id == person.Id)
            {
                fail(QStringLiteral("%1 has the id of “%2”").arg(where, other.Name));
            }
        }
    }

    QString mProblem;
};

bool ReadRoster(const QString& projectRoot,
                const QString& folder,
                const QString& file,
                Roster& outRoster,
                QString& outProblem)
{
    const QString path = GetHumanFilePath(folder, file);
    QByteArray bytes;
    if (ReadProjectAsset(projectRoot, path, bytes, outProblem, MAX_ROSTER_BYTES) == false)
    {
        return false;
    }
    if (RosterReader().Read(bytes, outRoster, outProblem) == false)
    {
        outProblem = QStringLiteral("%1 cannot be used: %2.").arg(path, outProblem);
        return false;
    }
    return true;
}

bool ReadRecipes(const QString& projectRoot,
                 const QString& folder,
                 usize maximumBytes,
                 const HumanWorker::IsWanted& isWanted,
                 QVector<RosterFile>& inoutFiles,
                 QString& outError)
{
    for (RosterFile& file : inoutFiles)
    {
        if (isWanted() == false)
        {
            return false;
        }
        if (ReadProjectAsset(projectRoot,
                             GetHumanFilePath(folder, file.File),
                             file.Recipe,
                             outError,
                             static_cast<int64>(maximumBytes)) == false)
        {
            return false;
        }
    }
    return true;
}

QVector<HumanPreset> BorrowPresets(const QVector<RosterFile>& files)
{
    QVector<HumanPreset> presets;
    for (const RosterFile& file : files)
    {
        presets.append({file.Id, BorrowBytes(file.Recipe)});
    }
    return presets;
}

template <typename Record>
BorrowedView<const Record> Borrow(const QVector<Record>& records)
{
    return {records.constData(), static_cast<usize>(records.size())};
}

bool SetId(const QString& text, content::ResourceId& outId)
{
    const QByteArray bytes = text.toUtf8();
    return outId.Set({bytes.constData(), static_cast<usize>(bytes.size())});
}

QString GetPersonName(const Roster& roster, uint64 id)
{
    for (const RosterPerson& person : roster.People)
    {
        if (person.Id == id)
        {
            return person.Name;
        }
    }
    return QString::number(id);
}

QString DescribePopulationReport(const Roster& roster, GenerationStatus status, const HumanPopulationReport& report)
{
    if (report.Detail.Issue != HumanAppearanceIssue::None)
    {
        return QStringLiteral("%1 cannot be made. %2")
            .arg(GetPersonName(roster, report.Person), DescribeHumanAppearanceReport(report.Detail));
    }
    const RosterStyle* styleOrNull = FindOrNull(roster.Styles, report.Style);
    if (status == GenerationStatus::ConstraintFailed && report.Person != 0)
    {
        return styleOrNull == nullptr
                   ? QStringLiteral("No style fits the height of %1. Widen the stature limits of a style.")
                         .arg(GetPersonName(roster, report.Person))
                   : QStringLiteral("“%1” does not fit the height of %2. Widen its stature limits, or give %2 another "
                                    "style.")
                         .arg(styleOrNull->Name, GetPersonName(roster, report.Person));
    }
    if (status == GenerationStatus::ConstraintFailed && styleOrNull != nullptr)
    {
        return report.Available == styleOrNull->Quota
                   ? QStringLiteral("%1 people must have “%2”, and its quota is %3. Raise the quota, or give one of "
                                    "them another style.")
                         .arg(report.Required)
                         .arg(styleOrNull->Name)
                         .arg(report.Available)
                   : QStringLiteral("“%1” has a quota of %2, and only %3 people can have it. Lower the quota or widen "
                                    "its stature limits.")
                         .arg(styleOrNull->Name)
                         .arg(report.Required)
                         .arg(report.Available);
    }
    if (status == GenerationStatus::ConstraintFailed)
    {
        return QStringLiteral("The styles need %1 people where %2 can be placed. Change their quotas, or leave one "
                              "style without a quota.")
            .arg(report.Required)
            .arg(report.Available);
    }
    if (status == GenerationStatus::SearchExhausted)
    {
        return QStringLiteral("No assignment of styles was found in %1 tries. Fix the style of some people, or relax "
                              "the quotas and stature limits.")
            .arg(report.Attempts);
    }
    return status == GenerationStatus::InvalidInput
               ? QStringLiteral("An entry is not valid. Use lower-case letters, digits and hyphens for stage names.")
               : QStringLiteral("There was not enough memory. Use fewer people, then try again.");
}

/// The roster's own inputs of the population cook. Views into the roster and the files, which must outlive it.
struct RosterPlan final
{
    HumanPopulationPlan Plan;
    QVector<HumanMapInput> Maps;
    QVector<HumanPreset> Bodies;
    QVector<HumanPreset> Faces;
    QVector<HumanAdultStage> Stages;
    QVector<QVector<HumanPreset>> Cosmetics;
    QVector<HumanStyle> Styles;
    QVector<HumanPersonRecipe> People;

    [[nodiscard]] bool Fill(const Roster& roster, const HumanShapeFiles& shape, const HumanSurfaceFiles& surface)
    {
        Maps = BorrowHumanMaps(surface.Maps);
        Bodies = BorrowPresets(roster.Bodies);
        Faces = BorrowPresets(roster.Faces);
        bool isStored = true;
        for (const RosterStage& source : roster.Stages)
        {
            HumanAdultStage stage;
            isStored = isStored == true && SetId(source.Name, stage.Name) == true;
            stage.Baseline = source.Body;
            stage.Variant = source.Variant;
            Stages.append(stage);
        }
        for (const RosterStyle& source : roster.Styles)
        {
            Cosmetics.append(BorrowPresets(source.Appearances));
        }
        for (qsizetype i = 0; i < roster.Styles.size(); ++i)
        {
            const RosterStyle& source = roster.Styles[i];
            Styles.append({source.Id,
                           source.Weight,
                           source.HasQuota,
                           source.Quota,
                           source.MinimumStature,
                           source.MaximumStature,
                           Borrow(Cosmetics[i])});
        }
        for (const RosterPerson& source : roster.People)
        {
            HumanPersonRecipe person{source.Id, source.Body, source.Face, source.Style, source.Reroll, {}};
            isStored = isStored == true && SetId(source.Stage, person.Stage) == true;
            People.append(person);
        }
        Plan.Seed = roster.Seed;
        Plan.Revision = roster.Revision;
        Plan.Family.Face = shape.Borrow();
        Plan.Family.Surface = BorrowBytes(surface.Surface);
        Plan.Family.SurfaceMesh = BorrowBytes(surface.SurfaceMesh);
        Plan.Family.Maps = Borrow(Maps);
        Plan.Bodies = Borrow(Bodies);
        Plan.Faces = Borrow(Faces);
        Plan.Stages = Borrow(Stages);
        Plan.Styles = Borrow(Styles);
        return isStored;
    }
};
} // namespace

QList<HumanRosterMember> ListHumanRosterMembers(const QString& projectRoot, const QString& folder, QString& outProblem)
{
    QList<HumanRosterMember> members;
    outProblem.clear();
    for (const QString& file : ListHumanFiles(projectRoot, folder, QStringLiteral("rosters")))
    {
        Roster roster;
        QString problem;
        if (ReadRoster(projectRoot, folder, file, roster, problem) == false)
        {
            outProblem = outProblem.isEmpty() == true ? problem : outProblem;
            continue;
        }
        for (const RosterPerson& person : roster.People)
        {
            members.append({file, QString::number(person.Id), person.Name});
        }
    }
    return members;
}

HumanRosterResult CookHumanRoster(const QString& projectRoot,
                                  const QString& folder,
                                  const QString& file,
                                  const HumanWorker::IsWanted& isWanted)
{
    HumanRosterResult result;
    Roster roster;
    HumanShapeFiles shape;
    HumanSurfaceFiles surface;
    if (ReadRoster(projectRoot, folder, file, roster, result.Problem) == false ||
        ReadHumanFamilyFiles(projectRoot, folder, true, shape, result.Problem) == false ||
        ReadHumanSurfaceFiles(projectRoot, folder, surface, result.Problem) == false ||
        ReadRecipes(projectRoot, folder, MAX_HUMAN_RECIPE_BYTES, isWanted, roster.Bodies, result.Problem) == false ||
        ReadRecipes(projectRoot, folder, MAX_HUMAN_FACE_RECIPE_BYTES, isWanted, roster.Faces, result.Problem) == false)
    {
        return result;
    }
    for (RosterStyle& style : roster.Styles)
    {
        if (ReadRecipes(projectRoot, folder, MAX_HUMAN_APPEARANCE_BYTES, isWanted, style.Appearances, result.Problem) ==
            false)
        {
            return result;
        }
    }
    RosterPlan plan;
    HumanPopulation population;
    HumanPopulationReport report;
    MemoryGenerationCacheStore store{ROSTER_CACHE_LIMITS};
    GenerationTrace trace{TRACE_CAPACITY};
    // The callback only reads the predicate; the C signature has no const context.
    HumanWorker::IsWanted wanted = isWanted;
    const GenerationCancellation cancellation{
        [](void* contextOrNull) noexcept {
            return (*static_cast<const HumanWorker::IsWanted*>(contextOrNull))() == false;
        },
        &wanted};
    const GenerationStatus status =
        plan.Fill(roster, shape, surface) == true
            ? TryCookHumanPopulation(plan.Plan, Borrow(plan.People), store, trace, population, report, cancellation)
            : GenerationStatus::InvalidInput;
    if (status == GenerationStatus::Cancelled)
    {
        return result;
    }
    if (status != GenerationStatus::Success)
    {
        result.Problem = QStringLiteral("%1 has no result. %2")
                             .arg(GetHumanFilePath(folder, file), DescribePopulationReport(roster, status, report));
        return result;
    }
    for (const HumanResident& resident : population.People)
    {
        const RosterStyle* styleOrNull = FindOrNull(roster.Styles, resident.Style);
        const RosterFile* bodyOrNull = FindOrNull(roster.Bodies, resident.Body);
        const RosterFile* faceOrNull = FindOrNull(roster.Faces, resident.Face);
        const RosterFile* appearanceOrNull =
            styleOrNull == nullptr ? nullptr : FindOrNull(styleOrNull->Appearances, resident.Cosmetic);
        LUDUS_ASSERT(bodyOrNull != nullptr && faceOrNull != nullptr && appearanceOrNull != nullptr);
        result.People.append({{file, QString::number(resident.Recipe.Id), GetPersonName(roster, resident.Recipe.Id)},
                              bodyOrNull->File,
                              faceOrNull->File,
                              appearanceOrNull->File});
    }
    return result;
}

HumanProposal ProposeHumanMember(const HumanRecipe& current, const HumanRosterChoice& choice)
{
    HumanProposal proposal;
    HumanRecipe person = current;
    person.Build = choice.Build;
    person.BuildChanges.clear();
    person.Face = choice.Face;
    person.FaceChanges.clear();
    person.Appearance = choice.Appearance;
    person.Roster = choice.Member.Roster;
    person.RosterPerson = choice.Member.Person;
    proposal.Recipe = person;
    if (current.IsFaceLocked == false || (current.Face == person.Face && current.FaceChanges.isEmpty() == true))
    {
        return proposal;
    }
    proposal.Problem = QStringLiteral("%1 has another face, and this human's face is locked.").arg(choice.Member.Name);
    HumanRecipe keepFace = person;
    keepFace.Face = current.Face;
    keepFace.FaceChanges = current.FaceChanges;
    proposal.Repairs.append({QStringLiteral("Keep the Locked Face"), keepFace});
    HumanRecipe unlocked = person;
    unlocked.IsFaceLocked = false;
    proposal.Repairs.append({QStringLiteral("Unlock and Use the Face of %1").arg(choice.Member.Name), unlocked});
    return proposal;
}
} // namespace ludus::editor
