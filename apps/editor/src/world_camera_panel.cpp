#include "internal/world_camera_panel.h"

#include "design_tokens.h"
#include "internal/inspector_fields.h"

#include <ludus/content/camera_source/physical_camera_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyle>
#include <QVBoxLayout>

#include <string_view>

namespace ludus::editor
{
namespace
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
using camera::PhysicalCameraSetting;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::usize;

/// Correlated colour temperature a new white balance starts at: daylight, close to the output white.
constexpr float32 DAYLIGHT_TEMPERATURE_KELVIN = 6500.0F;
/// Exposures up to this many seconds are shown as a fraction of a second, as cameras label them.
constexpr float64 LONGEST_FRACTION_SECONDS = 0.5;
/// Significant digits of a derived value.
constexpr int32 DERIVED_DIGITS = 4;
/// Significant digits of an authored angle, which is stored in radians and shown in degrees.
constexpr int32 ANGLE_DIGITS = 6;
constexpr int32 CUSTOM_FORMAT_INDEX = 0;
/// Characters of a choice that stay readable in the narrowest dock; longer ones are elided there.
constexpr int32 MINIMUM_CHOICE_CHARACTERS = 8;
/// Largest magnitude a field passes on for validation: beyond every setting's range and inside float32.
constexpr float64 LARGEST_ENTRY = 1.0e30;

QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}
QString FormatDerived(float32 value)
{
    return QString::number(static_cast<float64>(value), 'g', DERIVED_DIGITS);
}
bool IsAngle(PhysicalCameraSetting setting) noexcept
{
    return setting == PhysicalCameraSetting::VerticalFov || setting == PhysicalCameraSetting::BladeRotation;
}
bool IsTime(PhysicalCameraSetting setting) noexcept
{
    return setting == PhysicalCameraSetting::ExposureTime || setting == PhysicalCameraSetting::MinimumExposureTime ||
           setting == PhysicalCameraSetting::MaximumExposureTime ||
           setting == PhysicalCameraSetting::OverrideExposureTime;
}

/// The number a field edits. BladeCount, the only integer, is read and written by the callers.
float32* GetNumberOrNull(camera::PhysicalCameraSettings& inoutSettings, PhysicalCameraSetting setting) noexcept
{
    switch (setting)
    {
        case PhysicalCameraSetting::SensorWidth:
            return &inoutSettings.Sensor.WidthMillimetres;
        case PhysicalCameraSetting::SensorHeight:
            return &inoutSettings.Sensor.HeightMillimetres;
        case PhysicalCameraSetting::AnamorphicSqueeze:
            return &inoutSettings.Sensor.AnamorphicSqueeze;
        case PhysicalCameraSetting::VerticalFov:
            return &inoutSettings.Lens.VerticalFov;
        case PhysicalCameraSetting::FocalLength:
            return &inoutSettings.Lens.FocalLengthMillimetres;
        case PhysicalCameraSetting::FNumber:
            return &inoutSettings.Lens.FNumber;
        case PhysicalCameraSetting::TStop:
            return &inoutSettings.Lens.TStop;
        case PhysicalCameraSetting::FocusDistance:
            return &inoutSettings.Lens.FocusDistance;
        case PhysicalCameraSetting::BladeRotation:
            return &inoutSettings.Lens.BladeRotation;
        case PhysicalCameraSetting::ExposureTime:
            return &inoutSettings.Shutter.ExposureTimeSeconds;
        case PhysicalCameraSetting::ShutterAngle:
            return &inoutSettings.Shutter.AngleDegrees;
        case PhysicalCameraSetting::FrameRate:
            return &inoutSettings.Shutter.FrameRate;
        case PhysicalCameraSetting::ShutterOffset:
            return &inoutSettings.Shutter.OffsetSeconds;
        case PhysicalCameraSetting::Iso:
            return &inoutSettings.Sensitivity.Iso;
        case PhysicalCameraSetting::ExposureCompensation:
            return &inoutSettings.Sensitivity.CompensationStops;
        case PhysicalCameraSetting::ManualExposureValue100:
            return &inoutSettings.Exposure.ManualExposureValue100;
        case PhysicalCameraSetting::MinimumFNumber:
            return &inoutSettings.Exposure.MinimumFNumber;
        case PhysicalCameraSetting::MaximumFNumber:
            return &inoutSettings.Exposure.MaximumFNumber;
        case PhysicalCameraSetting::MinimumExposureTime:
            return &inoutSettings.Exposure.MinimumExposureTimeSeconds;
        case PhysicalCameraSetting::MaximumExposureTime:
            return &inoutSettings.Exposure.MaximumExposureTimeSeconds;
        case PhysicalCameraSetting::MinimumIso:
            return &inoutSettings.Exposure.MinimumIso;
        case PhysicalCameraSetting::MaximumIso:
            return &inoutSettings.Exposure.MaximumIso;
        case PhysicalCameraSetting::WhiteTemperature:
            return &inoutSettings.WhiteBalance.TemperatureKelvin;
        case PhysicalCameraSetting::WhiteTint:
            return &inoutSettings.WhiteBalance.TintDuv;
        case PhysicalCameraSetting::OverrideFNumber:
            return &inoutSettings.Effects.OverrideFNumber;
        case PhysicalCameraSetting::OverrideExposureTime:
            return &inoutSettings.Effects.OverrideExposureTimeSeconds;
        case PhysicalCameraSetting::MetresPerWorldUnit:
            return &inoutSettings.MetresPerWorldUnit;
        default:
            return nullptr;
    }
}

/// The shortest decimal that reads back as value, without an exponent.
QString FormatDecimal(float32 value)
{
    return QString::number(content::camera_source::GetShortestDecimal(value), 'f', QLocale::FloatingPointShortest);
}

/// Seconds as a camera labels them: "1/60" when that names exactly the stored time, otherwise a decimal.
QString FormatSeconds(float32 seconds)
{
    const float64 wide = static_cast<float64>(seconds);
    if (wide > 0 && wide <= LONGEST_FRACTION_SECONDS)
    {
        const float64 denominator = math::Floor(1 / wide + 0.5);
        if (static_cast<float32>(1 / denominator) == seconds)
        {
            return QStringLiteral("1/%1").arg(denominator, 0, 'f', 0);
        }
    }
    return FormatDecimal(seconds);
}

QString FormatNumber(const camera::PhysicalCameraSettings& settings, PhysicalCameraSetting setting)
{
    if (setting == PhysicalCameraSetting::BladeCount)
    {
        return QString::number(settings.Lens.BladeCount);
    }
    camera::PhysicalCameraSettings copy = settings;
    const float32* valueOrNull = GetNumberOrNull(copy, setting);
    LUDUS_ASSERT(valueOrNull != nullptr);
    if (IsAngle(setting) == true)
    {
        return QString::number(static_cast<float64>(math::RadiansToDegrees(*valueOrNull)), 'g', ANGLE_DIGITS);
    }
    return IsTime(setting) == true ? FormatSeconds(*valueOrNull) : FormatDecimal(*valueOrNull);
}

/// Read a decimal, or a fraction such as "1/60", in the C locale.
bool TryParseNumber(const QString& text, float64& outValue)
{
    const QStringList parts = text.split(QLatin1Char('/'));
    bool isNumerator = false;
    bool isDenominator = true;
    const float64 numerator = parts.constFirst().trimmed().toDouble(&isNumerator);
    const float64 denominator = parts.size() == 2 ? parts.constLast().trimmed().toDouble(&isDenominator) : 1.0;
    if (parts.size() > 2 || isNumerator == false || isDenominator == false || denominator == 0 ||
        math::IsFinite(numerator / denominator) == false)
    {
        return false;
    }
    outValue = numerator / denominator;
    return true;
}

/// Show the choice whose item carries value, without reporting it as an edit.
void SelectData(QComboBox& inoutCombo, int32 value)
{
    const QSignalBlocker blocker(inoutCombo);
    inoutCombo.setCurrentIndex(inoutCombo.findData(value));
}
template <typename Enumeration>
Enumeration GetChoice(const QComboBox& combo)
{
    return static_cast<Enumeration>(combo.currentData().toInt());
}
template <typename Enumeration>
void AddChoice(QComboBox& inoutCombo, const char* label, Enumeration value, const char* toolTip)
{
    inoutCombo.addItem(QString::fromUtf8(label), static_cast<int32>(value));
    inoutCombo.setItemData(inoutCombo.count() - 1, QString::fromUtf8(toolTip), Qt::ToolTipRole);
}
QComboBox* MakeChoice(const char* objectName, const char* accessibleName, QWidget* parent)
{
    QComboBox* combo = new QComboBox(parent);
    combo->setObjectName(QString::fromUtf8(objectName));
    combo->setAccessibleName(QString::fromUtf8(accessibleName));
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(MINIMUM_CHOICE_CHARACTERS);
    return combo;
}
QLabel* AddDerivedRow(QFormLayout& inoutForm, const char* label, const char* objectName, const char* toolTip)
{
    QLabel* value = new QLabel(inoutForm.parentWidget());
    value->setObjectName(QString::fromUtf8(objectName));
    value->setTextFormat(Qt::PlainText);
    value->setWordWrap(true);
    value->setToolTip(QString::fromUtf8(toolTip));
    MarkReadOnlyValue(*value);
    inoutForm.addRow(QString::fromUtf8(label), value);
    return value;
}
} // namespace

WorldCameraPanel::WorldCameraPanel(QWidget* parentOrNull)
    : QWidget(parentOrNull), mContent(new QWidget(this)), mEmpty(new QWidget(this)), mEmptyText(new QLabel(mEmpty)),
      mSetStartView(new QPushButton(QStringLiteral("Set start view from this view"), mEmpty)),
      mStatus(new QLabel(this)), mPreset(MakeChoice("worldCameraPreset", "Camera preset", this)),
      mMode(MakeChoice("worldCameraMode", "Camera mode", this)),
      mSensorFormat(MakeChoice("worldCameraSensorFormat", "Sensor format", this)),
      mGateFit(MakeChoice("worldCameraGateFit", "Gate fit", this)),
      mIsFocusedAtInfinity(new QCheckBox(QStringLiteral("Focus at infinity"), this)),
      mPickFocus(new QPushButton(QStringLiteral("Pick focus in viewport"), this)),
      mShutterMode(MakeChoice("worldCameraShutterMode", "Shutter set by", this)),
      mExposurePolicy(MakeChoice("worldCameraExposurePolicy", "Exposure policy", this)),
      mExposurePriority(MakeChoice("worldCameraExposurePriority", "Exposure priority", this)),
      mHasWhiteBalance(new QCheckBox(QStringLiteral("Adapt the white point"), this)),
      mDepthOfField(MakeChoice("worldCameraDepthOfField", "Depth of field", this)),
      mMotionBlur(MakeChoice("worldCameraMotionBlur", "Motion blur", this))
{
    setObjectName(QStringLiteral("worldCameraPanel"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    mStatus->setObjectName(QStringLiteral("worldCameraStatus"));
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(true);
    mStatus->hide();
    layout->addWidget(mStatus);

    QVBoxLayout* emptyLayout = new QVBoxLayout(mEmpty);
    mEmptyText->setObjectName(QStringLiteral("worldCameraEmptyText"));
    mEmptyText->setWordWrap(true);
    mSetStartView->setObjectName(QStringLiteral("worldCameraSetStartView"));
    emptyLayout->addWidget(mEmptyText);
    emptyLayout->addWidget(mSetStartView, 0, Qt::AlignLeft);
    connect(mSetStartView, &QPushButton::clicked, this, &WorldCameraPanel::StartViewRequested);

    QVBoxLayout* contentLayout = new QVBoxLayout(mContent);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    addDerivedGroup();
    addLensGroups();
    addExposureGroups();

    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    QWidget* scrolled = new QWidget(scroll);
    QVBoxLayout* scrolledLayout = new QVBoxLayout(scrolled);
    scrolledLayout->addWidget(mEmpty);
    scrolledLayout->addWidget(mContent);
    scrolledLayout->addStretch();
    scroll->setWidget(scrolled);
    layout->addWidget(scroll, 1);
    SetCamera(WorldCameraAvailability::NoScene, {});
}

QFormLayout* WorldCameraPanel::addGroup(const QString& title)
{
    QGroupBox* group = new QGroupBox(title, mContent);
    QFormLayout* form = new QFormLayout(group);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    // The tab shares a narrow dock: a field that does not fit beside its label moves below it.
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mContent->layout()->addWidget(group);
    mForms.append(form);
    return form;
}

void WorldCameraPanel::addNumber(QFormLayout& inoutForm,
                                 PhysicalCameraSetting setting,
                                 const QString& label,
                                 const QString& objectName,
                                 const QString& toolTip)
{
    QLineEdit* edit = new QLineEdit(inoutForm.parentWidget());
    edit->setObjectName(objectName);
    edit->setAccessibleName(label);
    edit->setToolTip(toolTip);
    inoutForm.addRow(label, edit);
    const NumberField field{ .Setting = setting, .Label = label, .EditOrNull = edit };
    mNumbers.append(field);
    connect(edit, &QLineEdit::editingFinished, this, [this, field]() { commitNumber(field); });
}

void WorldCameraPanel::addDerivedGroup()
{
    QFormLayout* camera = addGroup(QStringLiteral("Camera"));
    const foundation::BorrowedView<const camera::CameraPreset> presets = camera::GetCameraPresets();
    for (usize index = 0; index < presets.GetSize(); ++index)
    {
        mPreset->addItem(ToText(presets[index].Name));
        mPreset->setItemData(static_cast<int32>(index), ToText(presets[index].Description), Qt::ToolTipRole);
    }
    mPreset->setPlaceholderText(QStringLiteral("Apply a preset…"));
    mPreset->setToolTip(QStringLiteral("Copy a preset's settings into this camera. The focus distance and world "
                                       "scale stay, and so does the field of view unless the preset has its own "
                                       "focal length."));
    camera->addRow(QStringLiteral("Preset"), mPreset);
    connect(mPreset, &QComboBox::activated, this, &WorldCameraPanel::applyPreset);
    AddChoice(*mMode,
              "Simple",
              camera::CameraFieldOfViewAuthority::VerticalFov,
              "Set the vertical field of view; the focal length follows from the sensor.");
    AddChoice(*mMode,
              "Physical",
              camera::CameraFieldOfViewAuthority::FocalLength,
              "Set the focal length; the field of view follows from the sensor.");
    camera->addRow(QStringLiteral("Mode"), mMode);
    connect(mMode, &QComboBox::activated, this, [this]() {
        camera::PhysicalCameraSettings candidate = mSettings;
        if (camera::TrySetFieldOfViewAuthority(mSettings,
                                               mViewportAspect,
                                               GetChoice<camera::CameraFieldOfViewAuthority>(*mMode),
                                               candidate) == camera::CameraStatus::Success)
        {
            requestEdit(candidate);
        }
    });

    QFormLayout* derived = addGroup(QStringLiteral("Derived values"));
    mFieldOfViewOrNull = AddDerivedRow(*derived,
                                       "Field of view",
                                       "worldCameraFieldOfView",
                                       "Horizontal and vertical angles the viewport shows.");
    mFocalLengthOrNull = AddDerivedRow(*derived, "Focal length", "worldCameraFocalLength", "For the chosen sensor.");
    mApertureDiameterOrNull = AddDerivedRow(*derived,
                                            "Aperture diameter",
                                            "worldCameraApertureDiameter",
                                            "Focal length divided by the f-number.");
    mExposureValueOrNull =
        AddDerivedRow(*derived,
                      "EV100",
                      "worldCameraExposureValue",
                      "Exposure value at ISO 100 from aperture, shutter, ISO and compensation, or the "
                      "manual value.");
    mShutterOrNull = AddDerivedRow(*derived,
                                   "Shutter",
                                   "worldCameraShutter",
                                   "Exposure time, and the angle it opens for at the frame rate.");
    mHyperfocalOrNull =
        AddDerivedRow(*derived,
                      "Hyperfocal distance",
                      "worldCameraHyperfocal",
                      "Focus here to keep everything from half this distance to infinity acceptably sharp.");
    mFocusRangeOrNull = AddDerivedRow(*derived,
                                      "Acceptable focus",
                                      "worldCameraFocusRange",
                                      "Distances whose blur circle stays below 1/1500 of the sensor diagonal.");
}

void WorldCameraPanel::addLensGroups()
{
    using enum PhysicalCameraSetting;
    QFormLayout* lens = addGroup(QStringLiteral("Lens"));
    addNumber(*lens,
              VerticalFov,
              QStringLiteral("Vertical field of view (°)"),
              QStringLiteral("worldCameraVerticalFov"),
              QStringLiteral("The camera's whole vertical angle, in degrees."));
    addNumber(*lens,
              FocalLength,
              QStringLiteral("Focal length (mm)"),
              QStringLiteral("worldCameraFocalLengthEdit"),
              QStringLiteral("Longer lenses show a narrower view."));
    addNumber(*lens,
              FNumber,
              QStringLiteral("F-number"),
              QStringLiteral("worldCameraFNumber"),
              QStringLiteral("Focal length divided by aperture diameter. Smaller is brighter with less in focus."));
    addNumber(*lens,
              TStop,
              QStringLiteral("T-stop"),
              QStringLiteral("worldCameraTStop"),
              QStringLiteral("Light the lens transmits, used for exposure only. 0 uses the f-number."));
    mIsFocusedAtInfinity->setObjectName(QStringLiteral("worldCameraFocusInfinity"));
    lens->addRow(QStringLiteral("Focus"), mIsFocusedAtInfinity);
    connect(mIsFocusedAtInfinity, &QCheckBox::clicked, this, [this](bool isChecked) {
        camera::PhysicalCameraSettings candidate = mSettings;
        candidate.Lens.IsFocusedAtInfinity = isChecked;
        candidate.Lens.FocusDistance = isChecked == true ? 0 : camera::DEFAULT_FOCUS_DISTANCE;
        requestEdit(candidate);
    });
    addNumber(*lens,
              FocusDistance,
              QStringLiteral("Focus distance"),
              QStringLiteral("worldCameraFocusDistance"),
              QStringLiteral("World units from the camera to the plane of focus, along the view. This focuses the "
                             "lens; the viewport's Orbit distance only moves the point navigation turns around."));
    mPickFocus->setObjectName(QStringLiteral("worldCameraPickFocus"));
    mPickFocus->setToolTip(QStringLiteral("Click a surface in the viewport to focus the camera on it."));
    lens->addRow(QString(), mPickFocus);
    connect(mPickFocus, &QPushButton::clicked, this, &WorldCameraPanel::FocusPickRequested);
    addNumber(*lens,
              BladeCount,
              QStringLiteral("Aperture blades"),
              QStringLiteral("worldCameraBladeCount"),
              QStringLiteral("Edges of the aperture, 3 to 32. 0 is a circle."));
    addNumber(*lens,
              BladeRotation,
              QStringLiteral("Blade rotation (°)"),
              QStringLiteral("worldCameraBladeRotation"),
              QStringLiteral("Turns the aperture polygon, from the image's right towards its top."));

    QFormLayout* sensor = addGroup(QStringLiteral("Sensor"));
    mSensorFormat->addItem(QStringLiteral("Custom"));
    const foundation::BorrowedView<const camera::CameraSensorFormat> formats = camera::GetCameraSensorFormats();
    for (usize index = 0; index < formats.GetSize(); ++index)
    {
        mSensorFormat->addItem(ToText(formats[index].Name));
        mSensorFormat->setItemData(mSensorFormat->count() - 1, ToText(formats[index].Source), Qt::ToolTipRole);
    }
    sensor->addRow(QStringLiteral("Format"), mSensorFormat);
    connect(mSensorFormat, &QComboBox::activated, this, &WorldCameraPanel::applySensorFormat);
    addNumber(*sensor,
              SensorWidth,
              QStringLiteral("Width (mm)"),
              QStringLiteral("worldCameraSensorWidth"),
              QStringLiteral("Sensor width before desqueeze."));
    addNumber(*sensor,
              SensorHeight,
              QStringLiteral("Height (mm)"),
              QStringLiteral("worldCameraSensorHeight"),
              QStringLiteral("Sensor height."));
    AddChoice(*mGateFit, "Vertical", camera::CameraGateFit::Vertical, "The sensor's height spans the viewport's.");
    AddChoice(*mGateFit, "Horizontal", camera::CameraGateFit::Horizontal, "The sensor's width spans the viewport's.");
    AddChoice(*mGateFit, "Fill", camera::CameraGateFit::Fill, "Crop the sensor's longer side to fill the viewport.");
    AddChoice(*mGateFit, "Overscan", camera::CameraGateFit::Overscan, "Show the whole sensor and beyond one side.");
    sensor->addRow(QStringLiteral("Gate fit"), mGateFit);
    connect(mGateFit, &QComboBox::activated, this, [this]() {
        camera::PhysicalCameraSettings candidate = mSettings;
        candidate.Sensor.GateFit = GetChoice<camera::CameraGateFit>(*mGateFit);
        requestEdit(candidate);
    });
    addNumber(*sensor,
              AnamorphicSqueeze,
              QStringLiteral("Anamorphic squeeze"),
              QStringLiteral("worldCameraSqueeze"),
              QStringLiteral("Horizontal desqueeze factor. 1 is a spherical lens."));
    addNumber(*sensor,
              MetresPerWorldUnit,
              QStringLiteral("Metres per world unit"),
              QStringLiteral("worldCameraWorldScale"),
              QStringLiteral("Converts the lens and sensor millimetres to scene distances."));
}

void WorldCameraPanel::addExposureGroups()
{
    using enum PhysicalCameraSetting;
    QFormLayout* shutter = addGroup(QStringLiteral("Shutter"));
    AddChoice(*mShutterMode, "Exposure time", camera::CameraShutterAuthority::ExposureTime, "Seconds, such as 1/60.");
    AddChoice(*mShutterMode, "Shutter angle", camera::CameraShutterAuthority::Angle, "Degrees of the frame interval.");
    shutter->addRow(QStringLiteral("Set by"), mShutterMode);
    connect(mShutterMode, &QComboBox::activated, this, [this]() {
        camera::PhysicalCameraSettings candidate = mSettings;
        if (camera::TrySetShutterAuthority(mSettings,
                                           GetChoice<camera::CameraShutterAuthority>(*mShutterMode),
                                           candidate) == camera::CameraStatus::Success)
        {
            requestEdit(candidate);
            return;
        }
        showSettings();
        ShowError(QStringLiteral("This exposure lasts longer than one frame, so no shutter angle describes it. "
                                 "Shorten the exposure time or lower the frame rate first."));
    });
    addNumber(*shutter,
              ExposureTime,
              QStringLiteral("Exposure time (s)"),
              QStringLiteral("worldCameraExposureTime"),
              QStringLiteral("Seconds, as a decimal or a fraction such as 1/60."));
    addNumber(*shutter,
              ShutterAngle,
              QStringLiteral("Shutter angle (°)"),
              QStringLiteral("worldCameraShutterAngle"),
              QStringLiteral("360 is open for the whole frame; 180 for half of it."));
    addNumber(*shutter,
              FrameRate,
              QStringLiteral("Frame rate (fps)"),
              QStringLiteral("worldCameraFrameRate"),
              QStringLiteral("Capture rate that relates the shutter angle and the exposure time."));
    addNumber(*shutter,
              ShutterOffset,
              QStringLiteral("Shutter offset (s)"),
              QStringLiteral("worldCameraShutterOffset"),
              QStringLiteral("When the shutter opens, relative to the frame time."));

    QFormLayout* exposure = addGroup(QStringLiteral("Exposure"));
    AddChoice(*mExposurePolicy, "Metered", camera::CameraExposurePolicy::Metered, "The view meters the scene.");
    AddChoice(*mExposurePolicy,
              "Physical",
              camera::CameraExposurePolicy::Physical,
              "Aperture, shutter and ISO set the exposure.");
    AddChoice(*mExposurePolicy, "Manual EV100", camera::CameraExposurePolicy::Manual, "Set the exposure value.");
    exposure->addRow(QStringLiteral("Policy"), mExposurePolicy);
    connect(mExposurePolicy, &QComboBox::activated, this, [this]() {
        camera::PhysicalCameraSettings candidate = mSettings;
        candidate.Exposure.Policy = GetChoice<camera::CameraExposurePolicy>(*mExposurePolicy);
        candidate.Exposure.ManualExposureValue100 = 0;
        requestEdit(candidate);
    });
    AddChoice(*mExposurePriority, "Aperture", camera::CameraExposurePriority::Aperture, "Keep the f-number.");
    AddChoice(*mExposurePriority, "Shutter", camera::CameraExposurePriority::Shutter, "Keep the exposure time.");
    AddChoice(*mExposurePriority, "ISO", camera::CameraExposurePriority::Iso, "Keep the ISO.");
    exposure->addRow(QStringLiteral("Priority"), mExposurePriority);
    connect(mExposurePriority, &QComboBox::activated, this, [this]() {
        camera::PhysicalCameraSettings candidate = mSettings;
        candidate.Exposure.Priority = GetChoice<camera::CameraExposurePriority>(*mExposurePriority);
        requestEdit(candidate);
    });
    addNumber(*exposure,
              ManualExposureValue100,
              QStringLiteral("Manual EV100"),
              QStringLiteral("worldCameraManualExposure"),
              QStringLiteral("Higher values expose for brighter scenes."));
    addNumber(*exposure, Iso, QStringLiteral("ISO"), QStringLiteral("worldCameraIso"), QStringLiteral("Sensitivity."));
    addNumber(*exposure,
              ExposureCompensation,
              QStringLiteral("Compensation (stops)"),
              QStringLiteral("worldCameraCompensation"),
              QStringLiteral("Positive brightens the image."));
    const QString limit = QStringLiteral("Limit of what the meter may choose.");
    addNumber(*exposure,
              MinimumFNumber,
              QStringLiteral("Lowest f-number"),
              QStringLiteral("worldCameraMinimumFNumber"),
              limit);
    addNumber(*exposure,
              MaximumFNumber,
              QStringLiteral("Highest f-number"),
              QStringLiteral("worldCameraMaximumFNumber"),
              limit);
    addNumber(*exposure,
              MinimumExposureTime,
              QStringLiteral("Shortest time (s)"),
              QStringLiteral("worldCameraMinimumTime"),
              limit);
    addNumber(*exposure,
              MaximumExposureTime,
              QStringLiteral("Longest time (s)"),
              QStringLiteral("worldCameraMaximumTime"),
              limit);
    addNumber(*exposure, MinimumIso, QStringLiteral("Lowest ISO"), QStringLiteral("worldCameraMinimumIso"), limit);
    addNumber(*exposure, MaximumIso, QStringLiteral("Highest ISO"), QStringLiteral("worldCameraMaximumIso"), limit);

    QFormLayout* white = addGroup(QStringLiteral("White balance"));
    mHasWhiteBalance->setObjectName(QStringLiteral("worldCameraWhiteBalance"));
    white->addRow(mHasWhiteBalance);
    connect(mHasWhiteBalance, &QCheckBox::clicked, this, [this](bool isChecked) {
        camera::PhysicalCameraSettings candidate = mSettings;
        candidate.WhiteBalance =
        {
            .IsEnabled = isChecked,
            .TemperatureKelvin = isChecked == true ? DAYLIGHT_TEMPERATURE_KELVIN : 0,
        };
        requestEdit(candidate);
    });
    addNumber(*white,
              WhiteTemperature,
              QStringLiteral("Temperature (K)"),
              QStringLiteral("worldCameraTemperature"),
              QStringLiteral("Colour temperature of light that should look white."));
    addNumber(*white,
              WhiteTint,
              QStringLiteral("Tint (Duv)"),
              QStringLiteral("worldCameraTint"),
              QStringLiteral("Offset from blackbody colours: positive is green, negative magenta."));

    QFormLayout* effects = addGroup(QStringLiteral("Effects"));
    AddChoice(*mDepthOfField, "Off", camera::CameraEffectPolicy::Off, "Everything is in focus.");
    AddChoice(*mDepthOfField, "Physical", camera::CameraEffectPolicy::Physical, "Use the lens aperture.");
    AddChoice(*mDepthOfField, "Override", camera::CameraEffectPolicy::Override, "Use another f-number for defocus.");
    effects->addRow(QStringLiteral("Depth of field"), mDepthOfField);
    connect(mDepthOfField, &QComboBox::activated, this, [this]() {
        camera::PhysicalCameraSettings candidate = mSettings;
        candidate.Effects.DepthOfField = GetChoice<camera::CameraEffectPolicy>(*mDepthOfField);
        candidate.Effects.OverrideFNumber =
            candidate.Effects.DepthOfField == camera::CameraEffectPolicy::Override ? mSettings.Lens.FNumber : 0;
        requestEdit(candidate);
    });
    addNumber(*effects,
              OverrideFNumber,
              QStringLiteral("Defocus f-number"),
              QStringLiteral("worldCameraOverrideFNumber"),
              QStringLiteral("Shapes defocus only; the exposure keeps the lens f-number."));
    AddChoice(*mMotionBlur, "Off", camera::CameraEffectPolicy::Off, "The shutter is instantaneous.");
    AddChoice(*mMotionBlur, "Physical", camera::CameraEffectPolicy::Physical, "Use the exposure time.");
    AddChoice(*mMotionBlur, "Override", camera::CameraEffectPolicy::Override, "Use another interval for blur.");
    effects->addRow(QStringLiteral("Motion blur"), mMotionBlur);
    connect(mMotionBlur, &QComboBox::activated, this, [this]() {
        camera::PhysicalCameraSettings candidate = mSettings;
        candidate.Effects.MotionBlur = GetChoice<camera::CameraEffectPolicy>(*mMotionBlur);
        candidate.Effects.OverrideExposureTimeSeconds =
            candidate.Effects.MotionBlur == camera::CameraEffectPolicy::Override
                ? 1 / math::Max(mSettings.Shutter.FrameRate, 1.0F)
                : 0;
        requestEdit(candidate);
    });
    addNumber(*effects,
              OverrideExposureTime,
              QStringLiteral("Blur interval (s)"),
              QStringLiteral("worldCameraOverrideTime"),
              QStringLiteral("Shapes motion blur only; the exposure keeps the shutter's time."));
    QLabel* use = new QLabel(QStringLiteral("Reference captures use the field of view, aperture and focus. The other "
                                            "settings are stored with the World and recorded with each capture; the "
                                            "viewport does not draw them yet."),
                             mContent);
    use->setObjectName(QStringLiteral("worldCameraUse"));
    use->setWordWrap(true);
    use->setProperty("visualRole", QStringLiteral("secondary"));
    mContent->layout()->addWidget(use);
}

void WorldCameraPanel::SetCamera(WorldCameraAvailability availability, const PreviewStartView& view)
{
    camera::PhysicalCameraSettings settings = view.Physical;
    if (view.HasPhysicalSettings == false)
    {
        settings.Lens.VerticalFov = view.VerticalFov;
    }
    // The workspace shows its document again after every refresh. The same camera keeps its message and unfinished
    // text.
    if (mIsCameraShown == true && availability == mAvailability && settings == mSettings)
    {
        return;
    }
    mIsCameraShown = true;
    mAvailability = availability;
    const bool isEditable = availability == WorldCameraAvailability::Editable;
    mContent->setVisible(isEditable);
    mEmpty->setVisible(isEditable == false);
    mSetStartView->setVisible(availability == WorldCameraAvailability::NoCamera);
    mEmptyText->setText(availability == WorldCameraAvailability::NoCamera
                            ? QStringLiteral("This World's scene has no camera. Move the viewport to the view the "
                                             "World should open at, then set it.")
                            : QStringLiteral("Camera settings belong to an imported scene's camera, and this World "
                                             "has none. Import a scene to edit its camera."));
    mSettings = settings;
    ShowStatus({});
    showSettings();
}

void WorldCameraPanel::SetViewportAspect(float32 aspect)
{
    if (aspect != mViewportAspect)
    {
        mViewportAspect = aspect;
        showDerivedValues();
    }
}

void WorldCameraPanel::ShowStatus(const QString& message)
{
    mStatus->setProperty("visualRole", QStringLiteral("secondary"));
    mStatus->style()->unpolish(mStatus);
    mStatus->style()->polish(mStatus);
    mStatus->setText(message);
    mStatus->setVisible(message.isEmpty() == false);
}

void WorldCameraPanel::ShowError(const QString& message)
{
    mStatus->setProperty("visualRole", QStringLiteral("error"));
    mStatus->style()->unpolish(mStatus);
    mStatus->style()->polish(mStatus);
    mStatus->setText(message);
    mStatus->setVisible(message.isEmpty() == false);
}

void WorldCameraPanel::requestEdit(const camera::PhysicalCameraSettings& candidate)
{
    if (candidate == mSettings)
    {
        showSettings();
        return;
    }
    Q_EMIT SettingsEdited(candidate);
    // Choices of a refused edit return to the stored settings; the owner has already shown an accepted one.
    showSettings();
}

void WorldCameraPanel::commitNumber(const NumberField& field)
{
    if (mIsShowing == true || field.EditOrNull->isModified() == false)
    {
        return;
    }
    const QString text = field.EditOrNull->text();
    float64 value = 0;
    if (TryParseNumber(text, value) == false)
    {
        ShowError(QStringLiteral("%1: \"%2\" is not a number. Enter a decimal, or a fraction such as 1/60.")
                      .arg(field.Label, text));
        return;
    }
    camera::PhysicalCameraSettings candidate = mSettings;
    if (field.Setting == PhysicalCameraSetting::BladeCount)
    {
        const bool isCount =
            value == 0 || (value >= static_cast<float64>(camera::MIN_APERTURE_BLADES) &&
                           value <= static_cast<float64>(camera::MAX_APERTURE_BLADES) && value == math::Floor(value));
        if (isCount == false)
        {
            ShowError(QStringLiteral("%1: enter a whole number from %2 to %3, or 0 for a circular aperture.")
                          .arg(field.Label)
                          .arg(camera::MIN_APERTURE_BLADES)
                          .arg(camera::MAX_APERTURE_BLADES));
            return;
        }
        candidate.Lens.BladeCount = static_cast<uint32>(value);
    }
    else
    {
        float32* numberOrNull = GetNumberOrNull(candidate, field.Setting);
        LUDUS_ASSERT(numberOrNull != nullptr);
        // Longer text saturates here and is then refused with the setting's range.
        const float32 number = static_cast<float32>(math::Clamp(value, -LARGEST_ENTRY, LARGEST_ENTRY));
        *numberOrNull = IsAngle(field.Setting) == true ? math::DegreesToRadians(number) : number;
    }
    if (candidate == mSettings)
    {
        ShowStatus({});
        showSettings();
        return;
    }
    Q_EMIT SettingsEdited(candidate);
}

void WorldCameraPanel::applyPreset(int32 index)
{
    const foundation::BorrowedView<const camera::CameraPreset> presets = camera::GetCameraPresets();
    if (index < 0 || static_cast<usize>(index) >= presets.GetSize())
    {
        return;
    }
    camera::PhysicalCameraSettings candidate = presets[static_cast<usize>(index)].Settings;
    candidate.MetresPerWorldUnit = mSettings.MetresPerWorldUnit;
    if (candidate.Lens.IsFocusedAtInfinity == false)
    {
        candidate.Lens.IsFocusedAtInfinity = mSettings.Lens.IsFocusedAtInfinity;
        candidate.Lens.FocusDistance = mSettings.Lens.FocusDistance;
    }
    camera::PhysicalCameraSettings simple;
    if (candidate.Lens.Authority == camera::CameraFieldOfViewAuthority::VerticalFov &&
        camera::TrySetFieldOfViewAuthority(mSettings,
                                           mViewportAspect,
                                           camera::CameraFieldOfViewAuthority::VerticalFov,
                                           simple) == camera::CameraStatus::Success)
    {
        candidate.Lens.VerticalFov = simple.Lens.VerticalFov;
    }
    requestEdit(candidate);
}

void WorldCameraPanel::applySensorFormat(int32 index)
{
    const foundation::BorrowedView<const camera::CameraSensorFormat> formats = camera::GetCameraSensorFormats();
    const int32 format = index - 1;
    if (index == CUSTOM_FORMAT_INDEX || static_cast<usize>(format) >= formats.GetSize())
    {
        // Custom names the sizes below; choosing it only leads to them.
        getEdit(PhysicalCameraSetting::SensorWidth)->setFocus(Qt::OtherFocusReason);
        return;
    }
    camera::PhysicalCameraSettings candidate = mSettings;
    candidate.Sensor.WidthMillimetres = formats[static_cast<usize>(format)].WidthMillimetres;
    candidate.Sensor.HeightMillimetres = formats[static_cast<usize>(format)].HeightMillimetres;
    requestEdit(candidate);
}

QLineEdit* WorldCameraPanel::getEdit(PhysicalCameraSetting setting) const
{
    for (const NumberField& field : mNumbers)
    {
        if (field.Setting == setting)
        {
            return field.EditOrNull;
        }
    }
    LUDUS_UNREACHABLE();
}

void WorldCameraPanel::showSettings()
{
    mIsShowing = true;
    for (const NumberField& field : mNumbers)
    {
        field.EditOrNull->setText(FormatNumber(mSettings, field.Setting));
        field.EditOrNull->setModified(false);
        // A value wider than its field shows its leading digits, not its last ones.
        field.EditOrNull->setCursorPosition(0);
    }
    SelectData(*mMode, static_cast<int32>(mSettings.Lens.Authority));
    SelectData(*mGateFit, static_cast<int32>(mSettings.Sensor.GateFit));
    SelectData(*mShutterMode, static_cast<int32>(mSettings.Shutter.Authority));
    SelectData(*mExposurePolicy, static_cast<int32>(mSettings.Exposure.Policy));
    SelectData(*mExposurePriority, static_cast<int32>(mSettings.Exposure.Priority));
    SelectData(*mDepthOfField, static_cast<int32>(mSettings.Effects.DepthOfField));
    SelectData(*mMotionBlur, static_cast<int32>(mSettings.Effects.MotionBlur));
    mIsFocusedAtInfinity->setChecked(mSettings.Lens.IsFocusedAtInfinity);
    mHasWhiteBalance->setChecked(mSettings.WhiteBalance.IsEnabled);
    // A preset is copied into the camera, so none stays selected.
    const QSignalBlocker presetBlocker(mPreset);
    mPreset->setCurrentIndex(-1);
    const QSignalBlocker formatBlocker(mSensorFormat);
    int32 format = CUSTOM_FORMAT_INDEX;
    const foundation::BorrowedView<const camera::CameraSensorFormat> formats = camera::GetCameraSensorFormats();
    for (usize index = 0; index < formats.GetSize(); ++index)
    {
        if (formats[index].WidthMillimetres == mSettings.Sensor.WidthMillimetres &&
            formats[index].HeightMillimetres == mSettings.Sensor.HeightMillimetres)
        {
            format = static_cast<int32>(index) + 1;
            break;
        }
    }
    mSensorFormat->setCurrentIndex(format);
    mIsShowing = false;
    updateRows();
    showDerivedValues();
}

void WorldCameraPanel::updateRows()
{
    const auto setShown = [this](QWidget* field, bool isShown) {
        for (QFormLayout* form : mForms)
        {
            if (form->indexOf(field) >= 0)
            {
                form->setRowVisible(field, isShown);
            }
        }
    };
    using enum PhysicalCameraSetting;
    const bool isPhysical = mSettings.Lens.Authority == camera::CameraFieldOfViewAuthority::FocalLength;
    setShown(getEdit(VerticalFov), isPhysical == false);
    setShown(getEdit(FocalLength), isPhysical);
    // Each authored value is shown once: the derived block repeats only its counterpart.
    setShown(mFocalLengthOrNull, isPhysical == false);
    setShown(getEdit(FocusDistance), mSettings.Lens.IsFocusedAtInfinity == false);
    setShown(getEdit(BladeRotation), mSettings.Lens.BladeCount != 0);
    const bool isAngle = mSettings.Shutter.Authority == camera::CameraShutterAuthority::Angle;
    setShown(getEdit(ExposureTime), isAngle == false);
    setShown(getEdit(ShutterAngle), isAngle);
    const bool isMetered = mSettings.Exposure.Policy == camera::CameraExposurePolicy::Metered;
    setShown(mExposurePriority, isMetered);
    for (const PhysicalCameraSetting setting :
         {MinimumFNumber, MaximumFNumber, MinimumExposureTime, MaximumExposureTime, MinimumIso, MaximumIso})
    {
        setShown(getEdit(setting), isMetered);
    }
    setShown(getEdit(ManualExposureValue100), mSettings.Exposure.Policy == camera::CameraExposurePolicy::Manual);
    setShown(getEdit(WhiteTemperature), mSettings.WhiteBalance.IsEnabled);
    setShown(getEdit(WhiteTint), mSettings.WhiteBalance.IsEnabled);
    setShown(getEdit(OverrideFNumber), mSettings.Effects.DepthOfField == camera::CameraEffectPolicy::Override);
    setShown(getEdit(OverrideExposureTime), mSettings.Effects.MotionBlur == camera::CameraEffectPolicy::Override);
}

void WorldCameraPanel::showDerivedValues()
{
    constexpr camera::CameraLens LENS{ .Projection = camera::CameraProjection::PerspectiveInfinite };
    camera::PhysicalCameraResolution resolution;
    camera::PhysicalCameraDiagnostic diagnostic;
    if (camera::TryResolvePhysicalCamera(mSettings,
                                         LENS,
                                         { .ViewportAspect = mViewportAspect },
                                         resolution,
                                         diagnostic) != camera::CameraStatus::Success)
    {
        return;
    }
    const camera::PhysicalCameraReadout& readout = resolution.Readout;
    mFieldOfViewOrNull->setText(QStringLiteral("%1° × %2°")
                                    .arg(FormatDerived(math::RadiansToDegrees(readout.HorizontalFov)),
                                         FormatDerived(math::RadiansToDegrees(readout.VerticalFov))));
    mFocalLengthOrNull->setText(QStringLiteral("%1 mm").arg(FormatDerived(readout.FocalLengthMillimetres)));
    mApertureDiameterOrNull->setText(QStringLiteral("%1 mm").arg(FormatDerived(readout.ApertureDiameterMillimetres)));
    // Without a meter reading these are the authored settings' value, not what the metered view exposes at.
    mExposureValueOrNull->setText(
        mSettings.Exposure.Policy == camera::CameraExposurePolicy::Metered
            ? QStringLiteral("%1 before metering").arg(FormatDerived(readout.ExposureValue100))
            : FormatDerived(readout.ExposureValue100));
    mShutterOrNull->setText(
        QStringLiteral("%1 s · %2°")
            .arg(FormatSeconds(readout.ExposureTimeSeconds), FormatDerived(readout.ShutterAngleDegrees)));
    mHyperfocalOrNull->setText(FormatDerived(readout.HyperfocalDistance));
    mFocusRangeOrNull->setText(QStringLiteral("%1 to %2")
                                   .arg(FormatDerived(readout.NearFocusLimit),
                                        readout.IsFarFocusLimitInfinite == true
                                            ? QStringLiteral("infinity")
                                            : FormatDerived(readout.FarFocusLimit)));
}
} // namespace ludus::editor
