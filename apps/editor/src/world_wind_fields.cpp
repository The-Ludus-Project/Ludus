// Wind group of the Environment World tool. It edits the "wind" member of the World climate; the Environment tool owns
// the draft, its validation and its commit.
#include "internal/world_wind_fields.h"

#include "internal/world_climate.h"

#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace format = content::weather_format;
using foundation::float64;
using foundation::usize;

constexpr float64 MAX_COORDINATE_METRES =
    static_cast<float64>(format::MAX_DOMAIN_COORDINATE_CODE) / format::LENGTH_CODES_PER_METRE;
constexpr float64 MAX_COMPONENT_SPEED =
    static_cast<float64>(format::MAX_WIND_COMPONENT_CODE) / format::LENGTH_CODES_PER_METRE;
constexpr float64 MAX_RESULTANT_SPEED =
    static_cast<float64>(format::MAX_WIND_SPEED_CODE) / format::LENGTH_CODES_PER_METRE;
constexpr float64 MAX_RADIUS_METRES =
    static_cast<float64>(format::MAX_WIND_SOURCE_RADIUS_CODE) / format::LENGTH_CODES_PER_METRE;
/// Longest gust the cooker accepts, in metres.
constexpr float64 MAX_WAVELENGTH_METRES = 100000;
/// Range of a gust direction component. Only the ratio of the two components matters.
constexpr float64 MAX_DIRECTION_COMPONENT = 1000;
/// Shape of a new source: a gentle eastward draught, 20 m in radius with a 10 m falloff.
constexpr float64 NEW_SOURCE_RADIUS_METRES = 20;
constexpr float64 NEW_SOURCE_FALLOFF_METRES = 10;
constexpr float64 NEW_SOURCE_SPEED = 5;
constexpr int DECIMALS = 2;
constexpr int FRACTION_DECIMALS = 3;
constexpr qsizetype SCALAR = -1;

/// One numeric field: a member, or one component of a vector member.
struct NumberField final
{
    QLatin1StringView Key;
    const char* Label;
    float64 Minimum;
    float64 Maximum;
    int Decimals;
    const char* Suffix;
    qsizetype Component;
};

constexpr usize PROFILE_FIELD_COUNT = 3;
const foundation::StaticArray<NumberField, PROFILE_FIELD_COUNT> PROFILE_FIELDS{
    NumberField{"groundHeight"_L1,
                "Ground wind height",
                -MAX_COORDINATE_METRES,
                MAX_COORDINATE_METRES,
                DECIMALS,
                " m",
                SCALAR},
    NumberField{"cloudHeight"_L1,
                "Cloud wind height",
                -MAX_COORDINATE_METRES,
                MAX_COORDINATE_METRES,
                DECIMALS,
                " m",
                SCALAR},
    NumberField{"maximumSpeed"_L1, "Speed cap", 0, MAX_RESULTANT_SPEED, DECIMALS, " m/s", SCALAR},
};

constexpr usize GUST_FIELD_COUNT = 5;
const foundation::StaticArray<NumberField, GUST_FIELD_COUNT> GUST_FIELDS{
    NumberField{"strength"_L1, "Gust strength", 0, 1, FRACTION_DECIMALS, "", SCALAR},
    NumberField{"direction"_L1,
                "Gust direction X",
                -MAX_DIRECTION_COMPONENT,
                MAX_DIRECTION_COMPONENT,
                FRACTION_DECIMALS,
                "",
                0},
    NumberField{"direction"_L1,
                "Gust direction Z",
                -MAX_DIRECTION_COMPONENT,
                MAX_DIRECTION_COMPONENT,
                FRACTION_DECIMALS,
                "",
                1},
    NumberField{"travelSpeed"_L1, "Gust travel speed", 0, MAX_COMPONENT_SPEED, DECIMALS, " m/s", SCALAR},
    NumberField{"wavelength"_L1, "Gust wavelength", 1, MAX_WAVELENGTH_METRES, DECIMALS, " m", SCALAR},
};

constexpr usize SOURCE_FIELD_COUNT = 5;
const foundation::StaticArray<NumberField, SOURCE_FIELD_COUNT> SOURCE_FIELDS{
    NumberField{"center"_L1, "Center X", -MAX_COORDINATE_METRES, MAX_COORDINATE_METRES, DECIMALS, " m", 0},
    NumberField{"center"_L1, "Center Y", -MAX_COORDINATE_METRES, MAX_COORDINATE_METRES, DECIMALS, " m", 1},
    NumberField{"center"_L1, "Center Z", -MAX_COORDINATE_METRES, MAX_COORDINATE_METRES, DECIMALS, " m", 2},
    NumberField{"radius"_L1, "Radius", 0, MAX_RADIUS_METRES, DECIMALS, " m", SCALAR},
    NumberField{"falloff"_L1, "Falloff", 0, MAX_RADIUS_METRES, DECIMALS, " m", SCALAR},
};

constexpr usize DIRECTIONAL_FIELD_COUNT = 3;
const foundation::StaticArray<NumberField, DIRECTIONAL_FIELD_COUNT> DIRECTIONAL_FIELDS{
    NumberField{"velocity"_L1, "Velocity X", -MAX_COMPONENT_SPEED, MAX_COMPONENT_SPEED, DECIMALS, " m/s", 0},
    NumberField{"velocity"_L1, "Velocity Y", -MAX_COMPONENT_SPEED, MAX_COMPONENT_SPEED, DECIMALS, " m/s", 1},
    NumberField{"velocity"_L1, "Velocity Z", -MAX_COMPONENT_SPEED, MAX_COMPONENT_SPEED, DECIMALS, " m/s", 2},
};

constexpr usize RADIAL_FIELD_COUNT = 1;
const foundation::StaticArray<NumberField, RADIAL_FIELD_COUNT> RADIAL_FIELDS{
    NumberField{"speed"_L1, "Outward speed", -MAX_COMPONENT_SPEED, MAX_COMPONENT_SPEED, DECIMALS, " m/s", SCALAR},
};

/// Add a spin box for each field of a record.
/// @param change Called with the field's key and the member's new value.
template <usize Count, typename Change>
void AddNumberFields(QWidget* parent,
                     QFormLayout& inoutForm,
                     const foundation::StaticArray<NumberField, Count>& fields,
                     const QJsonObject& record,
                     const QString& namePrefix,
                     const Change& change)
{
    for (const NumberField& field : fields)
    {
        QDoubleSpinBox* spin = new QDoubleSpinBox(parent);
        spin->setObjectName(field.Component == SCALAR
                                ? namePrefix + field.Key
                                : QStringLiteral("%1%2:%3").arg(namePrefix, field.Key).arg(field.Component));
        spin->setRange(field.Minimum, field.Maximum);
        spin->setDecimals(field.Decimals);
        spin->setSuffix(QString::fromUtf8(field.Suffix));
        spin->setKeyboardTracking(false);
        const QJsonValue value = record.value(field.Key);
        spin->setValue(field.Component == SCALAR ? value.toDouble() : value.toArray()[field.Component].toDouble());
        inoutForm.addRow(QString::fromUtf8(field.Label), spin);
        QObject::connect(spin, &QDoubleSpinBox::valueChanged, parent, [change, field](float64 number) {
            change(field.Key, field.Component, number);
        });
    }
}

/// Replace one number of a record: a scalar member, or one component of a vector member.
QJsonObject WithNumber(QJsonObject record, QLatin1StringView key, qsizetype component, float64 number)
{
    if (component == SCALAR)
    {
        record.insert(key, number);
        return record;
    }
    QJsonArray vector = record.value(key).toArray();
    vector[component] = number;
    record.insert(key, vector);
    return record;
}

void ClearForm(QFormLayout& inoutForm)
{
    while (inoutForm.rowCount() > 0)
    {
        inoutForm.removeRow(0);
    }
}
} // namespace

WorldWindFields::WorldWindFields(QWidget* parentOrNull)
    : QWidget(parentOrNull), mProfileForm(new QFormLayout), mReset(new QPushButton(QStringLiteral("Reset Wind"), this)),
      mSources(new QComboBox(this)), mSourceFields(new QWidget(this)), mSourceForm(new QFormLayout(mSourceFields))
{
    setObjectName(QStringLiteral("worldEnvironmentWind"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QLabel* help = new QLabel(
        QStringLiteral("Presets set the wind at the ground and cloud heights; heights between them blend the two. A "
                       "gust slows and strengthens that wind as it travels across the World. Wind sources add their "
                       "own wind inside a sphere. Cloud wind alone carries the clouds."),
        this);
    help->setObjectName(QStringLiteral("worldEnvironmentWindHelp"));
    help->setWordWrap(true);
    help->setTextFormat(Qt::PlainText);
    layout->addWidget(help);
    layout->addLayout(mProfileForm);
    mReset->setObjectName(QStringLiteral("worldEnvironmentResetWind"));
    mReset->setToolTip(QStringLiteral("Remove the gust, the sources, the heights and the speed cap from this draft. "
                                      "Revert restores the World's wind."));
    layout->addWidget(mReset, 0, Qt::AlignLeft);

    QHBoxLayout* row = new QHBoxLayout;
    mSources->setObjectName(QStringLiteral("worldEnvironmentWindSourceChooser"));
    mSources->setPlaceholderText(QStringLiteral("No wind sources"));
    QPushButton* add = new QPushButton(QStringLiteral("Add Source"), this);
    add->setObjectName(QStringLiteral("worldEnvironmentAddWindSource"));
    QPushButton* remove = new QPushButton(QStringLiteral("Remove"), this);
    remove->setObjectName(QStringLiteral("worldEnvironmentRemoveWindSource"));
    row->addWidget(mSources, 1);
    row->addWidget(add);
    row->addWidget(remove);
    layout->addLayout(row);
    mSourceForm->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(mSourceFields);

    connect(mReset, &QPushButton::clicked, this, [this]() {
        SetWind({}, mNewSourceCenterWorld);
        Q_EMIT WindEdited({});
    });
    connect(mSources, &QComboBox::currentIndexChanged, this, &WorldWindFields::rebuildSourceFields);
    connect(add, &QPushButton::clicked, this, &WorldWindFields::addSource);
    connect(remove, &QPushButton::clicked, this, &WorldWindFields::removeSource);
}

void WorldWindFields::SetWind(const QJsonObject& wind, const foundation::math::Vector3d& newSourceCenterWorld)
{
    mNewSourceCenterWorld = newSourceCenterWorld;
    mHasWind = wind.isEmpty() == false;
    mWind = mHasWind == true ? wind : MakeDefaultWorldClimateWind();
    rebuildProfile();
    rebuildSources(mSources->currentIndex());
}

QJsonArray WorldWindFields::getSources() const
{
    return mWind.value("sources"_L1).toArray();
}

void WorldWindFields::rebuildProfile()
{
    ClearForm(*mProfileForm);
    mReset->setEnabled(mHasWind == true);
    const QString prefix = QStringLiteral("worldEnvironmentWind:");
    AddNumberFields(this,
                    *mProfileForm,
                    PROFILE_FIELDS,
                    mWind,
                    prefix,
                    [this](QLatin1StringView key, qsizetype component, float64 number) {
                        editWind(WithNumber(mWind, key, component, number));
                    });
    AddNumberFields(this,
                    *mProfileForm,
                    GUST_FIELDS,
                    mWind.value("gust"_L1).toObject(),
                    prefix,
                    [this](QLatin1StringView key, qsizetype component, float64 number) {
                        QJsonObject wind = mWind;
                        wind.insert("gust"_L1, WithNumber(wind.value("gust"_L1).toObject(), key, component, number));
                        editWind(wind);
                    });
}

void WorldWindFields::rebuildSources(int selected)
{
    {
        const QSignalBlocker blocker(mSources);
        mSources->clear();
        for (const QJsonValue source : getSources())
        {
            mSources->addItem(source.toObject().value("name"_L1).toString());
        }
        mSources->setCurrentIndex(mSources->count() == 0 ? -1 : qBound(0, selected, mSources->count() - 1));
    }
    rebuildSourceFields();
}

void WorldWindFields::rebuildSourceFields()
{
    ClearForm(*mSourceForm);
    const qsizetype index = mSources->currentIndex();
    if (index < 0 || index >= getSources().size())
    {
        return;
    }
    const QJsonObject source = getSources()[index].toObject();
    const bool isRadial = source.value("kind"_L1).toString() == "radial"_L1;
    QLineEdit* name = new QLineEdit(source.value("name"_L1).toString(), mSourceFields);
    name->setObjectName(QStringLiteral("worldEnvironmentWindSourceName"));
    name->setMaxLength(static_cast<int>(MAX_WORLD_CLIMATE_NAME_LENGTH));
    mSourceForm->addRow(QStringLiteral("Name"), name);
    connect(name, &QLineEdit::editingFinished, this, [this, index, name]() {
        const QString text = name->text().trimmed();
        if (text != getSources()[index].toObject().value("name"_L1).toString())
        {
            mSources->setItemText(static_cast<int>(index), text);
            editSource("name"_L1, text);
        }
    });
    QComboBox* kind = new QComboBox(mSourceFields);
    kind->setObjectName(QStringLiteral("worldEnvironmentWindSourceKind"));
    kind->addItems({QStringLiteral("Directional"), QStringLiteral("Radial")});
    kind->setCurrentIndex(isRadial == true ? 1 : 0);
    mSourceForm->addRow(QStringLiteral("Kind"), kind);
    // The change rebuilds this form, so let the chooser finish its own signal first.
    connect(
        kind,
        &QComboBox::currentIndexChanged,
        this,
        [this](int choice) { changeSourceKind(choice == 1); },
        Qt::QueuedConnection);
    const auto edit = [this, index](QLatin1StringView key, qsizetype component, float64 number) {
        editSource(key, WithNumber(getSources()[index].toObject(), key, component, number).value(key));
    };
    const QString prefix = QStringLiteral("worldEnvironmentWindSource:");
    AddNumberFields(mSourceFields, *mSourceForm, SOURCE_FIELDS, source, prefix, edit);
    if (isRadial == true)
    {
        AddNumberFields(mSourceFields, *mSourceForm, RADIAL_FIELDS, source, prefix, edit);
    }
    else
    {
        AddNumberFields(mSourceFields, *mSourceForm, DIRECTIONAL_FIELDS, source, prefix, edit);
    }
}

void WorldWindFields::editWind(const QJsonObject& wind)
{
    mWind = wind;
    mHasWind = true;
    mReset->setEnabled(true);
    Q_EMIT WindEdited(mWind);
}

void WorldWindFields::editSource(QLatin1StringView key, const QJsonValue& value)
{
    const qsizetype index = mSources->currentIndex();
    QJsonArray sources = getSources();
    if (index < 0 || index >= sources.size())
    {
        return;
    }
    QJsonObject source = sources[index].toObject();
    source.insert(key, value);
    sources[index] = source;
    QJsonObject wind = mWind;
    wind.insert("sources"_L1, sources);
    editWind(wind);
}

void WorldWindFields::changeSourceKind(bool isRadial)
{
    const qsizetype index = mSources->currentIndex();
    QJsonArray sources = getSources();
    if (index < 0 || index >= sources.size())
    {
        return;
    }
    QJsonObject source = sources[index].toObject();
    const QString kind = isRadial == true ? u"radial"_s : u"directional"_s;
    if (source.value("kind"_L1).toString() == kind)
    {
        return;
    }
    // Each kind has its own speed member, so the other one goes.
    source.insert("kind"_L1, kind);
    source.remove(isRadial == true ? "velocity"_L1 : "speed"_L1);
    if (isRadial == true)
    {
        source.insert("speed"_L1, NEW_SOURCE_SPEED);
    }
    else
    {
        source.insert("velocity"_L1, QJsonArray{NEW_SOURCE_SPEED, 0, 0});
    }
    sources[index] = source;
    QJsonObject wind = mWind;
    wind.insert("sources"_L1, sources);
    editWind(wind);
    rebuildSourceFields();
}

void WorldWindFields::addSource()
{
    QJsonArray sources = getSources();
    if (sources.size() >= static_cast<qsizetype>(format::MAX_WIND_SOURCES))
    {
        Q_EMIT Refused(QStringLiteral("This climate already has the most wind sources it can hold (%1). Remove one "
                                      "first.")
                           .arg(format::MAX_WIND_SOURCES));
        return;
    }
    qint64 id = 1;
    for (const QJsonValue source : sources)
    {
        id = qMax(id, source.toObject().value("id"_L1).toInteger() + 1);
    }
    sources.append(QJsonObject{
        {"id"_L1, id},
        {"name"_L1, QStringLiteral("Wind source %1").arg(id)},
        {"kind"_L1, u"directional"_s},
        {"center"_L1, QJsonArray{mNewSourceCenterWorld.X, mNewSourceCenterWorld.Y, mNewSourceCenterWorld.Z}},
        {"radius"_L1, NEW_SOURCE_RADIUS_METRES},
        {"falloff"_L1, NEW_SOURCE_FALLOFF_METRES},
        {"velocity"_L1, QJsonArray{NEW_SOURCE_SPEED, 0, 0}},
    });
    QJsonObject wind = mWind;
    wind.insert("sources"_L1, sources);
    mWind = wind;
    rebuildSources(static_cast<int>(sources.size()) - 1);
    editWind(wind);
}

void WorldWindFields::removeSource()
{
    const int index = mSources->currentIndex();
    QJsonArray sources = getSources();
    if (index < 0 || index >= sources.size())
    {
        Q_EMIT Refused(QStringLiteral("This climate has no wind source to remove. Add Source creates one."));
        return;
    }
    sources.removeAt(index);
    QJsonObject wind = mWind;
    wind.insert("sources"_L1, sources);
    mWind = wind;
    rebuildSources(index);
    editWind(wind);
}
} // namespace ludus::editor
