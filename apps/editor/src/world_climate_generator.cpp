// Generate section of the Environment World tool: chooses the inputs of a seasonal climate and explains the values it
// produced. See docs/modules/gameplay/weather.md#generate-a-seasonal-climate.
#include "internal/world_climate_generator.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace procedural = content::procedural;
using foundation::uint32;

/// Longest season and transition the fields accept: one day of Play, as for a schedule entry.
constexpr int MAX_GENERATOR_TICKS = 5184000;
constexpr double MIN_CONTRAST_CELSIUS = 0.05;
constexpr double MAX_CONTRAST_CELSIUS = 50;
constexpr double CONTRAST_STEP_CELSIUS = 0.1;
constexpr int CONTRAST_DECIMALS = 2;

/// A whole number of ticks; a season lasts at least one, a transition may last none.
void ConfigureTicks(QSpinBox& inoutField, const QString& name, bool isZeroAllowed, uint32 value)
{
    inoutField.setObjectName(name);
    inoutField.setRange(isZeroAllowed == true ? 0 : 1, MAX_GENERATOR_TICKS);
    inoutField.setSuffix(QStringLiteral(" ticks"));
    inoutField.setKeyboardTracking(false);
    inoutField.setValue(static_cast<int>(value));
}

void ConfigureNote(QLabel& inoutLabel, const QString& name)
{
    inoutLabel.setObjectName(name);
    inoutLabel.setWordWrap(true);
    inoutLabel.setTextFormat(Qt::PlainText);
    inoutLabel.setTextInteractionFlags(Qt::TextSelectableByMouse);
}
} // namespace

WorldClimateGenerator::WorldClimateGenerator(QWidget* parentOrNull)
    : QGroupBox(QStringLiteral("Generate"), parentOrNull), mProfileSources(ListWorldClimateProfiles()),
      mProfiles(new QComboBox(this)), mLoadProfile(new QPushButton(QStringLiteral("Load…"), this)),
      mSeasons(new QComboBox(this)), mSeasonTicks(new QSpinBox(this)), mBlendTicks(new QSpinBox(this)),
      mMaximumRegions(new QSpinBox(this)), mContrast(new QDoubleSpinBox(this)), mTerrains(new QComboBox(this)),
      mRestoreRemoved(new QCheckBox(QStringLiteral("Bring back generated records you removed"), this)),
      mGenerate(new QPushButton(QStringLiteral("Generate"), this)), mProvenance(new QLabel(this))
{
    setObjectName(QStringLiteral("worldClimateGenerator"));
    QFormLayout* form = new QFormLayout(this);

    mProfiles->setObjectName(QStringLiteral("worldClimateProfile"));
    for (const WorldClimateProfile& profile : mProfileSources)
    {
        mProfiles->addItem(profile.Name);
    }
    mLoadProfile->setObjectName(QStringLiteral("worldClimateLoadProfile"));
    mLoadProfile->setToolTip(QStringLiteral("Use a climate profile file, for example one with measured local data."));
    QHBoxLayout* profileRow = new QHBoxLayout;
    profileRow->addWidget(mProfiles, 1);
    profileRow->addWidget(mLoadProfile);
    form->addRow(QStringLiteral("Profile"), profileRow);

    mSeasons->setObjectName(QStringLiteral("worldClimateSeason"));
    form->addRow(QStringLiteral("Starts in"), mSeasons);
    ConfigureTicks(*mSeasonTicks, u"worldClimateSeasonTicks"_s, false, DEFAULT_CLIMATE_SEASON_TICKS);
    form->addRow(QStringLiteral("Season length"), mSeasonTicks);
    ConfigureTicks(*mBlendTicks, u"worldClimateBlendTicks"_s, true, DEFAULT_CLIMATE_BLEND_TICKS);
    form->addRow(QStringLiteral("Transition"), mBlendTicks);

    mTerrains->setObjectName(QStringLiteral("worldClimateTerrain"));
    mTerrains->setToolTip(QStringLiteral("The height and exposure of this terrain adjust the temperature, wind and "
                                         "precipitation, and divide the World into regions."));
    form->addRow(QStringLiteral("Terrain"), mTerrains);
    mMaximumRegions->setObjectName(QStringLiteral("worldClimateMaximumRegions"));
    mMaximumRegions->setRange(0, static_cast<int>(procedural::MAX_CLIMATE_ZONES) - 1);
    mMaximumRegions->setValue(static_cast<int>(procedural::DEFAULT_CLIMATE_REGIONS));
    form->addRow(QStringLiteral("Region limit"), mMaximumRegions);
    mContrast->setObjectName(QStringLiteral("worldClimateContrast"));
    mContrast->setRange(MIN_CONTRAST_CELSIUS, MAX_CONTRAST_CELSIUS);
    mContrast->setDecimals(CONTRAST_DECIMALS);
    mContrast->setSingleStep(CONTRAST_STEP_CELSIUS);
    mContrast->setSuffix(QStringLiteral(" °C"));
    mContrast->setKeyboardTracking(false);
    mContrast->setValue(procedural::DEFAULT_CLIMATE_CONTRAST_CELSIUS);
    mContrast->setToolTip(QStringLiteral("Terrain forms a region where its temperature differs from the rest by at "
                                         "least this much."));
    form->addRow(QStringLiteral("Region contrast"), mContrast);

    mRestoreRemoved->setObjectName(QStringLiteral("worldClimateRestoreRemoved"));
    form->addRow(mRestoreRemoved);
    mGenerate->setObjectName(QStringLiteral("worldClimateGenerate"));
    form->addRow(mGenerate);
    ConfigureNote(*mProvenance, u"worldClimateProvenance"_s);
    form->addRow(mProvenance);
    mProvenance->hide();
    mRestoreRemoved->hide();

    connect(mProfiles, &QComboBox::currentIndexChanged, this, &WorldClimateGenerator::rebuildSeasons);
    connect(mLoadProfile, &QPushButton::clicked, this, &WorldClimateGenerator::chooseProfileFile);
    connect(mTerrains, &QComboBox::activated, this, [this]() {
        mHasTerrainChoice = true;
        const QString key = mTerrains->currentData().toString();
        mChosenTerrain = key.isEmpty() == true ? WorldClimateTerrain{} : WorldClimateTerrain{ .Key = key, .Name = {} };
        for (const WorldClimateTerrain& terrain : mTerrainChoices)
        {
            if (terrain.Key == key)
            {
                mChosenTerrain = terrain;
            }
        }
        rebuildTerrains();
    });
    connect(mGenerate, &QPushButton::clicked, this, [this]() { Q_EMIT GenerateRequested(GetRequest()); });
    rebuildSeasons();
    rebuildTerrains();
}

void WorldClimateGenerator::ShowGeneration(const QJsonObject& climate)
{
    ShowProvenance(climate);
    if (climate.contains(CLIMATE_GENERATION) == false)
    {
        return;
    }
    const WorldClimateRequest request = GetWorldClimateRequest(climate);
    WorldClimateProfile profile;
    QString error;
    if (TryReadWorldClimateProfile(QJsonDocument(request.Profile).toJson(QJsonDocument::Compact), profile, error) ==
        true)
    {
        selectProfile(profile);
    }
    mSeasons->setCurrentIndex(static_cast<int>(request.StartSeason));
    mSeasonTicks->setValue(static_cast<int>(qMin<uint32>(request.SeasonTicks, MAX_GENERATOR_TICKS)));
    mBlendTicks->setValue(static_cast<int>(qMin<uint32>(request.BlendTicks, MAX_GENERATOR_TICKS)));
    mMaximumRegions->setValue(static_cast<int>(request.MaximumRegions));
    mContrast->setValue(request.ContrastCelsius);
    mChosenTerrain = request.Terrain;
    mHasTerrainChoice = true;
    rebuildTerrains();
}

void WorldClimateGenerator::ShowProvenance(const QJsonObject& climate)
{
    const bool isGenerated = climate.contains(CLIMATE_GENERATION);
    mProvenance->setText(DescribeWorldClimateGeneration(climate));
    mProvenance->setVisible(isGenerated);
    mRestoreRemoved->setVisible(isGenerated);
    mGenerate->setText(isGenerated == true ? QStringLiteral("Regenerate") : QStringLiteral("Generate"));
}

void WorldClimateGenerator::SetTerrains(const QList<WorldClimateTerrain>& terrains)
{
    mTerrainChoices = terrains;
    if (mHasTerrainChoice == false)
    {
        mChosenTerrain = terrains.isEmpty() == true ? WorldClimateTerrain{} : terrains.first();
    }
    rebuildTerrains();
}

bool WorldClimateGenerator::LoadProfile(const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        Q_EMIT Failed(QStringLiteral("The climate profile “%1” cannot be opened. %2. Choose a readable file.")
                          .arg(path, file.errorString()));
        return false;
    }
    // One byte beyond the limit lets the engine reader report an oversized profile.
    const QByteArray bytes = file.read(static_cast<qint64>(procedural::MAX_CLIMATE_PROFILE_BYTES) + 1);
    WorldClimateProfile profile;
    QString error;
    if (TryReadWorldClimateProfile(bytes, profile, error) == false)
    {
        Q_EMIT Failed(error);
        return false;
    }
    selectProfile(profile);
    return true;
}

WorldClimateRequest WorldClimateGenerator::GetRequest() const
{
    WorldClimateRequest request;
    const int profile = mProfiles->currentIndex();
    if (profile >= 0)
    {
        request.Profile = mProfileSources[profile].Source;
    }
    request.StartSeason = static_cast<uint32>(qMax(0, mSeasons->currentIndex()));
    request.SeasonTicks = static_cast<uint32>(mSeasonTicks->value());
    request.BlendTicks = static_cast<uint32>(mBlendTicks->value());
    request.MaximumRegions = static_cast<uint32>(mMaximumRegions->value());
    request.ContrastCelsius = mContrast->value();
    request.Terrain = mChosenTerrain;
    request.ShouldRestoreRemoved = mRestoreRemoved->isVisibleTo(this) == true && mRestoreRemoved->isChecked() == true;
    return request;
}

void WorldClimateGenerator::selectProfile(const WorldClimateProfile& profile)
{
    for (qsizetype i = 0; i < mProfileSources.size(); ++i)
    {
        if (mProfileSources[i].Source == profile.Source)
        {
            mProfiles->setCurrentIndex(static_cast<int>(i));
            return;
        }
    }
    mProfileSources.append(profile);
    mProfiles->addItem(profile.Name);
    mProfiles->setCurrentIndex(mProfiles->count() - 1);
}

void WorldClimateGenerator::rebuildSeasons()
{
    const int profile = mProfiles->currentIndex();
    const QString previous = mSeasons->currentText();
    mSeasons->clear();
    if (profile >= 0)
    {
        mSeasons->addItems(ListClimateSeasons(mProfileSources[profile].Source));
        mSeasons->setCurrentIndex(qMax(0, mSeasons->findText(previous)));
    }
}

void WorldClimateGenerator::rebuildTerrains()
{
    const QSignalBlocker blocker(mTerrains);
    mTerrains->clear();
    mTerrains->addItem(QStringLiteral("No terrain"), QString{});
    for (const WorldClimateTerrain& terrain : mTerrainChoices)
    {
        mTerrains->addItem(terrain.ChoiceName, terrain.Key);
    }
    if (mTerrains->findData(mChosenTerrain.Key) < 0)
    {
        mTerrains->addItem(QStringLiteral("%1 (missing)").arg(mChosenTerrain.Name), mChosenTerrain.Key);
    }
    mTerrains->setCurrentIndex(mTerrains->findData(mChosenTerrain.Key));
}

void WorldClimateGenerator::chooseProfileFile()
{
    const QString path =
        QFileDialog::getOpenFileName(this,
                                     QStringLiteral("Load Climate Profile"),
                                     QString{},
                                     QStringLiteral("Climate profiles (*.climateprofile.json *.json)"));
    if (path.isEmpty() == false)
    {
        LoadProfile(path);
    }
}

ClimateRecordOrigin::ClimateRecordOrigin(QLatin1StringView list, const QString& name, QWidget* parentOrNull)
    : QWidget(parentOrNull), mList(list), mText(new QLabel(this)),
      mRestore(new QPushButton(QStringLiteral("Use Generated"), this))
{
    ConfigureNote(*mText, QStringLiteral("worldClimate%1Origin").arg(name));
    mRestore->setObjectName(QStringLiteral("worldClimate%1UseGenerated").arg(name));
    mRestore->setToolTip(QStringLiteral("Discard your changes to this record. The next generation updates it again."));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(mText);
    layout->addWidget(mRestore, 0, Qt::AlignLeft);
    connect(mRestore, &QPushButton::clicked, this, [this]() { Q_EMIT RestoreRequested(mList, mId); });
    hide();
}

void ClimateRecordOrigin::ShowRecord(const QJsonObject& climate, qint64 id)
{
    mId = id;
    const QString description = id < 0 ? QString{} : DescribeWorldClimateRecord(climate, mList, id);
    mText->setText(description);
    mRestore->setVisible(description.isEmpty() == false &&
                         GetWorldClimateOwnership(climate, mList, id) == WorldClimateOwnership::Override);
    setVisible(description.isEmpty() == false);
}
} // namespace ludus::editor
