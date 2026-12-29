// Environment World tool: edits a draft of the World climate, validates it with the engine cooker on every edit
// and previews the authored weather at a tick and World position. See
// docs/modules/gameplay/weather.md#edit-a-climate-in-the-environment-tool.
#include "internal/world_environment_panel.h"

#include "internal/world_climate.h"
#include "internal/world_climate_generator.h"
#include "internal/world_weather_start.h"
#include "internal/world_wind_fields.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/rain.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace weather = gameplay::weather;
namespace format = content::weather_format;
using foundation::float64;
using foundation::usize;

/// Largest authored World coordinate the domain and region fields accept, in metres (the cooker's limit).
constexpr float64 MAX_COORDINATE_METRES = 10000000.0;
/// Half extent of a new climate's domain, in metres.
constexpr float64 NEW_DOMAIN_HALF_EXTENT_METRES = 1000.0;
/// A new schedule entry holds for one minute of Play.
constexpr int NEW_ENTRY_HOLD_TICKS = 3600;
/// A new region spans this fraction of the domain around its centre, with a feather of a quarter of that.
constexpr float64 NEW_REGION_DOMAIN_FRACTION = 0.2;
constexpr float64 NEW_REGION_FEATHER_FRACTION = 0.25;
/// Largest tick count a hold or blend field accepts (one day of Play).
constexpr int MAX_FIELD_TICKS = 5184000;
/// Largest preview tick (one day of Play).
constexpr int MAX_PREVIEW_TICKS = MAX_FIELD_TICKS;
/// Height the inspector starts at: a person's upper body on ground at Y = 0.
constexpr float64 DEFAULT_INSPECT_HEIGHT_METRES = 1.5;
constexpr int COORDINATE_DECIMALS = 2;
constexpr int ENTRY_COLUMN_COUNT = 3;
constexpr int PERCENT = 100;
/// Range of an authored region priority in the field (the cooker accepts any int32).
constexpr int MIN_PRIORITY = -1000000;
constexpr int MAX_PRIORITY = 1000000;
/// Values of a new climate's first preset.
constexpr float64 NEW_TEMPERATURE_CELSIUS = 18.0;
constexpr float64 NEW_HUMIDITY = 0.5;
constexpr float64 NEW_GROUND_WIND_METRES_PER_SECOND = 2.0;
constexpr float64 NEW_CLOUD_WIND_METRES_PER_SECOND = 6.0;
constexpr float64 NEW_CLOUD_COVERAGE = 0.2;
constexpr float64 NEW_FOG_SCALE_HEIGHT_METRES = 100.0;

/// One numeric preset field: a scalar member, or one component of a three-component wind.
struct PresetNumberField final
{
    QLatin1StringView Key;
    const char* Label;
    float64 Minimum;
    float64 Maximum;
    int Decimals;
    const char* Suffix;
    qsizetype Component;
};

constexpr usize PRESET_NUMBER_FIELD_COUNT = 14;
constexpr qsizetype SCALAR = -1;
constexpr float64 MAX_WIND = 150.0;
constexpr float64 MAX_DENSITY = 8.0;
constexpr float64 MAX_FOG_HEIGHT = 20000.0;
constexpr float64 MAX_PRECIPITATION = 500.0;
constexpr float64 MAX_TEMPERATURE = 100.0;
constexpr int FRACTION_DECIMALS = 3;
constexpr int FOG_DECIMALS = 6;
constexpr int WIND_DECIMALS = 2;
constexpr int PRECIPITATION_CODE_DECIMALS = 3;
const foundation::StaticArray<PresetNumberField, PRESET_NUMBER_FIELD_COUNT> PRESET_NUMBER_FIELDS{
    PresetNumberField{"temperature"_L1, "Temperature", -MAX_TEMPERATURE, MAX_TEMPERATURE, WIND_DECIMALS, " °C", SCALAR},
    PresetNumberField{"humidity"_L1, "Humidity", 0, 1, FRACTION_DECIMALS, "", SCALAR},
    PresetNumberField{"groundWind"_L1, "Ground wind X", -MAX_WIND, MAX_WIND, WIND_DECIMALS, " m/s", 0},
    PresetNumberField{"groundWind"_L1, "Ground wind Y", -MAX_WIND, MAX_WIND, WIND_DECIMALS, " m/s", 1},
    PresetNumberField{"groundWind"_L1, "Ground wind Z", -MAX_WIND, MAX_WIND, WIND_DECIMALS, " m/s", 2},
    PresetNumberField{"cloudWind"_L1, "Cloud wind X", -MAX_WIND, MAX_WIND, WIND_DECIMALS, " m/s", 0},
    PresetNumberField{"cloudWind"_L1, "Cloud wind Y", -MAX_WIND, MAX_WIND, WIND_DECIMALS, " m/s", 1},
    PresetNumberField{"cloudWind"_L1, "Cloud wind Z", -MAX_WIND, MAX_WIND, WIND_DECIMALS, " m/s", 2},
    PresetNumberField{"cloudCoverage"_L1, "Cloud coverage", 0, 1, FRACTION_DECIMALS, "", SCALAR},
    PresetNumberField{"cloudType"_L1, "Cloud type", 0, 1, FRACTION_DECIMALS, "", SCALAR},
    PresetNumberField{"cloudDensity"_L1, "Cloud density", 0, MAX_DENSITY, FRACTION_DECIMALS, "", SCALAR},
    PresetNumberField{"fogExtinction"_L1, "Fog extinction", 0, 1, FOG_DECIMALS, " /m", SCALAR},
    PresetNumberField{"fogScaleHeight"_L1, "Fog scale height", 0, MAX_FOG_HEIGHT, WIND_DECIMALS, " m", SCALAR},
    PresetNumberField{"precipitation"_L1, "Precipitation", 0, MAX_PRECIPITATION, WIND_DECIMALS, " mm/h", SCALAR},
};

/// A record list with the chooser that selects one of its records.
struct RecordChooser final
{
    QComboBox* Chooser;
    QLatin1StringView List;
};

/// One region bounds field: its label and the bounds member it edits.
struct BoundsField final
{
    const char* Label;
    QLatin1StringView Key;
};

constexpr usize BOUNDS_FIELD_COUNT = 4;
const foundation::StaticArray<BoundsField, BOUNDS_FIELD_COUNT> REGION_BOUNDS_FIELDS{
    BoundsField{"West (min X)", "minimumX"_L1},
    BoundsField{"North (min Z)", "minimumZ"_L1},
    BoundsField{"East (max X)", "maximumX"_L1},
    BoundsField{"South (max Z)", "maximumZ"_L1},
};

QJsonObject MakeBounds(float64 minimumX, float64 minimumZ, float64 maximumX, float64 maximumZ)
{
    return {{"minimumX"_L1, minimumX}, {"minimumZ"_L1, minimumZ}, {"maximumX"_L1, maximumX}, {"maximumZ"_L1, maximumZ}};
}

QJsonObject MakeNewClimate()
{
    const QJsonObject preset{
        {"id"_L1, 1},
        {"revision"_L1, 1},
        {"name"_L1, u"Clear"_s},
        {"temperature"_L1, NEW_TEMPERATURE_CELSIUS},
        {"humidity"_L1, NEW_HUMIDITY},
        {"groundWind"_L1, QJsonArray{NEW_GROUND_WIND_METRES_PER_SECOND, 0, 0}},
        {"cloudWind"_L1, QJsonArray{NEW_CLOUD_WIND_METRES_PER_SECOND, 0, 0}},
        {"cloudCoverage"_L1, NEW_CLOUD_COVERAGE},
        {"cloudType"_L1, 0.5},
        {"cloudDensity"_L1, 1},
        {"fogExtinction"_L1, 0},
        {"fogScaleHeight"_L1, NEW_FOG_SCALE_HEIGHT_METRES},
        {"precipitation"_L1, 0},
    };
    const QJsonObject schedule{
        {"id"_L1, 1},
        {"name"_L1, u"Default"_s},
        {"loopStart"_L1, 0},
        {"entries"_L1, QJsonArray{QJsonObject{{"preset"_L1, 1}, {"hold"_L1, NEW_ENTRY_HOLD_TICKS}, {"blend"_L1, 0}}}},
    };
    const float64 extent = NEW_DOMAIN_HALF_EXTENT_METRES;
    return {
        {"version"_L1, WORLD_CLIMATE_VERSION},
        {"id"_L1, 1},
        {"revision"_L1, 1},
        {"domain"_L1, MakeBounds(-extent, -extent, extent, extent)},
        {"defaultSchedule"_L1, 1},
        {"presets"_L1, QJsonArray{preset}},
        {"schedules"_L1, QJsonArray{schedule}},
        {"regions"_L1, QJsonArray{}},
    };
}

/// Next free ID outside the range that belongs to generated records.
qint64 GetNextId(const QJsonArray& records)
{
    qint64 next = 1;
    for (const QJsonValue record : records)
    {
        const qint64 id = record.toObject().value("id"_L1).toInteger();
        if (id < static_cast<qint64>(content::procedural::FIRST_GENERATED_CLIMATE_ID) ||
            id >= static_cast<qint64>(content::procedural::END_GENERATED_CLIMATE_ID))
        {
            next = qMax(next, id + 1);
        }
    }
    return next == static_cast<qint64>(content::procedural::FIRST_GENERATED_CLIMATE_ID)
               ? static_cast<qint64>(content::procedural::END_GENERATED_CLIMATE_ID)
               : next;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): a closed range, minimum then maximum.
void ConfigureNumberField(QDoubleSpinBox& inoutField,
                          const QString& objectName,
                          float64 minimum,
                          float64 maximum,
                          int decimals)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    inoutField.setObjectName(objectName);
    inoutField.setRange(minimum, maximum);
    inoutField.setDecimals(decimals);
    inoutField.setKeyboardTracking(false);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): a closed range, minimum then maximum.
QDoubleSpinBox*
MakeNumberField(QWidget* parent, const QString& objectName, float64 minimum, float64 maximum, int decimals)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    QDoubleSpinBox* field = new QDoubleSpinBox(parent);
    ConfigureNumberField(*field, objectName, minimum, maximum, decimals);
    return field;
}

QSpinBox* MakeTickField(QWidget* parent, const QString& objectName)
{
    QSpinBox* field = new QSpinBox(parent);
    field->setObjectName(objectName);
    field->setRange(0, MAX_FIELD_TICKS);
    field->setSuffix(QStringLiteral(" ticks"));
    field->setKeyboardTracking(false);
    return field;
}

void FillScheduleChoices(QComboBox& inoutBox, const QJsonArray& schedules, qint64 selectedId)
{
    const QSignalBlocker blocker(&inoutBox);
    inoutBox.clear();
    for (const QJsonValue schedule : schedules)
    {
        const QJsonObject record = schedule.toObject();
        inoutBox.addItem(record.value("name"_L1).toString(), record.value("id"_L1).toInteger());
    }
    inoutBox.setCurrentIndex(inoutBox.findData(selectedId));
}

QString FormatPercent(foundation::int32 weight)
{
    return QStringLiteral("%1%").arg(static_cast<float64>(weight) * PERCENT / format::FRACTION_ONE, 0, 'f', 0);
}
} // namespace

WorldEnvironmentPanel::WorldEnvironmentPanel(QWidget* parentOrNull)
    : QWidget(parentOrNull), mStatus(new QLabel(this)), mEmpty(new QWidget(this)),
      mAddClimate(new QPushButton(QStringLiteral("Add Climate"), mEmpty)), mGenerator(new WorldClimateGenerator(this)),
      mEditor(new QWidget(this)), mDomainMinimumX(new QDoubleSpinBox(this)), mDomainMinimumZ(new QDoubleSpinBox(this)),
      mDomainMaximumX(new QDoubleSpinBox(this)), mDomainMaximumZ(new QDoubleSpinBox(this)),
      mDefaultSchedule(new QComboBox(this)), mPresets(new QComboBox(this)), mPresetFields(new QWidget(this)),
      mPresetForm(new QFormLayout(mPresetFields)), mSchedules(new QComboBox(this)), mScheduleName(new QLineEdit(this)),
      mLoopStart(new QSpinBox(this)), mEntries(new QTableWidget(0, ENTRY_COLUMN_COUNT, this)),
      mRegions(new QComboBox(this)), mRegionFields(new QWidget(this)), mRegionForm(new QFormLayout(mRegionFields)),
      mWind(new WorldWindFields(this)), mPreviewTick(new QSpinBox(this)), mInspectX(new QDoubleSpinBox(this)),
      mInspectY(new QDoubleSpinBox(this)), mInspectZ(new QDoubleSpinBox(this)), mInspection(new QLabel(this)),
      mApply(new QPushButton(QStringLiteral("Apply"), this)), mRevert(new QPushButton(QStringLiteral("Revert"), this)),
      mRemove(new QPushButton(QStringLiteral("Remove Climate…"), this))
{
    setObjectName(QStringLiteral("worldEnvironmentPanel"));
    buildLayout();
    rebuildFields();
}

void WorldEnvironmentPanel::buildLayout()
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    mRainOrNull = new QPushButton(QStringLiteral("Rain, snow and surfaces…"), this);
    mRainOrNull->setObjectName(QStringLiteral("worldRain"));
    mRainOrNull->setEnabled(false);
    layout->addWidget(mRainOrNull);
    connect(mRainOrNull, &QPushButton::clicked, this, &WorldEnvironmentPanel::RainRequested);
    mAmbienceOrNull = new QPushButton(QStringLiteral("World Ambience…"), this);
    mAmbienceOrNull->setObjectName(QStringLiteral("worldAmbience"));
    mAmbienceOrNull->setEnabled(false);
    layout->addWidget(mAmbienceOrNull);
    connect(mAmbienceOrNull, &QPushButton::clicked, this, &WorldEnvironmentPanel::AmbienceRequested);
    mAmbienceZonesOrNull = new QPushButton(QStringLiteral("Ambience Zones…"), this);
    mAmbienceZonesOrNull->setObjectName(QStringLiteral("worldAmbienceZones"));
    mAmbienceZonesOrNull->setEnabled(false);
    layout->addWidget(mAmbienceZonesOrNull);
    connect(mAmbienceZonesOrNull, &QPushButton::clicked, this, &WorldEnvironmentPanel::AmbienceZonesRequested);
    mStatus->setObjectName(QStringLiteral("worldEnvironmentStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextFormat(Qt::PlainText);

    QVBoxLayout* emptyLayout = new QVBoxLayout(mEmpty);
    QLabel* emptyText = new QLabel(
        QStringLiteral("This World has no climate. Add one to author regional weather presets, schedules and regions. "
                       "Without one the sky stays clear, with no clouds, fog or precipitation. That does not by itself "
                       "darken a frame, so check Lights if the frame looks dark."),
        mEmpty);
    emptyText->setObjectName(QStringLiteral("worldEnvironmentEmptyText"));
    emptyText->setWordWrap(true);
    emptyLayout->addWidget(emptyText);
    mAddClimate->setObjectName(QStringLiteral("worldEnvironmentAddClimate"));
    emptyLayout->addWidget(mAddClimate);
    connect(mAddClimate, &QPushButton::clicked, this, [this]() {
        mHasDraft = true;
        mDraft = MakeNewClimate();
        rebuildFields();
        editDraft(mDraft);
    });

    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    QWidget* scrolled = new QWidget(scroll);
    QVBoxLayout* scrolledLayout = new QVBoxLayout(scrolled);
    scrolledLayout->addWidget(mEmpty);
    scrolledLayout->addWidget(mGenerator);
    scrolledLayout->addWidget(mEditor);
    scrolledLayout->addStretch();
    scroll->setWidget(scrolled);
    connect(mGenerator, &WorldClimateGenerator::GenerateRequested, this, &WorldEnvironmentPanel::requestGeneration);
    connect(mGenerator, &WorldClimateGenerator::Failed, this, &WorldEnvironmentPanel::ShowStatus);
    QWidget* content = mEditor;
    QVBoxLayout* contentLayout = new QVBoxLayout(mEditor);
    contentLayout->setContentsMargins(0, 0, 0, 0);

    // Domain and default schedule.
    QGroupBox* climateGroup = new QGroupBox(QStringLiteral("Climate"), content);
    QFormLayout* climateForm = new QFormLayout(climateGroup);
    const auto addDomain =
        [this, climateForm](QDoubleSpinBox* field, const char* label, const QString& name, QLatin1StringView key) {
            ConfigureNumberField(*field, name, -MAX_COORDINATE_METRES, MAX_COORDINATE_METRES, COORDINATE_DECIMALS);
            field->setSuffix(QStringLiteral(" m"));
            climateForm->addRow(QString::fromUtf8(label), field);
            connect(field, &QDoubleSpinBox::valueChanged, this, [this, key](float64 value) {
                if (mIsRebuilding == true)
                {
                    return;
                }
                QJsonObject draft = mDraft;
                QJsonObject domain = draft.value("domain"_L1).toObject();
                domain.insert(key, value);
                draft.insert("domain"_L1, domain);
                editDraft(draft);
            });
        };
    addDomain(mDomainMinimumX, "Domain west (min X)", u"worldEnvironmentDomainMinimumX"_s, "minimumX"_L1);
    addDomain(mDomainMinimumZ, "Domain north (min Z)", u"worldEnvironmentDomainMinimumZ"_s, "minimumZ"_L1);
    addDomain(mDomainMaximumX, "Domain east (max X)", u"worldEnvironmentDomainMaximumX"_s, "maximumX"_L1);
    addDomain(mDomainMaximumZ, "Domain south (max Z)", u"worldEnvironmentDomainMaximumZ"_s, "maximumZ"_L1);
    mDefaultSchedule->setObjectName(QStringLiteral("worldEnvironmentDefaultSchedule"));
    climateForm->addRow(QStringLiteral("Default schedule"), mDefaultSchedule);
    connect(mDefaultSchedule, &QComboBox::currentIndexChanged, this, [this]() {
        if (mIsRebuilding == false && mDefaultSchedule->currentIndex() >= 0)
        {
            QJsonObject draft = mDraft;
            draft.insert("defaultSchedule"_L1, mDefaultSchedule->currentData().toLongLong());
            editDraft(draft);
        }
    });
    contentLayout->addWidget(climateGroup);

    // A list of records with a chooser, Add and Remove, and the chosen record's fields.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the group's title, then its object-name stem.
    const auto addRecordGroup = [this, content, contentLayout](const QString& title,
                                                               const QString& name,
                                                               QLatin1StringView list,
                                                               QComboBox* chooser,
                                                               QWidget* fields,
                                                               QFormLayout* form) {
        QGroupBox* group = new QGroupBox(title, content);
        QVBoxLayout* groupLayout = new QVBoxLayout(group);
        QHBoxLayout* row = new QHBoxLayout;
        chooser->setObjectName(QStringLiteral("worldEnvironment%1Chooser").arg(name));
        QPushButton* add = new QPushButton(QStringLiteral("Add"), group);
        add->setObjectName(QStringLiteral("worldEnvironmentAdd%1").arg(name));
        QPushButton* remove = new QPushButton(QStringLiteral("Remove"), group);
        remove->setObjectName(QStringLiteral("worldEnvironmentRemove%1").arg(name));
        row->addWidget(chooser, 1);
        row->addWidget(add);
        row->addWidget(remove);
        groupLayout->addLayout(row);
        form->setContentsMargins(0, 0, 0, 0);
        groupLayout->addWidget(fields);
        ClimateRecordOrigin* origin = new ClimateRecordOrigin(list, name, group);
        groupLayout->addWidget(origin);
        (list == "presets"_L1     ? mPresetOriginOrNull
         : list == "schedules"_L1 ? mScheduleOriginOrNull
                                  : mRegionOriginOrNull) = origin;
        connect(origin, &ClimateRecordOrigin::RestoreRequested, this, [this](QLatin1StringView records, qint64 id) {
            const QJsonObject restored = RestoreGeneratedRecord(mDraft, records, id);
            mDraft = restored;
            rebuildFields();
            editDraft(restored);
        });
        contentLayout->addWidget(group);
        connect(add, &QPushButton::clicked, this, [this, list]() { addRecord(list); });
        connect(remove, &QPushButton::clicked, this, [this, list]() { removeRecord(list); });
        return groupLayout;
    };
    addRecordGroup(QStringLiteral("Presets"), u"Preset"_s, "presets"_L1, mPresets, mPresetFields, mPresetForm);
    connect(mPresets, &QComboBox::currentIndexChanged, this, [this]() {
        if (mIsRebuilding == false)
        {
            rebuildPresetFields();
            updateOrigins();
        }
    });

    QWidget* scheduleFields = new QWidget(content);
    QFormLayout* scheduleForm = new QFormLayout(scheduleFields);
    QVBoxLayout* scheduleLayout = addRecordGroup(QStringLiteral("Schedules"),
                                                 u"Schedule"_s,
                                                 "schedules"_L1,
                                                 mSchedules,
                                                 scheduleFields,
                                                 scheduleForm);
    mScheduleName->setObjectName(QStringLiteral("worldEnvironmentScheduleName"));
    mScheduleName->setMaxLength(static_cast<int>(MAX_WORLD_CLIMATE_NAME_LENGTH));
    scheduleForm->addRow(QStringLiteral("Name"), mScheduleName);
    mLoopStart->setObjectName(QStringLiteral("worldEnvironmentLoopStart"));
    mLoopStart->setPrefix(QStringLiteral("entry "));
    mLoopStart->setKeyboardTracking(false);
    scheduleForm->addRow(QStringLiteral("Loop from"), mLoopStart);
    mEntries->setObjectName(QStringLiteral("worldEnvironmentEntries"));
    mEntries->setHorizontalHeaderLabels({QStringLiteral("Preset"), QStringLiteral("Hold"), QStringLiteral("Blend")});
    mEntries->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    mEntries->verticalHeader()->setVisible(false);
    scheduleLayout->addWidget(mEntries);
    QHBoxLayout* entryButtons = new QHBoxLayout;
    QPushButton* addEntry = new QPushButton(QStringLiteral("Add Entry"), scheduleFields);
    addEntry->setObjectName(QStringLiteral("worldEnvironmentAddEntry"));
    QPushButton* removeEntry = new QPushButton(QStringLiteral("Remove Entry"), scheduleFields);
    removeEntry->setObjectName(QStringLiteral("worldEnvironmentRemoveEntry"));
    entryButtons->addWidget(addEntry);
    entryButtons->addWidget(removeEntry);
    entryButtons->addStretch();
    scheduleLayout->addLayout(entryButtons);
    connect(mSchedules, &QComboBox::currentIndexChanged, this, [this]() {
        if (mIsRebuilding == false)
        {
            rebuildScheduleFields();
            updateOrigins();
        }
    });
    connect(mScheduleName, &QLineEdit::editingFinished, this, [this]() {
        const qsizetype index = getSelected("schedules"_L1);
        if (mIsRebuilding == false && index >= 0)
        {
            editRecord("schedules"_L1, index, "name"_L1, mScheduleName->text().trimmed());
            mSchedules->setItemText(static_cast<int>(index), mScheduleName->text().trimmed());
        }
    });
    connect(mLoopStart, &QSpinBox::valueChanged, this, [this](int value) {
        const qsizetype index = getSelected("schedules"_L1);
        if (mIsRebuilding == false && index >= 0)
        {
            editRecord("schedules"_L1, index, "loopStart"_L1, value - 1);
        }
    });
    const auto editEntries = [this](const auto& change) {
        const qsizetype index = getSelected("schedules"_L1);
        if (index < 0)
        {
            return;
        }
        QJsonArray entries = getRecords("schedules"_L1)[index].toObject().value("entries"_L1).toArray();
        change(entries);
        editRecord("schedules"_L1, index, "entries"_L1, entries);
        rebuildScheduleFields();
    };
    connect(addEntry, &QPushButton::clicked, this, [this, editEntries]() {
        const qint64 preset = getRecords("presets"_L1).first().toObject().value("id"_L1).toInteger();
        editEntries([preset](QJsonArray& inoutEntries) {
            inoutEntries.append(QJsonObject{{"preset"_L1, preset}, {"hold"_L1, NEW_ENTRY_HOLD_TICKS}, {"blend"_L1, 0}});
        });
    });
    connect(removeEntry, &QPushButton::clicked, this, [this, editEntries]() {
        const int row = mEntries->currentRow() >= 0 ? mEntries->currentRow() : mEntries->rowCount() - 1;
        if (mEntries->rowCount() <= 1)
        {
            ShowStatus(QStringLiteral("A schedule needs at least one entry. Add another entry before removing this "
                                      "one, or remove the schedule."));
            return;
        }
        editEntries([row](QJsonArray& inoutEntries) { inoutEntries.removeAt(row); });
    });

    addRecordGroup(QStringLiteral("Regions"), u"Region"_s, "regions"_L1, mRegions, mRegionFields, mRegionForm);
    connect(mRegions, &QComboBox::currentIndexChanged, this, [this]() {
        if (mIsRebuilding == false)
        {
            rebuildRegionFields();
            updateOrigins();
        }
    });

    QGroupBox* windGroup = new QGroupBox(QStringLiteral("Wind"), content);
    QVBoxLayout* windLayout = new QVBoxLayout(windGroup);
    windLayout->addWidget(mWind);
    contentLayout->addWidget(windGroup);
    connect(mWind, &WorldWindFields::WindEdited, this, [this](const QJsonObject& wind) {
        editDraft(WithWorldClimateWind(mDraft, wind));
    });
    connect(mWind, &WorldWindFields::Refused, this, &WorldEnvironmentPanel::ShowStatus);

    // Preview and position inspector.
    QGroupBox* previewGroup = new QGroupBox(QStringLiteral("Preview"), content);
    QFormLayout* previewForm = new QFormLayout(previewGroup);
    mPreviewTick->setObjectName(QStringLiteral("worldEnvironmentPreviewTick"));
    mPreviewTick->setRange(0, MAX_PREVIEW_TICKS);
    mPreviewTick->setSuffix(QStringLiteral(" ticks"));
    previewForm->addRow(QStringLiteral("Preview time"), mPreviewTick);
    ConfigureNumberField(*mInspectX,
                         u"worldEnvironmentInspectX"_s,
                         -MAX_COORDINATE_METRES,
                         MAX_COORDINATE_METRES,
                         COORDINATE_DECIMALS);
    mInspectX->setSuffix(QStringLiteral(" m"));
    ConfigureNumberField(*mInspectY,
                         u"worldEnvironmentInspectY"_s,
                         -MAX_COORDINATE_METRES,
                         MAX_COORDINATE_METRES,
                         COORDINATE_DECIMALS);
    mInspectY->setSuffix(QStringLiteral(" m"));
    mInspectY->setValue(DEFAULT_INSPECT_HEIGHT_METRES);
    mInspectY->setToolTip(QStringLiteral("Height for the wind. The other weather values do not change with height."));
    ConfigureNumberField(*mInspectZ,
                         u"worldEnvironmentInspectZ"_s,
                         -MAX_COORDINATE_METRES,
                         MAX_COORDINATE_METRES,
                         COORDINATE_DECIMALS);
    mInspectZ->setSuffix(QStringLiteral(" m"));
    previewForm->addRow(QStringLiteral("Inspect X"), mInspectX);
    previewForm->addRow(QStringLiteral("Inspect height Y"), mInspectY);
    previewForm->addRow(QStringLiteral("Inspect Z"), mInspectZ);
    mInspection->setObjectName(QStringLiteral("worldEnvironmentInspection"));
    mInspection->setWordWrap(true);
    mInspection->setTextFormat(Qt::PlainText);
    mInspection->setTextInteractionFlags(Qt::TextSelectableByMouse);
    previewForm->addRow(mInspection);
    contentLayout->addWidget(previewGroup);
    connect(mPreviewTick, &QSpinBox::valueChanged, this, &WorldEnvironmentPanel::editPreview);
    for (const QDoubleSpinBox* coordinate : {mInspectX, mInspectY, mInspectZ})
    {
        connect(coordinate, &QDoubleSpinBox::valueChanged, this, &WorldEnvironmentPanel::editPreview);
    }

    QHBoxLayout* buttons = new QHBoxLayout;
    mApply->setObjectName(QStringLiteral("worldEnvironmentApply"));
    mRevert->setObjectName(QStringLiteral("worldEnvironmentRevert"));
    mRemove->setObjectName(QStringLiteral("worldEnvironmentRemoveClimate"));
    buttons->addWidget(mApply);
    buttons->addWidget(mRevert);
    buttons->addStretch();
    buttons->addWidget(mRemove);
    connect(mApply, &QPushButton::clicked, this, [this]() {
        if (mValidationError.isEmpty() == false)
        {
            ShowStatus(mValidationError);
            return;
        }
        Q_EMIT ApplyRequested(GetDraft());
    });
    connect(mRevert, &QPushButton::clicked, this, [this]() { SetCommittedClimate(mCommitted, mCanAuthor, true); });
    connect(mRemove, &QPushButton::clicked, this, &WorldEnvironmentPanel::confirmRemoval);

    layout->addWidget(mStatus);
    layout->addWidget(scroll, 1);
    layout->addLayout(buttons);
}

void WorldEnvironmentPanel::SetCommittedClimate(const QJsonValue& climate, bool canAuthor, bool shouldReplaceDraft)
{
    const bool hasChanged = climate != mCommitted || canAuthor != mCanAuthor;
    const bool shouldKeepDraft = shouldReplaceDraft == false && HasPendingEdits() == true;
    mCommitted = climate;
    mCanAuthor = canAuthor;
    mRainOrNull->setEnabled(canAuthor);
    mAmbienceOrNull->setEnabled(canAuthor);
    mAmbienceZonesOrNull->setEnabled(canAuthor);
    if (shouldKeepDraft == false && (hasChanged == true || shouldReplaceDraft == true))
    {
        mHasDraft = climate.isObject() == true;
        mDraft = climate.toObject();
        mStatus->clear();
        mGenerator->ShowGeneration(mDraft);
        rebuildFields();
        validateDraft();
        Q_EMIT DraftChanged();
        return;
    }
    if (shouldKeepDraft == true && hasChanged == true)
    {
        ShowStatus(QStringLiteral("The World's climate changed while you were editing. Apply replaces it with this "
                                  "draft; Revert shows the World's climate."));
    }
    mApply->setEnabled(mCanAuthor == true && HasPendingEdits() == true);
    mRevert->setEnabled(HasPendingEdits() == true);
}

void WorldEnvironmentPanel::SetRainSettings(const QJsonValue& settings)
{
    if (mRainSettings != settings)
    {
        mRainSettings = settings;
        updateInspection();
    }
}

bool WorldEnvironmentPanel::TryEditRain(const QJsonObject& settings, QJsonObject& outSettings)
{
    QDialog dialog(this);
    dialog.setWindowTitle(u"Rain, snow and surfaces"_s);
    QFormLayout form(&dialog);
    QLabel hint(
        u"Set precipitation and temperature in a climate preset. From −1 °C to +1 °C, snow changes to rain. Zero particles keeps wetness and snow cover active."_s);
    hint.setWordWrap(true);
    form.addRow(&hint);
    const auto metres = [](QWidget* parent, const QString& name, float64 value) {
        QDoubleSpinBox* field =
            MakeNumberField(parent, name, -MAX_COORDINATE_METRES, MAX_COORDINATE_METRES, WIND_DECIMALS);
        field->setValue(value);
        field->setSuffix(u" m"_s);
        return field;
    };
    QDoubleSpinBox* ground = metres(&dialog, u"rainGround"_s, settings.value("groundY"_L1).toDouble());
    form.addRow(u"Ground Y"_s, ground);
    QDoubleSpinBox* porosity = MakeNumberField(&dialog, u"rainPorosity"_s, 0, 1, FRACTION_DECIMALS);
    porosity->setValue(settings.value("porosity"_L1).toDouble(1));
    form.addRow(u"Porosity (0 hard, 1 porous)"_s, porosity);
    QSpinBox particles;
    particles.setObjectName(u"rainParticles"_s);
    particles.setRange(0, graphics::renderer::MAX_RAIN_PARTICLES);
    particles.setValue(settings.value("particles"_L1).toInt(particles.maximum()));
    form.addRow(u"Particles per view"_s, &particles);
    QGroupBox roof(u"Intercept rain and snow under a roof or canopy"_s);
    roof.setObjectName(u"rainRoof"_s);
    roof.setCheckable(true);
    const QJsonObject bounds = settings.value("roof"_L1).toObject();
    roof.setChecked(bounds.isEmpty() == false);
    QFormLayout roofForm(&roof);
    constexpr float64 DEFAULT_HEIGHT_METRES = 3;
    QDoubleSpinBox* west = metres(&roof, u"rainWest"_s, bounds.value("west"_L1).toDouble(-2));
    QDoubleSpinBox* east = metres(&roof, u"rainEast"_s, bounds.value("east"_L1).toDouble(2));
    QDoubleSpinBox* north = metres(&roof, u"rainNorth"_s, bounds.value("north"_L1).toDouble(-2));
    QDoubleSpinBox* south = metres(&roof, u"rainSouth"_s, bounds.value("south"_L1).toDouble(2));
    QDoubleSpinBox* top =
        metres(&roof, u"rainTop"_s, bounds.value("height"_L1).toDouble(ground->value() + DEFAULT_HEIGHT_METRES));
    roofForm.addRow(u"West X"_s, west);
    roofForm.addRow(u"East X"_s, east);
    roofForm.addRow(u"North Z"_s, north);
    roofForm.addRow(u"South Z"_s, south);
    roofForm.addRow(u"Roof Y"_s, top);
    QCheckBox heightMap(u"Compare point-sampled particle clipping"_s);
    heightMap.setChecked(settings.value("heightMap"_L1).toBool());
    roofForm.addRow(&heightMap);
    form.addRow(&roof);
    QLabel status;
    status.setObjectName(u"rainStatus"_s);
    status.setWordWrap(true);
    form.addRow(&status);
    QDialogButtonBox actions(QDialogButtonBox::Cancel);
    QPushButton* apply = actions.addButton(u"Apply precipitation settings"_s, QDialogButtonBox::AcceptRole);
    apply->setObjectName(u"rainApply"_s);
    apply->setAutoDefault(false);
    actions.button(QDialogButtonBox::Cancel)->setDefault(true);
    form.addRow(&actions);
    connect(&roof, &QGroupBox::toggled, &dialog, [apply, &bounds](bool isChecked) {
        apply->setText(isChecked == false && bounds.isEmpty() == false ? u"Remove roof and apply"_s
                                                                       : u"Apply precipitation settings"_s);
    });
    connect(&actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(&actions, &QDialogButtonBox::accepted, &dialog, [&]() {
        QJsonValue shelter(QJsonValue::Null);
        if (roof.isChecked() == true)
        {
            shelter = QJsonObject{{"west"_L1, west->value()},
                                  {"east"_L1, east->value()},
                                  {"north"_L1, north->value()},
                                  {"south"_L1, south->value()},
                                  {"height"_L1, top->value()}};
        }
        const QJsonObject candidate{{"groundY"_L1, ground->value()},
                                    {"porosity"_L1, porosity->value()},
                                    {"particles"_L1, particles.value()},
                                    {"heightMap"_L1, heightMap.isChecked()},
                                    {"roof"_L1, shelter}};
        first_person::PlayableRain parsed;
        QString error;
        if (TryReadWorldRain(candidate, parsed, error) == false)
        {
            status.setText(error);
            return;
        }
        outSettings = candidate;
        dialog.accept();
    });
    return dialog.exec() == QDialog::Accepted;
}

bool WorldEnvironmentPanel::HasPendingEdits() const noexcept
{
    return GetDraft() != mCommitted;
}

QJsonValue WorldEnvironmentPanel::GetDraft() const
{
    return mHasDraft == true ? QJsonValue(mDraft) : QJsonValue(QJsonValue::Undefined);
}

void WorldEnvironmentPanel::SetTerrains(const QList<WorldClimateTerrain>& terrains)
{
    mGenerator->SetTerrains(terrains);
}

void WorldEnvironmentPanel::GenerateDraft(const WorldClimateRequest& request,
                                          const content::procedural::EnvironmentFieldSet& fields)
{
    QJsonObject generated;
    QString summary;
    QString error;
    if (TryGenerateWorldClimate(GetDraft(), request, fields, generated, summary, error) == false)
    {
        ShowStatus(error);
        return;
    }
    mHasDraft = true;
    mDraft = generated;
    rebuildFields();
    editDraft(generated);
    ShowStatus(HasPendingEdits() == true ? QStringLiteral("%1 Apply keeps the result in the World.").arg(summary)
                                         : summary);
}

void WorldEnvironmentPanel::ShowStatus(const QString& message)
{
    mStatus->setText(message);
}

const QList<QList<foundation::math::Vector3>>& WorldEnvironmentPanel::GetWindLines() const noexcept
{
    return mWindPreview.LinesWorld;
}

QString WorldEnvironmentPanel::GetInspection() const
{
    return mInspection->text();
}

QJsonArray WorldEnvironmentPanel::getRecords(QLatin1StringView list) const
{
    return mDraft.value(list).toArray();
}

qsizetype WorldEnvironmentPanel::getSelected(QLatin1StringView list) const
{
    const QComboBox* chooser = list == "presets"_L1 ? mPresets : list == "schedules"_L1 ? mSchedules : mRegions;
    const qsizetype index = chooser->currentIndex();
    return index >= 0 && index < getRecords(list).size() ? index : -1;
}

void WorldEnvironmentPanel::rebuildFields()
{
    mIsRebuilding = true;
    mEmpty->setVisible(mHasDraft == false);
    mEditor->setVisible(mHasDraft == true);
    mAddClimate->setEnabled(mCanAuthor == true);
    mGenerator->setEnabled(mCanAuthor == true);
    mRemove->setVisible(mHasDraft == true);
    mRemove->setEnabled(mCanAuthor == true);
    mEditor->setEnabled(mCanAuthor == true);
    if (mHasDraft == true)
    {
        const QJsonObject domain = mDraft.value("domain"_L1).toObject();
        mDomainMinimumX->setValue(domain.value("minimumX"_L1).toDouble());
        mDomainMinimumZ->setValue(domain.value("minimumZ"_L1).toDouble());
        mDomainMaximumX->setValue(domain.value("maximumX"_L1).toDouble());
        mDomainMaximumZ->setValue(domain.value("maximumZ"_L1).toDouble());
        FillScheduleChoices(*mDefaultSchedule,
                            getRecords("schedules"_L1),
                            mDraft.value("defaultSchedule"_L1).toInteger());
        for (const RecordChooser& choice : {RecordChooser{mPresets, "presets"_L1},
                                            RecordChooser{mSchedules, "schedules"_L1},
                                            RecordChooser{mRegions, "regions"_L1}})
        {
            QComboBox* chooser = choice.Chooser;
            const QLatin1StringView list = choice.List;
            const int previous = chooser->currentIndex();
            const QSignalBlocker blocker(chooser);
            chooser->clear();
            for (const QJsonValue record : getRecords(list))
            {
                chooser->addItem(record.toObject().value("name"_L1).toString());
            }
            chooser->setCurrentIndex(chooser->count() == 0 ? -1 : qBound(0, previous, chooser->count() - 1));
        }
    }
    mIsRebuilding = false;
    rebuildPresetFields();
    rebuildScheduleFields();
    rebuildRegionFields();
    rebuildWindFields();
    updateOrigins();
    mApply->setEnabled(mCanAuthor == true && HasPendingEdits() == true);
    mRevert->setEnabled(HasPendingEdits() == true);
}

void WorldEnvironmentPanel::rebuildPresetFields()
{
    while (mPresetForm->rowCount() > 0)
    {
        mPresetForm->removeRow(0);
    }
    const qsizetype index = getSelected("presets"_L1);
    if (index < 0)
    {
        return;
    }
    const QJsonObject preset = getRecords("presets"_L1)[index].toObject();
    QLineEdit* name = new QLineEdit(preset.value("name"_L1).toString(), mPresetFields);
    name->setObjectName(QStringLiteral("worldEnvironmentPresetName"));
    name->setMaxLength(static_cast<int>(MAX_WORLD_CLIMATE_NAME_LENGTH));
    mPresetForm->addRow(QStringLiteral("Name"), name);
    connect(name, &QLineEdit::editingFinished, this, [this, index, name]() {
        editRecord("presets"_L1, index, "name"_L1, name->text().trimmed());
        mPresets->setItemText(static_cast<int>(index), name->text().trimmed());
    });
    for (const PresetNumberField& field : PRESET_NUMBER_FIELDS)
    {
        QDoubleSpinBox* spin =
            MakeNumberField(mPresetFields,
                            QStringLiteral("worldEnvironmentPreset:%1:%2").arg(field.Key).arg(field.Component),
                            field.Minimum,
                            field.Maximum,
                            field.Decimals);
        spin->setSuffix(QString::fromUtf8(field.Suffix));
        const QJsonValue value = preset.value(field.Key);
        spin->setValue(field.Component == SCALAR ? value.toDouble() : value.toArray()[field.Component].toDouble());
        mPresetForm->addRow(QString::fromUtf8(field.Label), spin);
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this, index, field](float64 number) {
            if (field.Component == SCALAR)
            {
                editRecord("presets"_L1, index, field.Key, number);
                return;
            }
            QJsonArray vector = getRecords("presets"_L1)[index].toObject().value(field.Key).toArray();
            vector[field.Component] = number;
            editRecord("presets"_L1, index, field.Key, vector);
        });
    }
    QLabel* cloudHelp = new QLabel(
        QStringLiteral("The cloud values draw the World's clouds under its Atmosphere, in the viewport and in Play. "
                       "Coverage, type and density blend across a 3 × 3 grid. Cloud wind moves the shapes during Play. "
                       "Small regions between samples can be missed. Temperature "
                       "and humidity set its base: about 125 m above the World origin for every °C between the "
                       "temperature and the dew point. The viewport shows the weather at Play's first tick."),
        mPresetFields);
    cloudHelp->setObjectName(QStringLiteral("worldEnvironmentCloudHelp"));
    cloudHelp->setWordWrap(true);
    cloudHelp->setTextFormat(Qt::PlainText);
    mPresetForm->addRow(cloudHelp);
}

void WorldEnvironmentPanel::rebuildScheduleFields()
{
    mIsRebuilding = true;
    const qsizetype index = getSelected("schedules"_L1);
    const QJsonObject schedule = index >= 0 ? getRecords("schedules"_L1)[index].toObject() : QJsonObject{};
    const QJsonArray entries = schedule.value("entries"_L1).toArray();
    mScheduleName->setText(schedule.value("name"_L1).toString());
    mLoopStart->setRange(1, static_cast<int>(qMax<qsizetype>(1, entries.size())));
    mLoopStart->setValue(static_cast<int>(schedule.value("loopStart"_L1).toInteger()) + 1);
    mEntries->setRowCount(static_cast<int>(entries.size()));
    const QJsonArray presets = getRecords("presets"_L1);
    for (qsizetype row = 0; row < entries.size(); ++row)
    {
        const QJsonObject entry = entries[row].toObject();
        QComboBox* preset = new QComboBox(mEntries);
        preset->setObjectName(QStringLiteral("worldEnvironmentEntryPreset:%1").arg(row));
        for (const QJsonValue record : presets)
        {
            preset->addItem(record.toObject().value("name"_L1).toString(),
                            record.toObject().value("id"_L1).toInteger());
        }
        preset->setCurrentIndex(preset->findData(entry.value("preset"_L1).toInteger()));
        QSpinBox* hold = MakeTickField(mEntries, QStringLiteral("worldEnvironmentEntryHold:%1").arg(row));
        hold->setValue(static_cast<int>(entry.value("hold"_L1).toInteger()));
        QSpinBox* blend = MakeTickField(mEntries, QStringLiteral("worldEnvironmentEntryBlend:%1").arg(row));
        blend->setValue(static_cast<int>(entry.value("blend"_L1).toInteger()));
        mEntries->setCellWidget(static_cast<int>(row), 0, preset);
        mEntries->setCellWidget(static_cast<int>(row), 1, hold);
        mEntries->setCellWidget(static_cast<int>(row), 2, blend);
        const auto editEntry = [this, index, row](QLatin1StringView key, const QJsonValue& value) {
            QJsonArray current = getRecords("schedules"_L1)[index].toObject().value("entries"_L1).toArray();
            QJsonObject item = current[row].toObject();
            item.insert(key, value);
            current[row] = item;
            editRecord("schedules"_L1, index, "entries"_L1, current);
        };
        connect(preset, &QComboBox::currentIndexChanged, this, [editEntry, preset]() {
            editEntry("preset"_L1, preset->currentData().toLongLong());
        });
        connect(hold, &QSpinBox::valueChanged, this, [editEntry](int ticks) { editEntry("hold"_L1, ticks); });
        connect(blend, &QSpinBox::valueChanged, this, [editEntry](int ticks) { editEntry("blend"_L1, ticks); });
    }
    mIsRebuilding = false;
}

void WorldEnvironmentPanel::rebuildRegionFields()
{
    while (mRegionForm->rowCount() > 0)
    {
        mRegionForm->removeRow(0);
    }
    const qsizetype index = getSelected("regions"_L1);
    if (index < 0)
    {
        return;
    }
    const QJsonObject region = getRecords("regions"_L1)[index].toObject();
    QLineEdit* name = new QLineEdit(region.value("name"_L1).toString(), mRegionFields);
    name->setObjectName(QStringLiteral("worldEnvironmentRegionName"));
    name->setMaxLength(static_cast<int>(MAX_WORLD_CLIMATE_NAME_LENGTH));
    mRegionForm->addRow(QStringLiteral("Name"), name);
    connect(name, &QLineEdit::editingFinished, this, [this, index, name]() {
        editRecord("regions"_L1, index, "name"_L1, name->text().trimmed());
        mRegions->setItemText(static_cast<int>(index), name->text().trimmed());
    });
    QSpinBox* priority = new QSpinBox(mRegionFields);
    priority->setObjectName(QStringLiteral("worldEnvironmentRegionPriority"));
    priority->setRange(MIN_PRIORITY, MAX_PRIORITY);
    priority->setValue(static_cast<int>(region.value("priority"_L1).toInteger()));
    priority->setKeyboardTracking(false);
    mRegionForm->addRow(QStringLiteral("Priority"), priority);
    connect(priority, &QSpinBox::valueChanged, this, [this, index](int value) {
        editRecord("regions"_L1, index, "priority"_L1, value);
    });
    QComboBox* schedule = new QComboBox(mRegionFields);
    schedule->setObjectName(QStringLiteral("worldEnvironmentRegionSchedule"));
    FillScheduleChoices(*schedule, getRecords("schedules"_L1), region.value("schedule"_L1).toInteger());
    mRegionForm->addRow(QStringLiteral("Schedule"), schedule);
    connect(schedule, &QComboBox::currentIndexChanged, this, [this, index, schedule]() {
        editRecord("regions"_L1, index, "schedule"_L1, schedule->currentData().toLongLong());
    });
    const QJsonObject bounds = region.value("bounds"_L1).toObject();
    for (const BoundsField& field : REGION_BOUNDS_FIELDS)
    {
        const char* label = field.Label;
        const QLatin1StringView key = field.Key;
        QDoubleSpinBox* edge = MakeNumberField(mRegionFields,
                                               QStringLiteral("worldEnvironmentRegionBounds:%1").arg(key),
                                               -MAX_COORDINATE_METRES,
                                               MAX_COORDINATE_METRES,
                                               COORDINATE_DECIMALS);
        edge->setSuffix(QStringLiteral(" m"));
        edge->setValue(bounds.value(key).toDouble());
        mRegionForm->addRow(QString::fromUtf8(label), edge);
        connect(edge, &QDoubleSpinBox::valueChanged, this, [this, index, key](float64 value) {
            QJsonObject current = getRecords("regions"_L1)[index].toObject().value("bounds"_L1).toObject();
            current.insert(key, value);
            editRecord("regions"_L1, index, "bounds"_L1, current);
        });
    }
    QDoubleSpinBox* feather = MakeNumberField(mRegionFields,
                                              u"worldEnvironmentRegionFeather"_s,
                                              0,
                                              MAX_COORDINATE_METRES,
                                              COORDINATE_DECIMALS);
    feather->setSuffix(QStringLiteral(" m"));
    feather->setValue(region.value("feather"_L1).toDouble());
    mRegionForm->addRow(QStringLiteral("Feather"), feather);
    connect(feather, &QDoubleSpinBox::valueChanged, this, [this, index](float64 value) {
        editRecord("regions"_L1, index, "feather"_L1, value);
    });
}

void WorldEnvironmentPanel::rebuildWindFields()
{
    const QJsonObject domain = mDraft.value("domain"_L1).toObject();
    const float64 centerX = (domain.value("minimumX"_L1).toDouble() + domain.value("maximumX"_L1).toDouble()) / 2;
    const float64 centerZ = (domain.value("minimumZ"_L1).toDouble() + domain.value("maximumZ"_L1).toDouble()) / 2;
    mWind->SetWind(mDraft.value(WORLD_CLIMATE_WIND).toObject(), {centerX, 0, centerZ});
}

void WorldEnvironmentPanel::editPreview()
{
    updateInspection();
    Q_EMIT PreviewChanged();
}

void WorldEnvironmentPanel::editDraft(const QJsonObject& draft)
{
    mDraft = draft;
    mHasDraft = true;
    mStatus->clear();
    validateDraft();
    updateOrigins();
    mApply->setEnabled(mCanAuthor == true && HasPendingEdits() == true);
    mRevert->setEnabled(HasPendingEdits() == true);
    Q_EMIT DraftChanged();
}

void WorldEnvironmentPanel::editRecord(QLatin1StringView list,
                                       qsizetype index,
                                       QLatin1StringView key,
                                       const QJsonValue& value)
{
    if (mIsRebuilding == true || index < 0)
    {
        return;
    }
    QJsonObject draft = mDraft;
    QJsonArray records = draft.value(list).toArray();
    QJsonObject record = records[index].toObject();
    record.insert(key, value);
    records[index] = record;
    draft.insert(list, records);
    editDraft(draft);
}

void WorldEnvironmentPanel::addRecord(QLatin1StringView list)
{
    QJsonObject draft = mDraft;
    QJsonArray records = draft.value(list).toArray();
    if (records.size() >= static_cast<qsizetype>(list == "presets"_L1     ? format::MAX_WEATHER_PRESETS
                                                 : list == "schedules"_L1 ? format::MAX_WEATHER_SCHEDULES
                                                                          : format::MAX_WEATHER_REGIONS))
    {
        ShowStatus(QStringLiteral("This climate already has the most %1 it can hold. Remove one first.").arg(list));
        return;
    }
    const qint64 id = GetNextId(records);
    const QString number = QString::number(id);
    QJsonObject record;
    if (list == "presets"_L1)
    {
        const qsizetype selected = getSelected(list);
        record = records[selected >= 0 ? selected : 0].toObject();
        record.insert("name"_L1, QStringLiteral("Preset %1").arg(number));
        record.insert("revision"_L1, 1);
    }
    else if (list == "schedules"_L1)
    {
        const qint64 preset = getRecords("presets"_L1).first().toObject().value("id"_L1).toInteger();
        record = {
            {"name"_L1, QStringLiteral("Schedule %1").arg(number)},
            {"loopStart"_L1, 0},
            {"entries"_L1,
             QJsonArray{QJsonObject{{"preset"_L1, preset}, {"hold"_L1, NEW_ENTRY_HOLD_TICKS}, {"blend"_L1, 0}}}},
        };
    }
    else
    {
        const QJsonObject domain = draft.value("domain"_L1).toObject();
        const float64 centerX = (domain.value("minimumX"_L1).toDouble() + domain.value("maximumX"_L1).toDouble()) / 2;
        const float64 centerZ = (domain.value("minimumZ"_L1).toDouble() + domain.value("maximumZ"_L1).toDouble()) / 2;
        const float64 halfWidth = (domain.value("maximumX"_L1).toDouble() - domain.value("minimumX"_L1).toDouble()) *
                                  NEW_REGION_DOMAIN_FRACTION / 2;
        const float64 halfDepth = (domain.value("maximumZ"_L1).toDouble() - domain.value("minimumZ"_L1).toDouble()) *
                                  NEW_REGION_DOMAIN_FRACTION / 2;
        record = {
            {"name"_L1, QStringLiteral("Region %1").arg(number)},
            {"priority"_L1, 1},
            {"schedule"_L1, draft.value("defaultSchedule"_L1).toInteger()},
            {"bounds"_L1,
             MakeBounds(centerX - halfWidth, centerZ - halfDepth, centerX + halfWidth, centerZ + halfDepth)},
            {"feather"_L1, qMin(halfWidth, halfDepth) * 2 * NEW_REGION_FEATHER_FRACTION},
        };
    }
    record.insert("id"_L1, id);
    records.append(record);
    draft.insert(list, records);
    mDraft = draft;
    rebuildFields();
    QComboBox* chooser = list == "presets"_L1 ? mPresets : list == "schedules"_L1 ? mSchedules : mRegions;
    chooser->setCurrentIndex(chooser->count() - 1);
    editDraft(draft);
}

void WorldEnvironmentPanel::removeRecord(QLatin1StringView list)
{
    const qsizetype index = getSelected(list);
    QJsonArray records = getRecords(list);
    if (index < 0)
    {
        return;
    }
    if (list != "regions"_L1 && records.size() <= 1)
    {
        ShowStatus(QStringLiteral("A climate needs at least one preset and one schedule. Add another before removing "
                                  "this one, or remove the climate."));
        return;
    }
    records.removeAt(index);
    QJsonObject draft = mDraft;
    draft.insert(list, records);
    mDraft = draft;
    rebuildFields();
    editDraft(draft);
}

void WorldEnvironmentPanel::validateDraft()
{
    mValidationError.clear();
    if (mHasDraft == true)
    {
        foundation::Array<foundation::uint8> bytes;
        QString error;
        if (TryCookWorldClimate(mDraft, bytes, error) == false)
        {
            mValidationError = error;
            ShowStatus(error);
        }
    }
    updateInspection();
}

void WorldEnvironmentPanel::updateInspection()
{
    mWindPreview = {};
    if (mHasDraft == false)
    {
        mInspection->clear();
        return;
    }
    if (mValidationError.isEmpty() == false)
    {
        mInspection->setText(QStringLiteral("Fix the climate to preview it: %1").arg(mValidationError));
        return;
    }
    foundation::Array<foundation::uint8> bytes;
    QString error;
    weather::Climate climate;
    weather::WeatherSimulation simulation;
    weather::WeatherSample sample;
    const foundation::uint32 ticksPerSecond = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
    if (TryCookWorldClimate(mDraft, bytes, error) == false ||
        weather::TryLoadClimate({bytes.GetData(), bytes.GetSize()}, climate) != format::WeatherFormatStatus::Success ||
        weather::WeatherSimulation::TryMount(climate, ticksPerSecond, 0, simulation) !=
            weather::WeatherSimulationStatus::Success)
    {
        mInspection->setText(QStringLiteral("The climate cannot be previewed. %1").arg(error));
        return;
    }
    mWindPreview = PreviewWorldWind(climate,
                                    static_cast<foundation::uint64>(mPreviewTick->value()),
                                    {mInspectX->value(), mInspectY->value(), mInspectZ->value()});
    const weather::WeatherSimulationStatus status =
        simulation.TryPreview(weather::WeatherPreviewMode::Authored,
                              static_cast<foundation::uint64>(mPreviewTick->value()),
                              mInspectX->value(),
                              mInspectZ->value(),
                              sample);
    if (status == weather::WeatherSimulationStatus::OutsideDomain)
    {
        mInspection->setText(QStringLiteral("The inspected position lies outside the climate domain. Move it inside "
                                            "the domain or enlarge the domain."));
        return;
    }
    if (status != weather::WeatherSimulationStatus::Success)
    {
        mInspection->setText(QStringLiteral("The climate cannot be previewed at this time."));
        return;
    }
    QStringList weights;
    for (const weather::WeatherRegionWeight& weight : sample.RegionWeights)
    {
        QString name = QStringLiteral("Default");
        for (const QJsonValue region : getRecords("regions"_L1))
        {
            if (region.toObject().value("id"_L1).toInteger() == weight.RegionId)
            {
                name = region.toObject().value("name"_L1).toString();
            }
        }
        weights.append(QStringLiteral("%1 %2").arg(name, FormatPercent(weight.Weight)));
    }
    const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    first_person::PlayableRain rain;
    if (TryReadWorldRain(mRainSettings, rain, error) == false)
    {
        mInspection->setText(error);
        return;
    }
    const bool isSheltered =
        weather::IsRainSheltered(rain.Shelter, {mInspectX->value(), mInspectY->value(), mInspectZ->value()});
    const weather::PrecipitationRates rates = weather::ResolvePrecipitation(sample.Channels);
    constexpr float64 RATE_SCALE = format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    const QString exposure =
        isSheltered == true
            ? u"Exposure under roof: rain 0 mm/h, snow 0 mm/h"_s
            : u"Outdoor rain exposure: %1 mm/h, snow %2 mm/h (water equivalent)"_s
                  .arg(static_cast<float64>(rates.Rain) / RATE_SCALE, 0, 'f', PRECIPITATION_CODE_DECIMALS)
                  .arg(static_cast<float64>(rates.Snow) / RATE_SCALE, 0, 'f', PRECIPITATION_CODE_DECIMALS);
    const format::ClimateHeaderRecord& header = climate.GetHeader();
    const QString season = DescribeWorldClimateSeason(mDraft, static_cast<foundation::uint64>(mPreviewTick->value()));
    const QString source =
        QStringLiteral("Authored preview · climate %1, revision %2 · tick %3 · World X %4 m, Z %5 m\n"
                       "Schedule only, excluding Play overrides.\n%6")
            .arg(header.ClimateId)
            .arg(header.ClimateRevision)
            .arg(sample.Tick)
            .arg(mInspectX->value(), 0, 'f', COORDINATE_DECIMALS)
            .arg(mInspectZ->value(), 0, 'f', COORDINATE_DECIMALS)
            .arg(season.isEmpty() == true ? QString{} : season + QStringLiteral("\n"));
    mInspection->setText(source +
                         QStringLiteral("At %1 s: %2\n%3 °C, humidity %4, cloud coverage %5, precipitation %6 mm/h\n"
                                        "Ground wind (%7, %8, %9) m/s, fog %10 /m")
                             .arg(static_cast<float64>(mPreviewTick->value()) / ticksPerSecond, 0, 'f', 1)
                             .arg(weights.join(", "_L1))
                             .arg(conditions.TemperatureCelsius, 0, 'f', 1)
                             .arg(FormatPercent(sample.Channels.Get(format::WeatherChannel::RelativeHumidity)))
                             .arg(FormatPercent(sample.Channels.Get(format::WeatherChannel::CloudCoverage)))
                             .arg(conditions.PrecipitationMillimetresPerHour, 0, 'f', PRECIPITATION_CODE_DECIMALS)
                             .arg(conditions.GroundWindWorld.X, 0, 'f', 1)
                             .arg(conditions.GroundWindWorld.Y, 0, 'f', 1)
                             .arg(conditions.GroundWindWorld.Z, 0, 'f', 1)
                             .arg(conditions.FogExtinctionPerMetre, 0, 'g', FOG_DECIMALS) +
                         QStringLiteral("\n") + exposure + QStringLiteral("\n") + mWindPreview.Text);
}

void WorldEnvironmentPanel::updateOrigins()
{
    mGenerator->ShowProvenance(mDraft);
    struct OriginView final
    {
        ClimateRecordOrigin* Origin;
        QLatin1StringView List;
    };
    for (const OriginView& view : {OriginView{mPresetOriginOrNull, "presets"_L1},
                                   OriginView{mScheduleOriginOrNull, "schedules"_L1},
                                   OriginView{mRegionOriginOrNull, "regions"_L1}})
    {
        const qsizetype index = getSelected(view.List);
        view.Origin->ShowRecord(mDraft,
                                index < 0 ? -1 : getRecords(view.List)[index].toObject().value("id"_L1).toInteger());
    }
}

void WorldEnvironmentPanel::requestGeneration(const WorldClimateRequest& request)
{
    const QString replaced = GetReplacedDefaultSchedule(GetDraft());
    if (replaced.isEmpty() == false)
    {
        QMessageBox confirmation(
            QMessageBox::Question,
            QStringLiteral("Generate Climate"),
            QStringLiteral("Generate a seasonal climate beside your own? The default schedule changes from “%1” to the "
                           "generated seasons. Your own records stay as they are: presets %2, schedules %3, "
                           "regions %4.")
                .arg(replaced)
                .arg(getRecords("presets"_L1).size())
                .arg(getRecords("schedules"_L1).size())
                .arg(getRecords("regions"_L1).size()),
            QMessageBox::Cancel,
            this);
        QPushButton* generate =
            confirmation.addButton(QStringLiteral("Generate and Change Default"), QMessageBox::AcceptRole);
        generate->setObjectName(QStringLiteral("worldClimateConfirmGenerate"));
        confirmation.setDefaultButton(QMessageBox::Cancel);
        confirmation.exec();
        if (confirmation.clickedButton() != generate)
        {
            return;
        }
    }
    Q_EMIT GenerationRequested(request);
}

void WorldEnvironmentPanel::confirmRemoval()
{
    if (mHasDraft == false)
    {
        return;
    }
    const QJsonObject climate = mDraft;
    QMessageBox confirmation(QMessageBox::Question,
                             QStringLiteral("Remove Climate"),
                             QStringLiteral("Remove this World's climate, with its %1 presets, %2 schedules and %3 "
                                            "regions? The World will have no weather. Undo restores it.")
                                 .arg(climate.value("presets"_L1).toArray().size())
                                 .arg(climate.value("schedules"_L1).toArray().size())
                                 .arg(climate.value("regions"_L1).toArray().size()),
                             QMessageBox::Cancel,
                             this);
    QPushButton* remove = confirmation.addButton(QStringLiteral("Remove Climate"), QMessageBox::AcceptRole);
    remove->setObjectName(QStringLiteral("worldEnvironmentConfirmRemove"));
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != remove)
    {
        return;
    }
    Q_EMIT ApplyRequested(QJsonValue::Undefined);
}
} // namespace ludus::editor
