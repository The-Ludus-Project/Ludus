#include "internal/world_settlement_editor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace ludus::editor
{
using foundation::int32;
using foundation::usize;

WorldSettlementEditor::WorldSettlementEditor(QWidget* parent)
    : QWidget(parent), mEnabled(new QCheckBox(QStringLiteral("Plan settlement at this gate"), this)),
      mFields(new QWidget(this)), mCentreX(new QDoubleSpinBox(mFields)), mCentreZ(new QDoubleSpinBox(mFields)),
      mPairs(new QSpinBox(mFields)), mRadius(new QSpinBox(mFields)), mHomes(new QSpinBox(mFields)),
      mNorth(new QComboBox(mFields)), mSouth(new QComboBox(mFields)), mParcel(new QComboBox(mFields)),
      mPin(new QComboBox(mFields))
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(mEnabled);
    layout->addWidget(mFields);
    QFormLayout* form = new QFormLayout(mFields);
    form->setContentsMargins(0, 0, 0, 0);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mEnabled->setObjectName(QStringLiteral("settlementEnabled"));
    mEnabled->setToolTip(
        QStringLiteral("Connect the gate to a road or trail. Moving the gate leaves the street and lots in place."));
    for (QDoubleSpinBox* centre : {mCentreX, mCentreZ})
    {
        centre->setRange(-MAX_SETTLEMENT_CENTRE_METRES, MAX_SETTLEMENT_CENTRE_METRES);
        centre->setKeyboardTracking(false);
        connect(centre, &QDoubleSpinBox::valueChanged, this, &WorldSettlementEditor::apply);
    }
    mPairs->setRange(1, MAX_BLOCK_PAIRS);
    mPairs->setToolTip(QStringLiteral("Each pair extends the boundary by 12 m at each end of the street."));
    mRadius->setRange(MIN_STREET_RADIUS_METRES, MAX_STREET_RADIUS_METRES);
    mHomes->setRange(0, MAX_SETTLEMENT_PARCELS);
    mHomes->setObjectName(QStringLiteral("settlementHomes"));
    for (QSpinBox* count : {mPairs, mRadius, mHomes})
    {
        connect(count, &QSpinBox::valueChanged, this, &WorldSettlementEditor::apply);
    }
    mPin->addItem(DescribeUse(ParcelUse::Automatic));
    for (QComboBox* choice : {mNorth, mSouth, mPin})
    {
        for (const ParcelUse use :
             {ParcelUse::Cottage, ParcelUse::Terrace, ParcelUse::Farm, ParcelUse::Green, ParcelUse::Vacant})
        {
            choice->addItem(DescribeUse(use));
        }
        connect(choice, &QComboBox::currentIndexChanged, this, &WorldSettlementEditor::apply);
    }
    mNorth->setObjectName(QStringLiteral("settlementNorth"));
    mSouth->setObjectName(QStringLiteral("settlementSouth"));
    mParcel->setObjectName(QStringLiteral("settlementParcel"));
    mPin->setObjectName(QStringLiteral("settlementPin"));
    mPin->setToolTip(
        QStringLiteral("A pin overrides the district and housing target. Choose Automatic to release it."));
    form->addRow(QStringLiteral("Centre X (m)"), mCentreX);
    form->addRow(QStringLiteral("Centre Z (m)"), mCentreZ);
    form->addRow(QStringLiteral("Block pairs"), mPairs);
    form->addRow(QStringLiteral("Street half-width (m)"), mRadius);
    form->addRow(QStringLiteral("North district"), mNorth);
    form->addRow(QStringLiteral("South district"), mSouth);
    form->addRow(QStringLiteral("Target homes"), mHomes);
    form->addRow(QStringLiteral("Parcel"), mParcel);
    form->addRow(QStringLiteral("Pin use"), mPin);
    connect(mEnabled, &QCheckBox::toggled, this, &WorldSettlementEditor::apply);
    connect(mParcel, &QComboBox::currentIndexChanged, this, &WorldSettlementEditor::selectParcel);
}

void WorldSettlementEditor::ShowAnchor(foundation::uint32 id,
                                       const SettlementSettings& settings,
                                       const SettlementPlan& plan)
{
    mIsUpdating = true;
    const int32 previous = mAnchor == id ? GetParcelNumber() : 1;
    mAnchor = id;
    mSettings = settings;
    mEnabled->setChecked(settings.IsEnabled);
    mFields->setVisible(settings.IsEnabled);
    mCentreX->setValue(static_cast<foundation::float64>(settings.CentreMesh.X));
    mCentreZ->setValue(static_cast<foundation::float64>(settings.CentreMesh.Y));
    mPairs->setValue(settings.BlockPairs);
    mRadius->setValue(settings.StreetRadius);
    mHomes->setValue(settings.Homes);
    mNorth->setCurrentIndex(static_cast<int32>(settings.North) - 1);
    mSouth->setCurrentIndex(static_cast<int32>(settings.South) - 1);
    mParcel->clear();
    for (int32 index = 0; index < MAX_SETTLEMENT_PARCELS; ++index)
    {
        const bool isPinned = settings.Pins[static_cast<usize>(index)] != ParcelUse::Automatic;
        if (index >= settings.BlockPairs * PARCELS_PER_PAIR && isPinned == false)
        {
            continue;
        }
        QString label = DescribeParcel(index + 1);
        for (const SettlementParcel& parcel : plan.Parcels)
        {
            if (parcel.Number == index + 1)
            {
                label += QStringLiteral(" · ") + DescribeUse(parcel.Use);
            }
        }
        mParcel->addItem(label + (isPinned == true ? QStringLiteral(" · pinned") : QString{}), index + 1);
    }
    mParcel->setCurrentIndex(qMax(0, mParcel->findData(previous)));
    mIsUpdating = false;
    const QSignalBlocker blocker(this);
    selectParcel();
}

int32 WorldSettlementEditor::GetParcelNumber() const
{
    return mParcel->currentData().toInt();
}

void WorldSettlementEditor::selectParcel()
{
    if (mIsUpdating == true || GetParcelNumber() == 0)
    {
        return;
    }
    const QSignalBlocker blocker(mPin);
    mPin->setCurrentIndex(static_cast<int32>(mSettings.Pins[static_cast<usize>(GetParcelNumber() - 1)]));
    Q_EMIT SelectionChanged();
}

void WorldSettlementEditor::apply()
{
    if (mIsUpdating == true)
    {
        return;
    }
    SettlementSettings settings = mSettings;
    settings.IsEnabled = mEnabled->isChecked();
    if (sender() == mCentreX)
    {
        settings.CentreMesh.X = static_cast<foundation::float32>(mCentreX->value());
    }
    if (sender() == mCentreZ)
    {
        settings.CentreMesh.Y = static_cast<foundation::float32>(mCentreZ->value());
    }
    settings.BlockPairs = mPairs->value();
    settings.StreetRadius = mRadius->value();
    settings.Homes = mHomes->value();
    settings.North = static_cast<ParcelUse>(mNorth->currentIndex() + 1);
    settings.South = static_cast<ParcelUse>(mSouth->currentIndex() + 1);
    settings.Pins[static_cast<usize>(GetParcelNumber() - 1)] = static_cast<ParcelUse>(mPin->currentIndex());
    Q_EMIT Edited(settings);
}
} // namespace ludus::editor
