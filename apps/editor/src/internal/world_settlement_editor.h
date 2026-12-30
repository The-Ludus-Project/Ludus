#pragma once

#include "internal/world_settlements.h"

#include <QWidget>
#include <ludus/foundation/base/types.h>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;

namespace ludus::editor
{
/// District and parcel controls for the selected route anchor. The route draft owns every edit.
class WorldSettlementEditor final : public QWidget
{
    Q_OBJECT
public:
    explicit WorldSettlementEditor(QWidget* parent);
    void ShowAnchor(foundation::uint32 id, const SettlementSettings& settings, const SettlementPlan& plan);
    [[nodiscard]] foundation::int32 GetParcelNumber() const;

Q_SIGNALS:
    void Edited(const SettlementSettings& settings);
    void SelectionChanged();

private:
    void selectParcel();
    void apply();
    foundation::uint32 mAnchor = 0;
    bool mIsUpdating = false;
    SettlementSettings mSettings;
    QCheckBox* mEnabled;
    QWidget* mFields;
    QDoubleSpinBox* mCentreX;
    QDoubleSpinBox* mCentreZ;
    QSpinBox* mPairs;
    QSpinBox* mRadius;
    QSpinBox* mHomes;
    QComboBox* mNorth;
    QComboBox* mSouth;
    QComboBox* mParcel;
    QComboBox* mPin;
};
} // namespace ludus::editor
