#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/world/light_flicker.h>

#include <QGroupBox>
#include <QJsonValue>
#include <QString>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QLabel;
class QSpinBox;
class QTabWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
inline constexpr QLatin1StringView WORLD_LIGHT_FLICKER{"flicker"};
inline constexpr QLatin1StringView WORLD_LIGHT_FLICKER_VARIANTS{"variants"};
inline constexpr QLatin1StringView WORLD_LIGHT_FLICKER_INTENSITY_DISTRIBUTION{"intensityDistribution"};

[[nodiscard]] bool
ReadWorldLightFlicker(const QJsonValue& value, gameplay::world::LightFlicker& outSettings, QString& outError);

class LightFlickerCurve;

class WorldLightFlickerEditor final : public QGroupBox
{
    Q_OBJECT
public:
    WorldLightFlickerEditor(const QJsonValue& value,
                            foundation::uint64 lightId,
                            QCheckBox& inoutBake,
                            QWidget* parentOrNull);
    [[nodiscard]] QJsonValue Encode() const;
    [[nodiscard]] LUDUS_INLINE QCheckBox& GetEnabledToggle() const noexcept
    {
        return *mEnabled;
    }

Q_SIGNALS:
    void DraftChanged();

private:
    struct VariantFields final
    {
        QSpinBox* Weight;
        QSpinBox* Minimum;
        QSpinBox* FadeDown;
        QSpinBox* Hold;
        QSpinBox* Recovery;
    };
    struct IntensityFields final
    {
        QSpinBox* Intensity;
        QSpinBox* Chance;
    };

    [[nodiscard]] gameplay::world::LightFlicker readControls() const;
    void refreshControls();

    QCheckBox* mEnabled;
    QCheckBox* mWeighted;
    QCheckBox* mRandomIntensity;
    QWidget* mControls;
    QWidget* mEnvelopeControls;
    QWidget* mSingleDipControls;
    QWidget* mIntensityControls;
    LightFlickerCurve* mCurve;
    QTabWidget* mVariantTabs;
    foundation::core::StaticArray<VariantFields, gameplay::world::LightFlicker::VARIANT_COUNT> mVariants;
    foundation::core::StaticArray<IntensityFields, gameplay::world::LightFlicker::INTENSITY_OUTCOME_COUNT>
        mIntensityRows;
    QLabel* mRemainingChance;
    /// Names the peak flash rate while random intensity passes three flashes in a second.
    QLabel* mFlashCaution;
    QLabel* mError;
    QSpinBox* mMinimum;
    QSpinBox* mRate;
    QSpinBox* mFadeDown;
    QSpinBox* mHold;
    QSpinBox* mRecovery;
    QSpinBox* mIrregularity;
    QSpinBox* mSeed;
    foundation::uint64 mLightId;
    bool mHasOriginal;
};
} // namespace ludus::editor
