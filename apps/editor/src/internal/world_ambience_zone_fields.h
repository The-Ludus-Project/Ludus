#pragma once

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/base/types.h>

#include <QString>
#include <QStringList>
#include <QWidget>

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Fields of one ambience zone. A field that the author changes on a generated zone is kept by the next generation.
class WorldAmbienceZoneFields final : public QWidget
{
    Q_OBJECT
public:
    /// @param musicIds Looping music saved in Audio content, offered for the cue.
    WorldAmbienceZoneFields(const QStringList& musicIds, QWidget* parentOrNull);

    /// Show a zone without emitting Edited, or clear and disable the fields.
    void ShowZone(const content::ambience::AmbienceZone* zoneOrNull);
    /// Write the fields into the zone they show. A generated zone keeps what differs from before as an override.
    void ApplyTo(content::ambience::AmbienceZone& inoutZone) const;

Q_SIGNALS:
    void Edited();
    /// Give every field of this generated zone back to generation.
    void UseGeneratedRequested();

private:
    void buildFields();
    void buildResponses();
    void buildBox();
    void updateEnabled();
    [[nodiscard]] QDoubleSpinBox*
    makeNumber(const QString& name, const QString& label, foundation::float64 minimum, foundation::float64 maximum);

    /// Smallest and largest corner, three axes each.
    static constexpr foundation::usize CORNER_VALUE_COUNT = 6;

    QFormLayout* mLayoutOrNull = nullptr;
    QLabel* mSourceOrNull = nullptr;
    QPushButton* mUseGeneratedOrNull = nullptr;
    QLineEdit* mNameOrNull = nullptr;
    QCheckBox* mEnabledOrNull = nullptr;
    QCheckBox* mSilenceOrNull = nullptr;
    QComboBox* mCueOrNull = nullptr;
    QDoubleSpinBox* mGainOrNull = nullptr;
    QSpinBox* mPriorityOrNull = nullptr;
    QSpinBox* mFadeOrNull = nullptr;
    QDoubleSpinBox* mTransmissionOrNull = nullptr;
    QCheckBox* mHasHoursOrNull = nullptr;
    QDoubleSpinBox* mStartHourOrNull = nullptr;
    QDoubleSpinBox* mEndHourOrNull = nullptr;
    QDoubleSpinBox* mHourFadeOrNull = nullptr;
    QCheckBox* mHasWeatherOrNull = nullptr;
    QComboBox* mWeatherChannelOrNull = nullptr;
    QDoubleSpinBox* mWeatherFromOrNull = nullptr;
    QDoubleSpinBox* mWeatherToOrNull = nullptr;
    QWidget* mBoxOrNull = nullptr;
    QDoubleSpinBox* mCorners[CORNER_VALUE_COUNT] = {};
    QDoubleSpinBox* mBoxFadeOrNull = nullptr;
    bool mIsShowing = false;
};
} // namespace ludus::editor
