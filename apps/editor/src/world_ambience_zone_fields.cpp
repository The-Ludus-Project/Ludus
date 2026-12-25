#include "internal/world_ambience_zone_fields.h"

#include "design_tokens.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>

namespace ludus::editor
{
using namespace foundation;
namespace ambience = content::ambience;
using ambience::AmbienceZoneProperty;

namespace
{
constexpr int32 NUMBER_DECIMALS = 3;
constexpr float64 GAIN_STEP = 0.05;
constexpr int32 AXIS_COUNT = 3;
constexpr float64 LAST_HOUR = ambience::AMBIENCE_HOURS_PER_DAY - 0.001;
constexpr const char* AXIS_NAMES[AXIS_COUNT] = {"X", "Y", "Z"};

[[nodiscard]] math::Vector3d GetCorner(const QDoubleSpinBox* const* corners)
{
    return {corners[0]->value(), corners[1]->value(), corners[2]->value()};
}

/// Keep the exact saved number while the field still shows it rounded.
[[nodiscard]] float64 ReadNumber(const QDoubleSpinBox& field, float64 saved)
{
    const float64 tolerance = math::Pow(10.0, -static_cast<float64>(field.decimals()));
    return math::Abs(field.value() - saved) < tolerance / 2 ? saved : field.value();
}
} // namespace

WorldAmbienceZoneFields::WorldAmbienceZoneFields(const QStringList& musicIds, QWidget* parentOrNull)
    : QWidget(parentOrNull)
{
    setObjectName(QStringLiteral("worldAmbienceZoneFields"));
    mLayoutOrNull = new QFormLayout(this);
    mLayoutOrNull->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    mLayoutOrNull->setVerticalSpacing(design::SPACING_SMALL);
    buildFields();
    mCueOrNull->addItem(QString());
    mCueOrNull->addItems(musicIds);
    buildResponses();
    buildBox();
    ShowZone(nullptr);
}

QDoubleSpinBox*
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the object name, then the spoken label.
WorldAmbienceZoneFields::makeNumber(const QString& name, const QString& label, float64 minimum, float64 maximum)
{
    QDoubleSpinBox* field = new QDoubleSpinBox(this);
    field->setObjectName(name);
    field->setAccessibleName(label);
    field->setDecimals(NUMBER_DECIMALS);
    field->setRange(minimum, maximum);
    connect(field, &QDoubleSpinBox::valueChanged, this, [this]() {
        if (mIsShowing == false)
        {
            Q_EMIT Edited();
        }
    });
    return field;
}

void WorldAmbienceZoneFields::buildFields()
{
    const auto edited = [this]() {
        updateEnabled();
        if (mIsShowing == false)
        {
            Q_EMIT Edited();
        }
    };
    mSourceOrNull = new QLabel(this);
    mSourceOrNull->setObjectName(QStringLiteral("worldAmbienceZoneSource"));
    mSourceOrNull->setWordWrap(true);
    mLayoutOrNull->addRow(mSourceOrNull);
    mUseGeneratedOrNull = new QPushButton(QStringLiteral("Use Generated Values"), this);
    mUseGeneratedOrNull->setObjectName(QStringLiteral("worldAmbienceUseGenerated"));
    mUseGeneratedOrNull->setAutoDefault(false);
    mLayoutOrNull->addRow(mUseGeneratedOrNull);
    connect(mUseGeneratedOrNull, &QPushButton::clicked, this, &WorldAmbienceZoneFields::UseGeneratedRequested);
    mNameOrNull = new QLineEdit(this);
    mNameOrNull->setObjectName(QStringLiteral("worldAmbienceZoneName"));
    mLayoutOrNull->addRow(QStringLiteral("Name"), mNameOrNull);
    connect(mNameOrNull, &QLineEdit::textEdited, this, edited);
    mEnabledOrNull = new QCheckBox(QStringLiteral("Heard in Play"), this);
    mEnabledOrNull->setObjectName(QStringLiteral("worldAmbienceZoneEnabled"));
    mLayoutOrNull->addRow(mEnabledOrNull);
    connect(mEnabledOrNull, &QCheckBox::toggled, this, edited);
    mSilenceOrNull = new QCheckBox(QStringLiteral("Silent: quiet lower priorities without a cue"), this);
    mSilenceOrNull->setObjectName(QStringLiteral("worldAmbienceZoneSilence"));
    mLayoutOrNull->addRow(mSilenceOrNull);
    connect(mSilenceOrNull, &QCheckBox::toggled, this, edited);
    mCueOrNull = new QComboBox(this);
    mCueOrNull->setObjectName(QStringLiteral("worldAmbienceZoneCue"));
    mCueOrNull->setAccessibleName(QStringLiteral("Cue"));
    mCueOrNull->setEditable(true);
    mCueOrNull->setInsertPolicy(QComboBox::NoInsert);
    mCueOrNull->setToolTip(QStringLiteral("A looping stereo music ID saved in Audio content"));
    mCueOrNull->lineEdit()->setPlaceholderText(QStringLiteral("music/…"));
    mLayoutOrNull->addRow(QStringLiteral("Cue"), mCueOrNull);
    connect(mCueOrNull, &QComboBox::currentTextChanged, this, edited);
    mGainOrNull = makeNumber(QStringLiteral("worldAmbienceZoneGain"), QStringLiteral("Gain multiplier"), 0, 1);
    mGainOrNull->setSingleStep(GAIN_STEP);
    mLayoutOrNull->addRow(QStringLiteral("Gain multiplier"), mGainOrNull);
    mPriorityOrNull = new QSpinBox(this);
    mPriorityOrNull->setObjectName(QStringLiteral("worldAmbienceZonePriority"));
    mPriorityOrNull->setRange(0, static_cast<int32>(ambience::MAX_AMBIENCE_PRIORITY));
    mPriorityOrNull->setToolTip(QStringLiteral("Higher zones cover lower ones. Equal zones share."));
    mLayoutOrNull->addRow(QStringLiteral("Priority"), mPriorityOrNull);
    connect(mPriorityOrNull, &QSpinBox::valueChanged, this, edited);
    mFadeOrNull = new QSpinBox(this);
    mFadeOrNull->setObjectName(QStringLiteral("worldAmbienceZoneFade"));
    mFadeOrNull->setRange(static_cast<int32>(ambience::MIN_AMBIENCE_ZONE_FADE_MILLISECONDS),
                          static_cast<int32>(ambience::MAX_AMBIENCE_ZONE_FADE_MILLISECONDS));
    mFadeOrNull->setSuffix(QStringLiteral(" ms"));
    mFadeOrNull->setToolTip(QStringLiteral("Shortest time for a complete change"));
    mLayoutOrNull->addRow(QStringLiteral("Fade"), mFadeOrNull);
    connect(mFadeOrNull, &QSpinBox::valueChanged, this, edited);
    mTransmissionOrNull =
        makeNumber(QStringLiteral("worldAmbienceZoneTransmission"), QStringLiteral("Heard from outside"), 0, 1);
    mTransmissionOrNull->setSingleStep(GAIN_STEP);
    mTransmissionOrNull->setToolTip(QStringLiteral("Share of lower priorities still heard inside: 0 closes them out"));
    mLayoutOrNull->addRow(QStringLiteral("Heard from outside"), mTransmissionOrNull);
}

void WorldAmbienceZoneFields::buildResponses()
{
    const auto edited = [this]() {
        updateEnabled();
        if (mIsShowing == false)
        {
            Q_EMIT Edited();
        }
    };
    mHasHoursOrNull = new QCheckBox(QStringLiteral("Only at some hours"), this);
    mHasHoursOrNull->setObjectName(QStringLiteral("worldAmbienceZoneHasHours"));
    mLayoutOrNull->addRow(mHasHoursOrNull);
    connect(mHasHoursOrNull, &QCheckBox::toggled, this, edited);
    mStartHourOrNull =
        makeNumber(QStringLiteral("worldAmbienceZoneStartHour"), QStringLiteral("Start hour"), 0, LAST_HOUR);
    mEndHourOrNull = makeNumber(QStringLiteral("worldAmbienceZoneEndHour"), QStringLiteral("End hour"), 0, LAST_HOUR);
    mHourFadeOrNull = makeNumber(QStringLiteral("worldAmbienceZoneHourFade"),
                                 QStringLiteral("Hours to fade"),
                                 0,
                                 ambience::AMBIENCE_HOURS_PER_DAY / 2);
    mLayoutOrNull->addRow(QStringLiteral("From hour"), mStartHourOrNull);
    mLayoutOrNull->addRow(QStringLiteral("To hour"), mEndHourOrNull);
    mLayoutOrNull->addRow(QStringLiteral("Hours to fade"), mHourFadeOrNull);
    mHasWeatherOrNull = new QCheckBox(QStringLiteral("Follows the weather"), this);
    mHasWeatherOrNull->setObjectName(QStringLiteral("worldAmbienceZoneHasWeather"));
    mLayoutOrNull->addRow(mHasWeatherOrNull);
    connect(mHasWeatherOrNull, &QCheckBox::toggled, this, edited);
    mWeatherChannelOrNull = new QComboBox(this);
    mWeatherChannelOrNull->setObjectName(QStringLiteral("worldAmbienceZoneWeatherChannel"));
    // In the order of AmbienceWeatherChannel.
    mWeatherChannelOrNull->addItems({QStringLiteral("Rain and snow (mm/h)"), QStringLiteral("Wind (m/s)")});
    mLayoutOrNull->addRow(QStringLiteral("Weather"), mWeatherChannelOrNull);
    connect(mWeatherChannelOrNull, &QComboBox::currentIndexChanged, this, edited);
    mWeatherFromOrNull = makeNumber(QStringLiteral("worldAmbienceZoneWeatherFrom"),
                                    QStringLiteral("Silent at"),
                                    0,
                                    ambience::MAX_AMBIENCE_PRECIPITATION);
    mWeatherToOrNull = makeNumber(QStringLiteral("worldAmbienceZoneWeatherTo"),
                                  QStringLiteral("Full at"),
                                  0,
                                  ambience::MAX_AMBIENCE_PRECIPITATION);
    mLayoutOrNull->addRow(QStringLiteral("Silent at"), mWeatherFromOrNull);
    mLayoutOrNull->addRow(QStringLiteral("Full at"), mWeatherToOrNull);
}

void WorldAmbienceZoneFields::buildBox()
{
    mBoxOrNull = new QWidget(this);
    QGridLayout* grid = new QGridLayout(mBoxOrNull);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->addWidget(new QLabel(QStringLiteral("Smallest (m)"), mBoxOrNull), 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("Largest (m)"), mBoxOrNull), 0, 2);
    for (int32 axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const QString name = QString::fromLatin1(AXIS_NAMES[axis]);
        grid->addWidget(new QLabel(name, mBoxOrNull), axis + 1, 0);
        for (int32 side = 0; side < 2; ++side)
        {
            QDoubleSpinBox* field =
                makeNumber((side == 0 ? QStringLiteral("worldAmbienceZoneMinimum%1")
                                      : QStringLiteral("worldAmbienceZoneMaximum%1"))
                               .arg(name),
                           (side == 0 ? QStringLiteral("Smallest %1") : QStringLiteral("Largest %1")).arg(name),
                           -ambience::MAX_AMBIENCE_COORDINATE_METRES,
                           ambience::MAX_AMBIENCE_COORDINATE_METRES);
            mCorners[(side * AXIS_COUNT) + axis] = field;
            grid->addWidget(field, axis + 1, side + 1);
        }
    }
    mBoxFadeOrNull = makeNumber(QStringLiteral("worldAmbienceZoneBoxFade"),
                                QStringLiteral("Fade distance outside the box"),
                                0,
                                ambience::MAX_AMBIENCE_BOX_FADE_METRES);
    grid->addWidget(new QLabel(QStringLiteral("Fade outside (m)"), mBoxOrNull), AXIS_COUNT + 1, 1);
    grid->addWidget(mBoxFadeOrNull, AXIS_COUNT + 1, 2);
    mLayoutOrNull->addRow(mBoxOrNull);
}

void WorldAmbienceZoneFields::updateEnabled()
{
    mCueOrNull->setEnabled(mSilenceOrNull->isChecked() == false);
    mGainOrNull->setEnabled(mSilenceOrNull->isChecked() == false);
    for (QDoubleSpinBox* field : {mStartHourOrNull, mEndHourOrNull, mHourFadeOrNull})
    {
        field->setEnabled(mHasHoursOrNull->isChecked());
    }
    mWeatherChannelOrNull->setEnabled(mHasWeatherOrNull->isChecked());
    mWeatherFromOrNull->setEnabled(mHasWeatherOrNull->isChecked());
    mWeatherToOrNull->setEnabled(mHasWeatherOrNull->isChecked());
}

void WorldAmbienceZoneFields::ShowZone(const ambience::AmbienceZone* zoneOrNull)
{
    const ambience::AmbienceZone empty;
    const ambience::AmbienceZone& zone = zoneOrNull == nullptr ? empty : *zoneOrNull;
    mIsShowing = true;
    setEnabled(zoneOrNull != nullptr);
    const bool isGenerated = zone.Origin != ambience::AmbienceZoneOrigin::Author;
    QString source = QStringLiteral("Select a zone.");
    if (zoneOrNull != nullptr)
    {
        source = QStringLiteral("Added by hand. Generate never changes it.");
        if (isGenerated == true)
        {
            source = zone.Origin == ambience::AmbienceZoneOrigin::Water
                         ? QStringLiteral("Generated from the terrain's water.")
                         : QStringLiteral("Generated from a biome.");
            QStringList kept;
            for (uint32 i = 0; i < ambience::AMBIENCE_ZONE_PROPERTY_COUNT; ++i)
            {
                const AmbienceZoneProperty property = static_cast<AmbienceZoneProperty>(i);
                if (zone.IsOverridden(property) == true)
                {
                    const std::string_view name = ambience::GetAmbiencePropertyName(property);
                    kept.append(QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())));
                }
            }
            source += kept.isEmpty() == true
                          ? QStringLiteral(" Fields you change here stay when you generate again.")
                          : QStringLiteral(" Your changes stay: %1.").arg(kept.join(QStringLiteral(", ")));
        }
    }
    mSourceOrNull->setText(source);
    mUseGeneratedOrNull->setVisible(isGenerated);
    mUseGeneratedOrNull->setEnabled(zone.Overrides != 0);
    mNameOrNull->setText(QString::fromUtf8(zone.Name.GetView()));
    mEnabledOrNull->setChecked(zone.IsEnabled);
    mSilenceOrNull->setChecked(zone.IsSilence);
    mCueOrNull->setCurrentText(QString::fromUtf8(zone.Cue.View()));
    mGainOrNull->setValue(zone.Gain);
    mPriorityOrNull->setValue(static_cast<int32>(zone.Priority));
    mFadeOrNull->setValue(static_cast<int32>(zone.FadeMilliseconds));
    mTransmissionOrNull->setValue(zone.Transmission);
    mHasHoursOrNull->setChecked(zone.Hours.IsEnabled);
    mStartHourOrNull->setValue(zone.Hours.StartHour);
    mEndHourOrNull->setValue(zone.Hours.EndHour);
    mHourFadeOrNull->setValue(zone.Hours.FadeHours);
    mHasWeatherOrNull->setChecked(zone.Weather.IsEnabled);
    mWeatherChannelOrNull->setCurrentIndex(static_cast<int32>(zone.Weather.Channel));
    mWeatherFromOrNull->setValue(zone.Weather.From);
    mWeatherToOrNull->setValue(zone.Weather.To);
    mBoxOrNull->setVisible(zone.Shape == ambience::AmbienceShapeKind::Box);
    const float64 corners[CORNER_VALUE_COUNT] = {zone.Box.MinimumWorld.X,
                                                 zone.Box.MinimumWorld.Y,
                                                 zone.Box.MinimumWorld.Z,
                                                 zone.Box.MaximumWorld.X,
                                                 zone.Box.MaximumWorld.Y,
                                                 zone.Box.MaximumWorld.Z};
    for (usize i = 0; i < CORNER_VALUE_COUNT; ++i)
    {
        mCorners[i]->setValue(corners[i]);
    }
    mBoxFadeOrNull->setValue(zone.Box.FadeMetres);
    updateEnabled();
    mIsShowing = false;
}

void WorldAmbienceZoneFields::ApplyTo(ambience::AmbienceZone& inoutZone) const
{
    ambience::AmbienceZone& zone = inoutZone;
    const bool isGenerated = zone.Origin != ambience::AmbienceZoneOrigin::Author;
    const auto keep = [&zone, isGenerated](AmbienceZoneProperty property, bool hasChanged) {
        if (hasChanged == true && isGenerated == true)
        {
            zone.SetOverridden(property, true);
        }
    };
    const QByteArray name = mNameOrNull->text().toUtf8();
    const std::string_view nameView{name.constData(), static_cast<usize>(name.size())};
    if (zone.Name.GetView() != nameView && zone.Name.TryAssign(nameView) == StringStatus::Ok)
    {
        keep(AmbienceZoneProperty::Name, true);
    }
    keep(AmbienceZoneProperty::Enabled, zone.IsEnabled != mEnabledOrNull->isChecked());
    zone.IsEnabled = mEnabledOrNull->isChecked();
    keep(AmbienceZoneProperty::Silence, zone.IsSilence != mSilenceOrNull->isChecked());
    zone.IsSilence = mSilenceOrNull->isChecked();
    // A silent zone cannot name a cue.
    const QByteArray cue = zone.IsSilence == true ? QByteArray() : mCueOrNull->currentText().trimmed().toUtf8();
    const std::string_view cueView{cue.constData(), static_cast<usize>(cue.size())};
    if (zone.Cue.View() != cueView)
    {
        if (cueView.empty() == true)
        {
            zone.Cue = {};
            keep(AmbienceZoneProperty::Cue, true);
        }
        else if (zone.Cue.Set(cueView) == true)
        {
            keep(AmbienceZoneProperty::Cue, true);
        }
    }
    const float64 gain = ReadNumber(*mGainOrNull, zone.Gain);
    keep(AmbienceZoneProperty::Gain, gain != zone.Gain);
    zone.Gain = gain;
    const uint32 priority = static_cast<uint32>(mPriorityOrNull->value());
    keep(AmbienceZoneProperty::Priority, priority != zone.Priority);
    zone.Priority = priority;
    const uint32 fade = static_cast<uint32>(mFadeOrNull->value());
    keep(AmbienceZoneProperty::Fade, fade != zone.FadeMilliseconds);
    zone.FadeMilliseconds = fade;
    const float64 transmission = ReadNumber(*mTransmissionOrNull, zone.Transmission);
    keep(AmbienceZoneProperty::Transmission, transmission != zone.Transmission);
    zone.Transmission = transmission;
    const ambience::AmbienceHours hours
    {
        .IsEnabled = mHasHoursOrNull->isChecked(),
        .StartHour = ReadNumber(*mStartHourOrNull, zone.Hours.StartHour),
        .EndHour = ReadNumber(*mEndHourOrNull, zone.Hours.EndHour),
        .FadeHours = ReadNumber(*mHourFadeOrNull, zone.Hours.FadeHours),
    };
    keep(AmbienceZoneProperty::Hours,
         hours.IsEnabled != zone.Hours.IsEnabled || hours.StartHour != zone.Hours.StartHour ||
             hours.EndHour != zone.Hours.EndHour || hours.FadeHours != zone.Hours.FadeHours);
    zone.Hours = hours;
    const ambience::AmbienceWeather weather
    {
        .IsEnabled = mHasWeatherOrNull->isChecked(),
        .Channel = static_cast<ambience::AmbienceWeatherChannel>(mWeatherChannelOrNull->currentIndex()),
        .From = ReadNumber(*mWeatherFromOrNull, zone.Weather.From),
        .To = ReadNumber(*mWeatherToOrNull, zone.Weather.To),
    };
    keep(AmbienceZoneProperty::Weather,
         weather.IsEnabled != zone.Weather.IsEnabled || weather.Channel != zone.Weather.Channel ||
             weather.From != zone.Weather.From || weather.To != zone.Weather.To);
    zone.Weather = weather;
    if (zone.Shape == ambience::AmbienceShapeKind::Box)
    {
        zone.Box =
        {
            .MinimumWorld = GetCorner(mCorners),
            .MaximumWorld = GetCorner(mCorners + AXIS_COUNT),
            .FadeMetres = mBoxFadeOrNull->value(),
        };
    }
}
} // namespace ludus::editor
