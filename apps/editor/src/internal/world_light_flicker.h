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

    [[nodiscard]] gameplay::world::LightFlicker readControls() const;
    void refreshControls();

    QCheckBox* mEnabled;
    QCheckBox* mWeighted;
    QWidget* mControls;
    QWidget* mSingleDipControls;
    LightFlickerCurve* mCurve;
    QTabWidget* mVariantTabs;
    foundation::core::StaticArray<VariantFields, gameplay::world::LightFlicker::VARIANT_COUNT> mVariants;
    QLabel* mError;
    QSpinBox* mMinimum;
    QSpinBox* mRate;
    QSpinBox* mFadeDown;
    QSpinBox* mHold;
    QSpinBox* mRecovery;
    QSpinBox* mIrregularity;
    QSpinBox* mSeed;
    bool mHasOriginal;
};
} // namespace ludus::editor
