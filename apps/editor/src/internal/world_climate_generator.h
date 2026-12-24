#pragma once

#include "internal/world_climate_generation.h"

#include <QGroupBox>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QList>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
QT_END_NAMESPACE

// The Generate section of the World's Environment tool: the inputs of a seasonal climate and where its values come
// from (docs/modules/gameplay/weather.md#generate-a-seasonal-climate).
namespace ludus::editor
{
/// Chooses a climate profile, season, timing and terrain. It never edits a climate: GenerateRequested carries the
/// inputs to the Environment panel.
class WorldClimateGenerator final : public QGroupBox
{
    Q_OBJECT

public:
    explicit WorldClimateGenerator(QWidget* parentOrNull = nullptr);

    /// Show the inputs of the climate's last generation. A climate that was not generated keeps the chosen inputs.
    void ShowGeneration(const QJsonObject& climate);

    /// Describe the climate's generated records without changing the chosen inputs.
    void ShowProvenance(const QJsonObject& climate);

    /// Offer the World's terrains. The chosen terrain stays selected, also when the World no longer has it.
    void SetTerrains(const QList<WorldClimateTerrain>& terrains);

    /// Add a climate profile file to the choices and select it. A refused file emits Failed and changes nothing.
    /// @return Whether the profile was added.
    bool LoadProfile(const QString& path);

    /// The chosen inputs.
    [[nodiscard]] WorldClimateRequest GetRequest() const;

Q_SIGNALS:
    /// Generate a climate from the chosen inputs.
    void GenerateRequested(const WorldClimateRequest& request);
    /// An action in this section failed; the message names the repair.
    void Failed(const QString& message);

private:
    void selectProfile(const WorldClimateProfile& profile);
    void rebuildSeasons();
    void rebuildTerrains();
    void chooseProfileFile();

    QList<WorldClimateProfile> mProfileSources;
    QList<WorldClimateTerrain> mTerrainChoices;
    WorldClimateTerrain mChosenTerrain;
    bool mHasTerrainChoice = false;

    QComboBox* mProfiles;
    QPushButton* mLoadProfile;
    QComboBox* mSeasons;
    QSpinBox* mSeasonTicks;
    QSpinBox* mBlendTicks;
    QSpinBox* mMaximumRegions;
    QDoubleSpinBox* mContrast;
    QComboBox* mTerrains;
    QCheckBox* mRestoreRemoved;
    QPushButton* mGenerate;
    QLabel* mProvenance;
};

/// Where the selected record's values come from, with a button that restores the generated value of an edited one.
class ClimateRecordOrigin final : public QWidget
{
    Q_OBJECT

public:
    /// @param list Record list: "presets", "schedules" or "regions".
    /// @param name Object-name stem of the list, such as "Preset".
    /// @param parentOrNull Owning widget.
    ClimateRecordOrigin(QLatin1StringView list, const QString& name, QWidget* parentOrNull);

    /// Describe one record of the climate; a negative ID hides the description.
    void ShowRecord(const QJsonObject& climate, qint64 id);

Q_SIGNALS:
    /// Set the record back to its generated value.
    void RestoreRequested(QLatin1StringView list, qint64 id);

private:
    QLatin1StringView mList;
    qint64 mId = -1;
    QLabel* mText;
    QPushButton* mRestore;
};
} // namespace ludus::editor
