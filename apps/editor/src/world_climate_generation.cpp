// Generated World climates: reads profiles for the EG5 engine generator, merges its records with the
// author's and explains where every value comes from. The generator owns the climate rules; this file owns the JSON
// spelling and the ownership of records. See docs/modules/gameplay/weather.md#generate-a-seasonal-climate.
#include "internal/world_climate_generation.h"

#include "internal/world_climate.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QStringList>

#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace math = foundation::math;
namespace procedural = content::procedural;
namespace weather = content::weather;
namespace format = content::weather_format;
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

/// Half extent of a new climate's domain in metres, as for a hand-made climate.
constexpr float64 NEW_DOMAIN_HALF_EXTENT_METRES = 1000;
/// Steps per metre of the coordinates the Environment panel edits.
constexpr float64 COORDINATE_STEPS_PER_METRE = 100;
constexpr float64 MAX_UINT32_VALUE = 4294967295.0;
constexpr int TEMPERATURE_DECIMALS = 2;
constexpr int EXPOSURE_DECIMALS = 3;
constexpr int DIGEST_TEXT_CHARACTERS = 16;
constexpr float64 PERCENT = 100;
constexpr QLatin1StringView PRESETS{"presets"};
constexpr QLatin1StringView SCHEDULES{"schedules"};
constexpr QLatin1StringView REGIONS{"regions"};
constexpr qsizetype BOUNDS_EDGE_COUNT = 4;
/// Presets, schedules and regions.
constexpr usize RECORD_LIST_COUNT = 3;
constexpr QLatin1StringView BASELINE{"baseline"};
constexpr QLatin1StringView DEFAULT_SCHEDULE{"defaultSchedule"};

bool Fail(QString& outError, const QString& message)
{
    outError = message;
    return false;
}

QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

/// Message and repair of an engine failure as one paragraph.
QString JoinFailure(const content::MessageText& message, const content::MessageText& repair)
{
    return QStringLiteral("%1 %2").arg(ToText(message.View()), ToText(repair.View()));
}

bool TryReadProfile(const QByteArray& bytes, procedural::ClimateProfile& outProfile, QString& outError)
{
    procedural::ClimateProfileFailure failure{};
    if (procedural::TryReadClimateProfile({bytes.constData(), static_cast<usize>(bytes.size())}, outProfile, failure) ==
        procedural::ClimateProfileStatus::Success)
    {
        return true;
    }
    const QString property = ToText(failure.Property.GetView());
    return Fail(outError,
                QStringLiteral("The climate profile cannot be used%1. %2")
                    .arg(property.isEmpty() == true ? QString{} : QStringLiteral(" (%1)").arg(property),
                         JoinFailure(failure.Message, failure.Repair)));
}

bool TryReadProfile(const QJsonObject& source, procedural::ClimateProfile& outProfile, QString& outError)
{
    return TryReadProfile(QJsonDocument(source).toJson(QJsonDocument::Compact), outProfile, outError);
}

QJsonObject WriteBounds(const weather::WeatherBoundsMetres& bounds)
{
    return {
        {"minimumX"_L1, bounds.MinimumX},
        {"minimumZ"_L1, bounds.MinimumZ},
        {"maximumX"_L1, bounds.MaximumX},
        {"maximumZ"_L1, bounds.MaximumZ},
    };
}

bool TryReadNumber(const QJsonObject& object, QLatin1StringView key, float64& outValue)
{
    const QJsonValue value = object.value(key);
    if (value.isDouble() == false || math::IsFinite(value.toDouble()) == false)
    {
        return false;
    }
    outValue = value.toDouble();
    return true;
}

bool TryReadCount(const QJsonObject& object, QLatin1StringView key, uint32& outValue)
{
    float64 value = 0;
    if (TryReadNumber(object, key, value) == false || value < 0 || value > MAX_UINT32_VALUE ||
        math::Floor(value) != value)
    {
        return false;
    }
    outValue = static_cast<uint32>(value);
    return true;
}

bool TryReadBounds(const QJsonValue& value, weather::WeatherBoundsMetres& outBounds)
{
    const QJsonObject bounds = value.toObject();
    return bounds.size() == BOUNDS_EDGE_COUNT && TryReadNumber(bounds, "minimumX"_L1, outBounds.MinimumX) == true &&
           TryReadNumber(bounds, "minimumZ"_L1, outBounds.MinimumZ) == true &&
           TryReadNumber(bounds, "maximumX"_L1, outBounds.MaximumX) == true &&
           TryReadNumber(bounds, "maximumZ"_L1, outBounds.MaximumZ) == true;
}

/// Copy a name into a bounded label, keeping whole characters.
void SetLabel(const QString& name, procedural::ClimateLabelText& outLabel)
{
    const QByteArray bytes = name.toUtf8();
    foundation::Utf8View view;
    usize errorOffset = 0;
    bool isTruncated = false;
    if (foundation::ValidateUtf8({bytes.constData(), static_cast<usize>(bytes.size())}, view, errorOffset) ==
        foundation::StringStatus::Ok)
    {
        outLabel.AssignTruncatedUtf8(view, isTruncated);
    }
}

QJsonObject WriteZone(const procedural::ClimateZone& zone)
{
    return {
        {"key"_L1, static_cast<qint64>(zone.Key)},
        {"name"_L1, ToText(zone.Name.GetView())},
        {"bounds"_L1, WriteBounds(zone.BoundsWorld)},
        {"feather"_L1, zone.FeatherMetres},
        {"height"_L1, zone.HeightMetres},
        {"exposure"_L1, zone.ExposureDeparture},
        {"hasTerrain"_L1, zone.HasTerrainEvidence},
    };
}

bool TryReadZone(const QJsonValue& value, procedural::ClimateZone& outZone)
{
    constexpr qsizetype ZONE_MEMBERS = 7;
    const QJsonObject zone = value.toObject();
    if (zone.size() != ZONE_MEMBERS || TryReadCount(zone, "key"_L1, outZone.Key) == false ||
        zone.value("name"_L1).isString() == false || zone.value("hasTerrain"_L1).isBool() == false ||
        TryReadBounds(zone.value("bounds"_L1), outZone.BoundsWorld) == false ||
        TryReadNumber(zone, "feather"_L1, outZone.FeatherMetres) == false ||
        TryReadNumber(zone, "height"_L1, outZone.HeightMetres) == false ||
        TryReadNumber(zone, "exposure"_L1, outZone.ExposureDeparture) == false)
    {
        return false;
    }
    SetLabel(zone.value("name"_L1).toString(), outZone.Name);
    outZone.HasTerrainEvidence = zone.value("hasTerrain"_L1).toBool();
    return true;
}

/// The stored inputs of one generation, enough to repeat it without the World's terrain.
struct StoredGeneration final
{
    procedural::ClimateProfile Profile{};
    procedural::ClimateZones Zones;
    procedural::ClimateGenerationParameters Parameters{};
};

bool TryReadStoredGeneration(const QJsonObject& generation, StoredGeneration& outStored, QString& outError)
{
    StoredGeneration stored;
    if (TryReadProfile(generation.value("profile"_L1).toObject(), stored.Profile, outError) == false)
    {
        return false;
    }
    stored.Parameters.TicksPerSecond = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
    if (TryReadCount(generation, "startSeason"_L1, stored.Parameters.StartSeason) == false ||
        TryReadCount(generation, "seasonTicks"_L1, stored.Parameters.SeasonTicks) == false ||
        TryReadCount(generation, "blendTicks"_L1, stored.Parameters.BlendTicks) == false ||
        TryReadBounds(generation.value("domain"_L1), stored.Parameters.DomainWorld) == false)
    {
        return Fail(outError, QStringLiteral("it needs whole season and transition ticks and a domain"));
    }
    for (const QJsonValue value : generation.value("zones"_L1).toArray())
    {
        procedural::ClimateZone zone{};
        if (TryReadZone(value, zone) == false || stored.Zones.TryAdd(zone) == false)
        {
            return Fail(outError, QStringLiteral("a zone is incomplete or the climate has too many zones"));
        }
    }
    outStored = foundation::Move(stored);
    return true;
}

QJsonObject WritePreset(const procedural::GeneratedClimatePreset& preset)
{
    const weather::WeatherPresetSource& source = preset.Source;
    return {
        {"id"_L1, static_cast<qint64>(source.Id)},
        {"revision"_L1, 1},
        {"name"_L1, ToText(preset.Name.GetView())},
        {"temperature"_L1, source.TemperatureCelsius},
        {"humidity"_L1, source.RelativeHumidity},
        {"groundWind"_L1, QJsonArray{source.GroundWindWorld.X, source.GroundWindWorld.Y, source.GroundWindWorld.Z}},
        {"cloudWind"_L1, QJsonArray{source.CloudWindWorld.X, source.CloudWindWorld.Y, source.CloudWindWorld.Z}},
        {"cloudCoverage"_L1, source.CloudCoverage},
        {"cloudType"_L1, source.CloudType},
        {"cloudDensity"_L1, source.CloudDensityScale},
        {"fogExtinction"_L1, source.FogExtinctionPerMetre},
        {"fogScaleHeight"_L1, source.FogScaleHeightMetres},
        {"precipitation"_L1, source.PrecipitationMillimetresPerHour},
    };
}

/// The generated records in the spelling of the climate member.
QJsonObject WriteBaseline(const procedural::GeneratedClimate& generated)
{
    QJsonArray presets;
    for (const procedural::GeneratedClimatePreset& preset : generated.Presets)
    {
        presets.append(WritePreset(preset));
    }
    QJsonArray schedules;
    for (const procedural::GeneratedClimateSchedule& schedule : generated.Schedules)
    {
        QJsonArray entries;
        for (uint32 i = 0; i < schedule.EntryCount; ++i)
        {
            const weather::WeatherScheduleEntrySource& entry = generated.Entries[schedule.FirstEntry + i];
            entries.append(QJsonObject{
                {"preset"_L1, static_cast<qint64>(entry.PresetId)},
                {"hold"_L1, static_cast<qint64>(entry.HoldTicks)},
                {"blend"_L1, static_cast<qint64>(entry.BlendTicks)},
            });
        }
        schedules.append(QJsonObject{
            {"id"_L1, static_cast<qint64>(schedule.Id)},
            {"name"_L1, ToText(schedule.Name.GetView())},
            {"loopStart"_L1, 0},
            {"entries"_L1, entries},
        });
    }
    QJsonArray regions;
    for (const procedural::GeneratedClimateRegion& region : generated.Regions)
    {
        regions.append(QJsonObject{
            {"id"_L1, static_cast<qint64>(region.Source.Id)},
            {"name"_L1, ToText(region.Name.GetView())},
            {"priority"_L1, region.Source.Priority},
            {"schedule"_L1, static_cast<qint64>(region.Source.ScheduleId)},
            {"bounds"_L1, WriteBounds(region.Source.BoundsWorld)},
            {"feather"_L1, region.Source.FeatherMetres},
        });
    }
    return {
        {DEFAULT_SCHEDULE, static_cast<qint64>(generated.DefaultScheduleId)},
        {PRESETS, presets},
        {SCHEDULES, schedules},
        {REGIONS, regions},
    };
}

qint64 GetId(const QJsonValue& record)
{
    return record.toObject().value("id"_L1).toInteger();
}

QHash<qint64, QJsonObject> IndexRecords(const QJsonArray& records)
{
    QHash<qint64, QJsonObject> index;
    for (const QJsonValue record : records)
    {
        index.insert(GetId(record), record.toObject());
    }
    return index;
}

/// Whether two records carry the same authored values. Revisions follow the values, so they do not count.
bool AreRecordsEqual(QJsonObject left, QJsonObject right)
{
    left.remove("revision"_L1);
    right.remove("revision"_L1);
    return left == right;
}

/// The generated record with the revision that the current record has reached; ReviseWorldClimate raises it when the
/// values change.
QJsonObject UpdateRecord(const QJsonObject& current, QJsonObject generated)
{
    if (current.contains("revision"_L1) == true)
    {
        generated.insert("revision"_L1, current.value("revision"_L1));
    }
    return generated;
}

QJsonObject GetBaseline(const QJsonObject& climate)
{
    return climate.value(CLIMATE_GENERATION).toObject().value(BASELINE).toObject();
}

/// Merge one record list. A record that equals its old generated value takes the new one or goes away with it; every
/// other record stays. A generated record that the author removed returns only on request or when something refers to
/// it.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the current list, then its baselines from old to new.
QJsonArray MergeRecords(const QJsonArray& current,
                        const QJsonArray& oldBaseline,
                        const QJsonArray& newBaseline,
                        const QSet<qint64>& referencedIds,
                        bool shouldRestoreRemoved)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const QHash<qint64, QJsonObject> previous = IndexRecords(oldBaseline);
    const QHash<qint64, QJsonObject> next = IndexRecords(newBaseline);
    QSet<qint64> present;
    QJsonArray merged;
    for (const QJsonValue value : current)
    {
        const qint64 id = GetId(value);
        present.insert(id);
        const bool isFollowing =
            previous.contains(id) == true && AreRecordsEqual(previous.value(id), value.toObject()) == true;
        if (isFollowing == true && next.contains(id) == true)
        {
            merged.append(UpdateRecord(value.toObject(), next.value(id)));
        }
        else if (isFollowing == false || referencedIds.contains(id) == true)
        {
            merged.append(value);
        }
    }
    for (const QJsonValue value : newBaseline)
    {
        const qint64 id = GetId(value);
        const bool wasRemoved = shouldRestoreRemoved == false && previous.contains(id) == true;
        if (present.contains(id) == false && (wasRemoved == false || referencedIds.contains(id) == true))
        {
            merged.append(value);
        }
    }
    return merged;
}

/// Regions the author changed, so their area stays and only the terrain below it is measured again.
QList<procedural::ClimateZone> FindPinnedZones(const QJsonObject& climate)
{
    QList<procedural::ClimateZone> zones;
    for (const QJsonValue value : climate.value(REGIONS).toArray())
    {
        const QJsonObject region = value.toObject();
        const qint64 id = GetId(region);
        const qint64 key = id - static_cast<qint64>(procedural::FIRST_GENERATED_CLIMATE_ID);
        procedural::ClimateZone zone{};
        if (key > 0 && key < static_cast<qint64>(procedural::MAX_CLIMATE_ZONES) &&
            GetWorldClimateOwnership(climate, REGIONS, id) == WorldClimateOwnership::Override &&
            TryReadBounds(region.value("bounds"_L1), zone.BoundsWorld) == true)
        {
            zone.Key = static_cast<uint32>(key);
            zone.FeatherMetres = region.value("feather"_L1).toDouble();
            SetLabel(region.value("name"_L1).toString(), zone.Name);
            zones.append(zone);
        }
    }
    return zones;
}

/// A pinned zone generates the author's own region. Keep the earlier generated region as its baseline, so the region
/// stays an override and can still be restored.
QJsonObject KeepPinnedBaseline(QJsonObject baseline,
                               const QJsonObject& oldBaseline,
                               const QList<procedural::ClimateZone>& pinnedZones)
{
    const QHash<qint64, QJsonObject> previous = IndexRecords(oldBaseline.value(REGIONS).toArray());
    QJsonArray regions = baseline.value(REGIONS).toArray();
    for (qsizetype i = 0; i < regions.size(); ++i)
    {
        const qint64 id = GetId(regions[i]);
        for (const procedural::ClimateZone& zone : pinnedZones)
        {
            if (static_cast<qint64>(procedural::GetGeneratedClimateZoneId(zone.Key)) == id)
            {
                regions[i] = previous.value(id);
            }
        }
    }
    baseline.insert(REGIONS, regions);
    return baseline;
}

/// Domain of a new climate: the size of a hand-made one, extended over the terrain.
weather::WeatherBoundsMetres MakeNewDomain(const procedural::EnvironmentFieldSet& fields)
{
    weather::WeatherBoundsMetres domain
    {
        .MinimumX = -NEW_DOMAIN_HALF_EXTENT_METRES,
        .MinimumZ = -NEW_DOMAIN_HALF_EXTENT_METRES,
        .MaximumX = NEW_DOMAIN_HALF_EXTENT_METRES,
        .MaximumZ = NEW_DOMAIN_HALF_EXTENT_METRES,
    };
    if (fields.HasTerrain() == true)
    {
        const procedural::EnvironmentFieldExtent& extent =
            fields.GetDescriptor(procedural::EnvironmentFieldChannel::Elevation).Extent;
        const auto roundDown = [](float64 value) {
            return math::Floor(value * COORDINATE_STEPS_PER_METRE) / COORDINATE_STEPS_PER_METRE;
        };
        domain.MinimumX = math::Min(domain.MinimumX, roundDown(extent.MinimumXMetres));
        domain.MinimumZ = math::Min(domain.MinimumZ, roundDown(extent.MinimumZMetres));
        domain.MaximumX = math::Max(domain.MaximumX, -roundDown(-extent.MaximumXMetres));
        domain.MaximumZ = math::Max(domain.MaximumZ, -roundDown(-extent.MaximumZMetres));
    }
    return domain;
}

/// References that the merged schedules or regions hold.
QSet<qint64> CollectReferences(const QJsonArray& regions, const QJsonValue& defaultSchedule)
{
    QSet<qint64> ids{defaultSchedule.toInteger()};
    for (const QJsonValue region : regions)
    {
        ids.insert(region.toObject().value("schedule"_L1).toInteger());
    }
    return ids;
}

QSet<qint64> CollectPresetReferences(const QJsonArray& schedules)
{
    QSet<qint64> ids;
    for (const QJsonValue schedule : schedules)
    {
        for (const QJsonValue entry : schedule.toObject().value("entries"_L1).toArray())
        {
            ids.insert(entry.toObject().value("preset"_L1).toInteger());
        }
    }
    return ids;
}

/// Report a merged climate that holds too many records, with the author's share of them.
bool CheckMergedCounts(const QJsonObject& climate, QString& outError)
{
    struct ListLimit final
    {
        QLatin1StringView List;
        uint32 Limit;
    };
    const foundation::StaticArray<ListLimit, RECORD_LIST_COUNT> limits = {
        ListLimit{PRESETS, format::MAX_WEATHER_PRESETS},
        ListLimit{SCHEDULES, format::MAX_WEATHER_SCHEDULES},
        ListLimit{REGIONS, format::MAX_WEATHER_REGIONS},
    };
    for (const ListLimit& item : limits)
    {
        const QJsonArray records = climate.value(item.List).toArray();
        const qsizetype excess = records.size() - static_cast<qsizetype>(item.Limit);
        if (excess <= 0)
        {
            continue;
        }
        qsizetype authored = 0;
        for (const QJsonValue record : records)
        {
            const WorldClimateOwnership owner = GetWorldClimateOwnership(climate, item.List, GetId(record));
            authored += owner == WorldClimateOwnership::Author ? 1 : 0;
        }
        return Fail(
            outError,
            QStringLiteral("Generation needs %1 %2 beside the %3 of your own, and a climate holds %4. Remove at "
                           "least %5 of your %2, or lower the region limit.")
                .arg(records.size() - authored)
                .arg(item.List)
                .arg(authored)
                .arg(item.Limit)
                .arg(excess));
    }
    return true;
}

/// "1 region", "2 regions".
QString FormatCount(usize count, const QString& noun)
{
    return QStringLiteral("%1 %2%3").arg(count).arg(noun, count == 1 ? QString{} : QStringLiteral("s"));
}

/// Count of records an author changed.
qsizetype CountOverrides(const QJsonObject& climate)
{
    qsizetype count = 0;
    for (const QLatin1StringView list : {PRESETS, SCHEDULES, REGIONS})
    {
        for (const QJsonValue record : climate.value(list).toArray())
        {
            count += GetWorldClimateOwnership(climate, list, GetId(record)) == WorldClimateOwnership::Override ? 1 : 0;
        }
    }
    return count;
}

QString FormatSigned(float64 value, int decimals = TEMPERATURE_DECIMALS)
{
    return QStringLiteral("%1%2").arg(value < 0 ? QStringLiteral("−") : QStringLiteral("+"),
                                      QString::number(math::Abs(value), 'f', decimals));
}

/// One sentence on the terrain behind a zone.
QString DescribeZone(const procedural::ClimateZone& zone)
{
    const QString name = ToText(zone.Name.GetView());
    if (zone.HasTerrainEvidence == false)
    {
        return QStringLiteral("%1: no terrain samples, so the profile's reference height applies").arg(name);
    }
    return QStringLiteral("%1: mean height %2 m, exposure %3 from flat ground")
        .arg(name, QString::number(zone.HeightMetres, 'f', 1), FormatSigned(zone.ExposureDeparture, EXPOSURE_DECIMALS));
}

/// Repeat the stored generation; false when the climate has none or its generator changed.
bool TryRepeatGeneration(const QJsonObject& climate,
                         StoredGeneration& outStored,
                         procedural::GeneratedClimate& outGenerated)
{
    const QJsonObject generation = climate.value(CLIMATE_GENERATION).toObject();
    QString error;
    procedural::ClimateGenerationFailure failure{};
    return generation.isEmpty() == false && TryReadStoredGeneration(generation, outStored, error) == true &&
           procedural::TryGenerateClimate(outStored.Profile,
                                          outStored.Zones,
                                          outStored.Parameters,
                                          outGenerated,
                                          failure) == procedural::ClimateGenerationStatus::Success;
}
} // namespace

QList<WorldClimateProfile> ListWorldClimateProfiles()
{
    QList<WorldClimateProfile> profiles;
    // Fixed order: temperate first, since it suits a World without a decided climate.
    for (const QLatin1StringView name : {"temperate_maritime"_L1, "cold_continental"_L1, "hot_desert"_L1})
    {
        QFile file(QStringLiteral(":/climate-profiles/%1.climateprofile.json").arg(name));
        WorldClimateProfile profile;
        QString error;
        const bool isRead = file.open(QIODevice::ReadOnly) == true &&
                            TryReadWorldClimateProfile(file.readAll(), profile, error) == true;
        LUDUS_ASSERT(isRead == true);
        if (isRead == true)
        {
            profiles.append(profile);
        }
    }
    return profiles;
}

bool TryReadWorldClimateProfile(const QByteArray& bytes, WorldClimateProfile& outProfile, QString& outError)
{
    procedural::ClimateProfile profile{};
    if (TryReadProfile(bytes, profile, outError) == false)
    {
        return false;
    }
    const QJsonDocument document = QJsonDocument::fromJson(bytes);
    if (document.isObject() == false)
    {
        return Fail(outError, QStringLiteral("The climate profile is not a JSON object. Choose a climate profile."));
    }
    outProfile = { .Name = ToText(profile.Name.GetView()), .Source = document.object() };
    return true;
}

QStringList ListClimateSeasons(const QJsonObject& profile)
{
    procedural::ClimateProfile parsed{};
    QString error;
    QStringList seasons;
    if (TryReadProfile(profile, parsed, error) == true)
    {
        for (const procedural::ClimateSeason& season : parsed.Seasons)
        {
            seasons.append(ToText(season.Name.GetView()));
        }
    }
    return seasons;
}

bool TryGenerateWorldClimate(
    const QJsonValue& climate,
    const WorldClimateRequest& request,
    const procedural::EnvironmentFieldSet& fields,
    QJsonObject& outClimate,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the error comes last, as in every Editor operation.
    QString& outSummary,
    QString& outError)
{
    procedural::ClimateProfile profile{};
    if (TryReadProfile(request.Profile, profile, outError) == false)
    {
        return false;
    }
    const QJsonObject current = climate.toObject();
    procedural::ClimateGenerationParameters parameters
    {
        .ClimateId = 1,
        .Revision = 1,
        .TicksPerSecond = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND,
        .DomainWorld = MakeNewDomain(fields),
        .StartSeason = request.StartSeason,
        .SeasonTicks = request.SeasonTicks,
        .BlendTicks = request.BlendTicks,
    };
    if (climate.isObject() == true && TryReadBounds(current.value("domain"_L1), parameters.DomainWorld) == false)
    {
        return Fail(outError, QStringLiteral("The climate has no usable domain. Enter its four edges, then generate."));
    }
    const QList<procedural::ClimateZone> pinned = FindPinnedZones(current);
    procedural::ClimateZones zones;
    procedural::ClimateGenerationFailure failure{};
    if (procedural::TryDeriveClimateZones(fields,
                                          profile,
                                          {
                                              .DomainWorld = parameters.DomainWorld,
                                              .MaximumRegions = request.MaximumRegions,
                                              .ContrastCelsius = request.ContrastCelsius,
                                          },
                                          {pinned.constData(), static_cast<usize>(pinned.size())},
                                          zones,
                                          failure) != procedural::ClimateGenerationStatus::Success)
    {
        return Fail(outError, JoinFailure(failure.Message, failure.Repair));
    }
    procedural::GeneratedClimate generated{};
    if (procedural::TryGenerateClimate(profile, zones, parameters, generated, failure) !=
        procedural::ClimateGenerationStatus::Success)
    {
        return Fail(outError, JoinFailure(failure.Message, failure.Repair));
    }

    const QJsonObject oldBaseline = GetBaseline(current);
    const QJsonObject baseline = KeepPinnedBaseline(WriteBaseline(generated), oldBaseline, pinned);
    const bool isDefaultKept =
        oldBaseline.isEmpty() == false && current.value(DEFAULT_SCHEDULE) != oldBaseline.value(DEFAULT_SCHEDULE);
    const QJsonValue defaultSchedule =
        isDefaultKept == true ? current.value(DEFAULT_SCHEDULE) : baseline.value(DEFAULT_SCHEDULE);
    const QJsonArray regions = MergeRecords(current.value(REGIONS).toArray(),
                                            oldBaseline.value(REGIONS).toArray(),
                                            baseline.value(REGIONS).toArray(),
                                            {},
                                            request.ShouldRestoreRemoved);
    const QJsonArray schedules = MergeRecords(current.value(SCHEDULES).toArray(),
                                              oldBaseline.value(SCHEDULES).toArray(),
                                              baseline.value(SCHEDULES).toArray(),
                                              CollectReferences(regions, defaultSchedule),
                                              request.ShouldRestoreRemoved);
    const QJsonArray presets = MergeRecords(current.value(PRESETS).toArray(),
                                            oldBaseline.value(PRESETS).toArray(),
                                            baseline.value(PRESETS).toArray(),
                                            CollectPresetReferences(schedules),
                                            request.ShouldRestoreRemoved);
    QJsonArray storedZones;
    for (const procedural::ClimateZone& zone : zones)
    {
        storedZones.append(WriteZone(zone));
    }
    QString digest;
    if (fields.HasTerrain() == true)
    {
        const procedural::GenerationDigest& key = fields.GetStaticCacheKey();
        digest = QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(key.Data),
                                                static_cast<qsizetype>(procedural::GENERATION_DIGEST_BYTES))
                                         .toHex());
    }
    const QJsonObject generation{
        {"version"_L1, CLIMATE_GENERATION_MEMBER_VERSION},
        {"generator"_L1, static_cast<qint64>(procedural::CLIMATE_GENERATION_VERSION)},
        {"profile"_L1, request.Profile},
        {"startSeason"_L1, static_cast<qint64>(request.StartSeason)},
        {"seasonTicks"_L1, static_cast<qint64>(request.SeasonTicks)},
        {"blendTicks"_L1, static_cast<qint64>(request.BlendTicks)},
        {"maximumRegions"_L1, static_cast<qint64>(request.MaximumRegions)},
        {"contrast"_L1, request.ContrastCelsius},
        {"terrain"_L1, request.Terrain.Key},
        {"terrainName"_L1, request.Terrain.Name},
        {"terrainDigest"_L1, digest},
        {"domain"_L1, WriteBounds(parameters.DomainWorld)},
        {"zones"_L1, storedZones},
        {BASELINE, baseline},
    };
    QJsonObject merged{
        {"version"_L1, WORLD_CLIMATE_EXTENDED_VERSION},
        {"id"_L1, current.value("id"_L1).toInteger(1)},
        {"revision"_L1, current.value("revision"_L1).toInteger(1)},
        {"domain"_L1, WriteBounds(parameters.DomainWorld)},
        {DEFAULT_SCHEDULE, defaultSchedule},
        {PRESETS, presets},
        {SCHEDULES, schedules},
        {REGIONS, regions},
        {CLIMATE_GENERATION, generation},
    };
    // The generator writes no wind, so gusts and wind sources stay the author's.
    if (current.contains(WORLD_CLIMATE_WIND) == true)
    {
        merged.insert(WORLD_CLIMATE_WIND, current.value(WORLD_CLIMATE_WIND));
    }
    foundation::Array<foundation::uint8> bytes;
    if (CheckMergedCounts(merged, outError) == false || TryCookWorldClimate(merged, bytes, outError) == false)
    {
        return false;
    }
    outClimate = merged;
    const qsizetype overrides = CountOverrides(merged);
    QStringList changes;
    if (overrides > 0)
    {
        changes.append(FormatCount(static_cast<usize>(overrides), u"edited record"_s));
    }
    if (isDefaultKept == true)
    {
        changes.append(QStringLiteral("the default schedule"));
    }
    const QString kept =
        changes.isEmpty() == true ? QString{} : QStringLiteral(" Kept your changes: %1.").arg(changes.join(" and "_L1));
    outSummary =
        QStringLiteral("Generated %1, %2 and %3 from “%4”, starting in %5.%6")
            .arg(FormatCount(generated.Presets.GetSize(), u"preset"_s),
                 FormatCount(generated.Schedules.GetSize(), u"schedule"_s),
                 FormatCount(generated.Regions.GetSize(), u"region"_s))
            .arg(ToText(profile.Name.GetView()), ToText(profile.Seasons[request.StartSeason].Name.GetView()), kept);
    return true;
}

bool ValidateWorldClimateGeneration(const QJsonValue& generation, QString& outError)
{
    const QJsonObject member = generation.toObject();
    const QSet<QString> fields{u"version"_s,
                               u"generator"_s,
                               u"profile"_s,
                               u"startSeason"_s,
                               u"seasonTicks"_s,
                               u"blendTicks"_s,
                               u"maximumRegions"_s,
                               u"contrast"_s,
                               u"terrain"_s,
                               u"terrainName"_s,
                               u"terrainDigest"_s,
                               u"domain"_s,
                               u"zones"_s,
                               u"baseline"_s};
    const QStringList keys = member.keys();
    uint32 version = 0;
    if (QSet<QString>(keys.cbegin(), keys.cend()) != fields || TryReadCount(member, "version"_L1, version) == false)
    {
        return Fail(outError,
                    QStringLiteral("The climate's generation record is incomplete. Remove its “generation” member and "
                                   "set the climate version to %1, or to %2 if it has a “wind” member, to keep every "
                                   "record as your own.")
                        .arg(WORLD_CLIMATE_VERSION)
                        .arg(WORLD_CLIMATE_EXTENDED_VERSION));
    }
    if (version != static_cast<uint32>(CLIMATE_GENERATION_MEMBER_VERSION))
    {
        return Fail(outError,
                    QStringLiteral("This Editor reads climate generation version %1, not %2. Open the World in the "
                                   "Editor version that saved it.")
                        .arg(CLIMATE_GENERATION_MEMBER_VERSION)
                        .arg(version));
    }
    StoredGeneration stored;
    QString cause;
    uint32 maximumRegions = 0;
    uint32 generator = 0;
    float64 contrast = 0;
    bool isValid = TryReadStoredGeneration(member, stored, cause) == true &&
                   stored.Parameters.StartSeason < stored.Profile.Seasons.GetSize() &&
                   stored.Zones.IsEmpty() == false && TryReadCount(member, "generator"_L1, generator) == true &&
                   TryReadCount(member, "maximumRegions"_L1, maximumRegions) == true &&
                   maximumRegions <= format::MAX_WEATHER_REGIONS &&
                   TryReadNumber(member, "contrast"_L1, contrast) == true && contrast > 0 &&
                   member.value("terrain"_L1).isString() == true && member.value("terrainName"_L1).isString() == true &&
                   member.value("terrainDigest"_L1).isString() == true;
    const QJsonObject baseline = member.value(BASELINE).toObject();
    isValid = isValid == true && baseline.value(DEFAULT_SCHEDULE).isDouble() == true;
    for (const QLatin1StringView list : {PRESETS, SCHEDULES, REGIONS})
    {
        const QJsonArray records = baseline.value(list).toArray();
        isValid = isValid == true && baseline.value(list).isArray() == true &&
                  records.size() == IndexRecords(records).size() &&
                  records.size() <= static_cast<qsizetype>(format::MAX_WEATHER_PRESETS);
    }
    if (isValid == false)
    {
        return Fail(outError,
                    QStringLiteral("The climate's generation record cannot be read%1. Generate the climate again, or "
                                   "remove its “generation” member and set the climate version to %2, or to %3 if it "
                                   "has a “wind” member.")
                        .arg(cause.isEmpty() == true ? QString{} : QStringLiteral(": ") + cause)
                        .arg(WORLD_CLIMATE_VERSION)
                        .arg(WORLD_CLIMATE_EXTENDED_VERSION));
    }
    return true;
}

WorldClimateRequest GetWorldClimateRequest(const QJsonObject& climate)
{
    WorldClimateRequest request;
    const QJsonObject generation = climate.value(CLIMATE_GENERATION).toObject();
    if (generation.isEmpty() == true)
    {
        return request;
    }
    request.Profile = generation.value("profile"_L1).toObject();
    request.StartSeason = static_cast<uint32>(generation.value("startSeason"_L1).toInteger());
    request.SeasonTicks = static_cast<uint32>(generation.value("seasonTicks"_L1).toInteger());
    request.BlendTicks = static_cast<uint32>(generation.value("blendTicks"_L1).toInteger());
    request.MaximumRegions = static_cast<uint32>(generation.value("maximumRegions"_L1).toInteger());
    request.ContrastCelsius = generation.value("contrast"_L1).toDouble();
    request.Terrain =
    {
        .Key = generation.value("terrain"_L1).toString(),
        .Name = generation.value("terrainName"_L1).toString(),
    };
    return request;
}

QString GetReplacedDefaultSchedule(const QJsonValue& climate)
{
    const QJsonObject current = climate.toObject();
    if (climate.isObject() == false || current.contains(CLIMATE_GENERATION) == true)
    {
        return {};
    }
    return IndexRecords(current.value(SCHEDULES).toArray())
        .value(current.value(DEFAULT_SCHEDULE).toInteger())
        .value("name"_L1)
        .toString();
}

WorldClimateOwnership GetWorldClimateOwnership(const QJsonObject& climate, QLatin1StringView list, qint64 id)
{
    const QHash<qint64, QJsonObject> generated = IndexRecords(GetBaseline(climate).value(list).toArray());
    if (generated.contains(id) == false)
    {
        return WorldClimateOwnership::Author;
    }
    const QHash<qint64, QJsonObject> records = IndexRecords(climate.value(list).toArray());
    return AreRecordsEqual(generated.value(id), records.value(id)) == true ? WorldClimateOwnership::Generated
                                                                           : WorldClimateOwnership::Override;
}

QJsonObject RestoreGeneratedRecord(const QJsonObject& climate, QLatin1StringView list, qint64 id)
{
    const QHash<qint64, QJsonObject> generated = IndexRecords(GetBaseline(climate).value(list).toArray());
    QJsonObject restored = climate;
    if (generated.contains(id) == true)
    {
        QJsonArray records = climate.value(list).toArray();
        for (qsizetype i = 0; i < records.size(); ++i)
        {
            if (GetId(records[i]) == id)
            {
                records[i] = UpdateRecord(records[i].toObject(), generated.value(id));
            }
        }
        restored.insert(list, records);
    }
    return restored;
}

QString DescribeWorldClimateRecord(const QJsonObject& climate, QLatin1StringView list, qint64 id)
{
    const WorldClimateOwnership ownership = GetWorldClimateOwnership(climate, list, id);
    if (ownership == WorldClimateOwnership::Author)
    {
        return climate.contains(CLIMATE_GENERATION) == true
                   ? QStringLiteral("Your own record. Generation never changes it.")
                   : QString{};
    }
    QString derivation;
    StoredGeneration stored;
    procedural::GeneratedClimate generated{};
    if (TryRepeatGeneration(climate, stored, generated) == true)
    {
        const QString profile = ToText(stored.Profile.Name.GetView());
        for (const procedural::GeneratedClimatePreset& preset : generated.Presets)
        {
            if (list == PRESETS && preset.Source.Id == id)
            {
                derivation =
                    QStringLiteral("“%1”, %2. Temperature %3 °C: seasonal %4 °C, height %5 °C, exposure %6 °C. "
                                   "%7.")
                        .arg(profile, ToText(stored.Profile.Seasons[preset.Season].Name.GetView()))
                        .arg(preset.Source.TemperatureCelsius, 0, 'f', TEMPERATURE_DECIMALS)
                        .arg(preset.NormalTemperatureCelsius, 0, 'f', TEMPERATURE_DECIMALS)
                        .arg(FormatSigned(preset.HeightTemperatureCelsius),
                             FormatSigned(preset.ExposureTemperatureCelsius),
                             DescribeZone(stored.Zones[preset.Zone]));
            }
        }
        for (const procedural::GeneratedClimateSchedule& schedule : generated.Schedules)
        {
            if (list == SCHEDULES && schedule.Id == id)
            {
                derivation =
                    QStringLiteral("“%1”, one year from %2 in seasons of %3 ticks. %4.")
                        .arg(profile, ToText(stored.Profile.Seasons[stored.Parameters.StartSeason].Name.GetView()))
                        .arg(stored.Parameters.SeasonTicks)
                        .arg(DescribeZone(stored.Zones[schedule.Zone]));
            }
        }
        for (const procedural::GeneratedClimateRegion& region : generated.Regions)
        {
            if (list == REGIONS && region.Source.Id == id)
            {
                derivation =
                    QStringLiteral("“%1” and the terrain. %2.").arg(profile, DescribeZone(stored.Zones[region.Zone]));
            }
        }
    }
    return ownership == WorldClimateOwnership::Override
               ? QStringLiteral("Edited by you; generation keeps it. Generated value: %1").arg(derivation)
               : QStringLiteral("Generated from %1").arg(derivation);
}

QString DescribeWorldClimateGeneration(const QJsonObject& climate)
{
    StoredGeneration stored;
    procedural::GeneratedClimate generated{};
    const QJsonObject generation = climate.value(CLIMATE_GENERATION).toObject();
    if (generation.isEmpty() == true)
    {
        return {};
    }
    if (TryRepeatGeneration(climate, stored, generated) == false)
    {
        return QStringLiteral("This climate was generated by another version of Ludus. Regenerate it to see its "
                              "sources.");
    }
    const auto describeSource = [](std::string_view source) {
        return source.empty() == true ? QStringLiteral("none stated, assumed") : ToText(source);
    };
    QStringList lines;
    lines.append(QStringLiteral("Profile: %1").arg(ToText(stored.Profile.Name.GetView())));
    lines.append(QStringLiteral("Seasonal values: %1").arg(describeSource(stored.Profile.NormalsSource.GetView())));
    lines.append(QStringLiteral("Terrain response: %1 °C per km, %2 °C per unit exposure (%3)")
                     .arg(FormatSigned(stored.Profile.TemperaturePerKilometre),
                          FormatSigned(stored.Profile.TemperaturePerExposure),
                          describeSource(stored.Profile.TerrainResponseSource.GetView())));
    const QString terrain = generation.value("terrainName"_L1).toString();
    lines.append(generation.value("terrain"_L1).toString().isEmpty() == true
                     ? QStringLiteral("Terrain: none")
                     : QStringLiteral("Terrain: %1, fields %2")
                           .arg(terrain, generation.value("terrainDigest"_L1).toString().left(DIGEST_TEXT_CHARACTERS)));
    for (const procedural::ClimateZone& zone : stored.Zones)
    {
        lines.append(DescribeZone(zone));
    }
    lines.append(QStringLiteral("Units: °C, m/s toward which the air moves (+X east, −Z north), mm/h, ticks at %1 per "
                                "second")
                     .arg(content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND));
    lines.append(QStringLiteral("Assumptions:"));
    for (const procedural::ClimateAssumption assumption : generated.Assumptions)
    {
        lines.append(QStringLiteral("• %1").arg(ToText(procedural::GetClimateAssumptionText(assumption))));
    }
    return lines.join("\n"_L1);
}

QString DescribeWorldClimateSeason(const QJsonObject& climate, uint64 tick)
{
    StoredGeneration stored;
    procedural::GeneratedClimate generated{};
    const qint64 schedule = climate.value(DEFAULT_SCHEDULE).toInteger();
    if (GetWorldClimateOwnership(climate, SCHEDULES, schedule) != WorldClimateOwnership::Generated ||
        TryRepeatGeneration(climate, stored, generated) == false)
    {
        return {};
    }
    const uint64 seasonTicks = stored.Parameters.SeasonTicks;
    const usize season =
        static_cast<usize>((stored.Parameters.StartSeason + (tick / seasonTicks)) % stored.Profile.Seasons.GetSize());
    const float64 progress = static_cast<float64>(tick % seasonTicks) * PERCENT / static_cast<float64>(seasonTicks);
    return QStringLiteral("Season: %1, %2% complete")
        .arg(ToText(stored.Profile.Seasons[season].Name.GetView()))
        .arg(math::Floor(progress), 0, 'f', 0);
}
} // namespace ludus::editor
