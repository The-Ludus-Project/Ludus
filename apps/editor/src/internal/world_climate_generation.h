#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/climate/climate_generation.h>
#include <ludus/content/procedural/environment/environment_fields.h>

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QList>
#include <QString>

// Generated World climates (environment generation EG5): the optional "generation" member of the World climate holds
// the inputs of the last generation and the records it produced. A record that still equals its generated value
// follows the next generation; any other record is the author's and is kept. See
// docs/modules/gameplay/weather.md#generate-a-seasonal-climate.
namespace ludus::editor
{
/// Climate member that holds the generation inputs and the generated records.
inline constexpr QLatin1StringView CLIMATE_GENERATION{"generation"};
/// Layout version of the "generation" member.
inline constexpr foundation::int32 CLIMATE_GENERATION_MEMBER_VERSION = 1;

/// Season length and transition of a new generation, in Play ticks: four minutes and fifteen seconds.
inline constexpr foundation::uint32 DEFAULT_CLIMATE_SEASON_TICKS = 14400;
inline constexpr foundation::uint32 DEFAULT_CLIMATE_BLEND_TICKS = 900;

/// One climate profile that the Editor ships.
struct WorldClimateProfile final
{
    /// Display name from the profile.
    QString Name;
    /// Profile source.
    QJsonObject Source;
};

/// A terrain entity whose height and exposure can shape a climate.
struct WorldClimateTerrain final
{
    /// Entity key.
    QString Key;
    /// Entity name.
    QString Name;
    /// Name a list shows; see WorldDocument::GetEntityChoiceNames. Not saved with a generation.
    QString ChoiceName = {};
};

/// Inputs an author chooses for one generation.
struct WorldClimateRequest final
{
    /// Climate profile source.
    QJsonObject Profile;
    /// Index in the profile of the season that begins at Play's first tick.
    foundation::uint32 StartSeason = 0;
    /// Length of each season in Play ticks.
    foundation::uint32 SeasonTicks = DEFAULT_CLIMATE_SEASON_TICKS;
    /// Length of each transition in Play ticks.
    foundation::uint32 BlendTicks = DEFAULT_CLIMATE_BLEND_TICKS;
    /// Most regions derived from terrain.
    foundation::uint32 MaximumRegions = content::procedural::DEFAULT_CLIMATE_REGIONS;
    /// Smallest temperature departure that forms a region, in degrees Celsius.
    foundation::float64 ContrastCelsius = content::procedural::DEFAULT_CLIMATE_CONTRAST_CELSIUS;
    /// Terrain entity; an empty key generates one climate without terrain.
    WorldClimateTerrain Terrain;
    /// Whether generated records that the author removed return. The climate does not store this choice.
    bool ShouldRestoreRemoved = false;
};

/// Who owns a climate record.
enum class WorldClimateOwnership : foundation::uint8
{
    /// The record was not generated.
    Author,
    /// The record equals its generated value and follows the next generation.
    Generated,
    /// The author changed a generated record; generation keeps it.
    Override,
};

/// The profiles that ship with the Editor, in display order.
[[nodiscard]] QList<WorldClimateProfile> ListWorldClimateProfiles();

/// Read a climate profile source with the engine reader.
/// @param bytes UTF-8 JSON.
/// @param outProfile Replaced only on success.
/// @param outError On failure, names the property and the repair.
[[nodiscard]] bool
TryReadWorldClimateProfile(const QByteArray& bytes, WorldClimateProfile& outProfile, QString& outError);

/// Season names of a valid profile source, in profile order; empty when the engine rejects it.
[[nodiscard]] QStringList ListClimateSeasons(const QJsonObject& profile);

/// Generate the climate again and keep every record the author owns.
///
/// A new climate covers the terrain and at least the domain of a hand-made one. An existing domain is never changed.
/// Generated records that the author removed stay removed unless the request restores them or a remaining record
/// needs them.
/// @param climate The draft climate; undefined when the draft has none.
/// @param request Generation inputs.
/// @param fields Fields of request.Terrain.
/// @param outClimate Replaced only on success; the engine cooker accepts it.
/// @param outSummary Replaced only on success: what was generated and what was kept.
/// @param outError On failure, names the cause and the repair.
[[nodiscard]] bool TryGenerateWorldClimate(const QJsonValue& climate,
                                           const WorldClimateRequest& request,
                                           const content::procedural::EnvironmentFieldSet& fields,
                                           QJsonObject& outClimate,
                                           QString& outSummary,
                                           QString& outError);

/// Check the "generation" member of a World climate.
[[nodiscard]] bool ValidateWorldClimateGeneration(const QJsonValue& generation, QString& outError);

/// The inputs of the climate's last generation; defaults with an empty profile when it was not generated.
[[nodiscard]] WorldClimateRequest GetWorldClimateRequest(const QJsonObject& climate);

/// Name of the climate's default schedule when a first generation would replace it; empty otherwise.
[[nodiscard]] QString GetReplacedDefaultSchedule(const QJsonValue& climate);

/// Who owns a record.
/// @param list "presets", "schedules" or "regions".
/// @param id Record ID.
[[nodiscard]] WorldClimateOwnership
GetWorldClimateOwnership(const QJsonObject& climate, QLatin1StringView list, qint64 id);

/// The climate with one overridden record set back to its generated value; unchanged when nothing was generated.
[[nodiscard]] QJsonObject RestoreGeneratedRecord(const QJsonObject& climate, QLatin1StringView list, qint64 id);

/// Where a record's values come from, for display beside the record.
[[nodiscard]] QString DescribeWorldClimateRecord(const QJsonObject& climate, QLatin1StringView list, qint64 id);

/// Sources, terrain evidence, units and assumptions of the last generation; empty when the climate has none.
[[nodiscard]] QString DescribeWorldClimateGeneration(const QJsonObject& climate);

/// The generated season at a tick of the default schedule; empty when the author owns that schedule.
[[nodiscard]] QString DescribeWorldClimateSeason(const QJsonObject& climate, foundation::uint64 tick);
} // namespace ludus::editor
