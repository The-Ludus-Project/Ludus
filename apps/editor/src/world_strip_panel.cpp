#include "internal/world_strip_panel.h"
#include "internal/material_inspection.h"
#include "internal/world_planar_screen.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace
{
constexpr int32 NUMBER_DIGITS = 15;
QString FormatNumber(float64 number)
{
    return QString::number(number, 'g', NUMBER_DIGITS);
}

bool ReadNumber(const QLineEdit& field, float64& outNumber)
{
    const QByteArray bytes = field.text().trimmed().toLatin1();
    parsing::JsonDocument document;
    parsing::ParseError error;
    return document.Read({bytes.constData(), static_cast<usize>(bytes.size())}, error) == parsing::ParseStatus::Ok &&
           document.Root().Number(outNumber) == true && math::IsFinite(outNumber) == true;
}

QLabel* MakeLabel(QWidget& inoutParent)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}
} // namespace

WorldStripPanel::WorldStripPanel(QWidget& inoutParent,
                                 const QJsonObject& screen,
                                 const StripSelection& selection,
                                 uint64 revision)
    : QWidget(&inoutParent), mScreen(screen), mSelection(selection), mRevision(revision), mMessage(MakeLabel(*this))
{
    setObjectName(QStringLiteral("worldStripPanel"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mMessage->setObjectName(QStringLiteral("stripMessage"));
    mMessage->hide();
    setToolTip(tr("Arrow keys in the viewport move the centre or upper edge by 1 mm. Enter applies numeric edits."));
    if (screen.isEmpty() == true)
    {
        for (const bool isCutter : {true, false})
        {
            QPushButton* button =
                new QPushButton(isCutter == true ? tr("Subtract infinite strip") : tr("Create opaque strip"), this);
            button->setObjectName(isCutter == true ? QStringLiteral("stripSubtract") : QStringLiteral("stripCreate"));
            connect(button, &QPushButton::clicked, this, [this, isCutter]() { request(MakeStripScreen(isCutter), 0); });
            layout->addWidget(button);
        }
        for (const bool isPlate : {false, true})
        {
            QPushButton* button =
                new QPushButton(isPlate == true ? tr("Cut rectangle in finite plate") : tr("Cut rectangle in plane"),
                                this);
            button->setObjectName(isPlate == true ? QStringLiteral("rectanglePlate")
                                                  : QStringLiteral("rectanglePlane"));
            connect(button, &QPushButton::clicked, this, [this, isPlate]() {
                request(MakeRectangleScreen(isPlate), 0);
            });
            layout->addWidget(button);
        }
        layout->addWidget(mMessage);
        return;
    }
    const bool isContour = screen.value("version"_L1).toInt() == SCREEN_CONTOUR_VERSION;
    QComboBox* mode = new QComboBox(this);
    mode->setObjectName(QStringLiteral("stripMode"));
    mode->addItems({tr("Edit operands"), tr("Inspect boundaries"), tr("Root transform"), tr("Draw strip width")});
    if (isContour == true)
    {
        mode->removeItem(static_cast<int32>(StripMode::Draw));
        setToolTip(tr("Drag the centre or a side. Arrows move 1 mm. Shift+arrows resize. Enter applies dimensions."));
    }
    mode->setCurrentIndex(static_cast<int32>(mSelection.Mode));
    connect(mode, &QComboBox::currentIndexChanged, this, [this](int32 index) {
        mSelection.Mode = static_cast<StripMode>(index);
        Q_EMIT SelectionChanged();
    });
    layout->addWidget(mode);
    mNodesOrNull = new QComboBox(this);
    mNodesOrNull->setObjectName(QStringLiteral("stripNode"));
    const QJsonArray nodes = screen.value("nodes"_L1).toArray();
    for (const QJsonValue value : nodes)
    {
        const QJsonObject node = value.toObject();
        const int32 id = node.value("id"_L1).toInt();
        QString text = QStringLiteral("#%1  %2").arg(id).arg(node.value("operation"_L1).toString());
        if (node.contains("first"_L1) == true)
        {
            text += QStringLiteral("  ← #%1").arg(node.value("first"_L1).toInt());
            if (node.contains("second"_L1) == true)
            {
                text += QStringLiteral(", #%1").arg(node.value("second"_L1).toInt());
            }
        }
        if (node.value("enabled"_L1).toBool(true) == false)
        {
            text += tr(" (off)");
        }
        mNodesOrNull->addItem(text, id);
    }
    layout->addWidget(mNodesOrNull);
    QComboBox* resize = new QComboBox(this);
    resize->setObjectName(QStringLiteral("stripResize"));
    resize->addItems({tr("Symmetric resize"), tr("Independent edges")});
    resize->setCurrentIndex(mSelection.IsIndependent == true ? 1 : 0);
    connect(resize, &QComboBox::currentIndexChanged, this, [this](int32 index) {
        mSelection.IsIndependent = index == 1;
        Q_EMIT SelectionChanged();
    });
    layout->addWidget(resize);

    QFormLayout* fields = new QFormLayout;
    fields->setRowWrapPolicy(QFormLayout::WrapLongRows);
    layout->addLayout(fields);
    const auto addField = [&](const QString& name, const QString& label) {
        QLineEdit* edit = new QLineEdit(this);
        edit->setObjectName(name);
        edit->setAccessibleName(label);
        fields->addRow(label, edit);
        connect(edit, &QLineEdit::returnPressed, this, &WorldStripPanel::submitFields);
        return edit;
    };
    mCentreOrNull =
        addField(QStringLiteral("stripCentre"), isContour == true ? tr("Centre U (mm)") : tr("Centre (mm)"));
    if (isContour == true)
    {
        mCentreVOrNull = addField(QStringLiteral("rectangleCentreV"), tr("Centre V (mm)"));
    }
    mWidthOrNull = addField(QStringLiteral("stripWidth"), tr("Width (mm)"));
    if (isContour == true)
    {
        mHeightOrNull = addField(QStringLiteral("rectangleHeight"), tr("Height (mm)"));
        mRotationOrNull = addField(QStringLiteral("rectangleRotation"), tr("Rectangle (°)"));
    }
    mAngleOrNull = addField(QStringLiteral("stripAngle"), tr("Frame (°)"));
    mAngleOrNull->setText(FormatNumber(screen.value("angleDegrees"_L1).toDouble()));
    mOnlySelectedOrNull = new QCheckBox(tr("Rotate selected strip only"), this);
    mOnlySelectedOrNull->setObjectName(QStringLiteral("stripRotateOnly"));
    fields->addRow(mOnlySelectedOrNull);
    mCountOrNull = addField(QStringLiteral("stripCount"), tr("Count"));
    mPitchOrNull = addField(QStringLiteral("stripPitch"), tr("Spacing (mm)"));
    mCentredOrNull = new QCheckBox(tr("Centred"), this);
    mCentredOrNull->setObjectName(QStringLiteral("stripCentred"));
    mStrictOrNull = new QCheckBox(tr("Strict slits"), this);
    mStrictOrNull->setObjectName(QStringLiteral("stripStrict"));
    mStrictOrNull->setChecked(screen.value("strictSlits"_L1).toBool());
    QHBoxLayout* flags = new QHBoxLayout;
    flags->addWidget(mCentredOrNull);
    flags->addWidget(mStrictOrNull);
    layout->addLayout(flags);
    if (isContour == true)
    {
        fields->setRowVisible(mCountOrNull, false);
        fields->setRowVisible(mPitchOrNull, false);
        mCentredOrNull->hide();
        mStrictOrNull->hide();
    }
    mGapOrNull = MakeLabel(*this);
    layout->addWidget(mGapOrNull);
    QPushButton* apply = new QPushButton(isContour == true ? tr("Apply rectangle edit") : tr("Apply strip edit"), this);
    apply->setObjectName(QStringLiteral("stripApply"));
    connect(apply, &QPushButton::clicked, this, &WorldStripPanel::submitFields);
    layout->addWidget(apply);
    layout->addWidget(mMessage);
    const auto addAction = [&](QHBoxLayout& inoutRow, const QString& name, const QString& text, StripAction action) {
        QPushButton* button = new QPushButton(text, this);
        button->setObjectName(name);
        connect(button, &QPushButton::clicked, this, [this, action]() { editNodes(action); });
        inoutRow.addWidget(button);
        return button;
    };
    QHBoxLayout* modifiers = new QHBoxLayout;
    layout->addLayout(modifiers);
    mArrayOrNull = addAction(*modifiers, QStringLiteral("stripArray"), tr("Linear array"), StripAction::AddArray);
    mToggleOrNull = addAction(*modifiers, QStringLiteral("stripToggle"), tr("Disable"), StripAction::Toggle);
    QHBoxLayout* order = new QHBoxLayout;
    layout->addLayout(order);
    addAction(*order, QStringLiteral("stripEarlier"), tr("Move up"), StripAction::Earlier);
    addAction(*order, QStringLiteral("stripLater"), tr("Move down"), StripAction::Later);
    QHBoxLayout* operations = new QHBoxLayout;
    layout->addLayout(operations);
    mDuplicateOrNull =
        addAction(*operations, QStringLiteral("stripDuplicate"), tr("Duplicate"), StripAction::Duplicate);
    mRemoveOrNull = addAction(*operations, QStringLiteral("stripRemove"), tr("Remove…"), StripAction::Remove);
    if (isContour == true)
    {
        mArrayOrNull->hide();
        for (int32 index = 0; index < order->count(); ++index)
        {
            order->itemAt(index)->widget()->hide();
        }
    }
    mBoundariesOrNull = new QComboBox(this);
    mBoundariesOrNull->setObjectName(QStringLiteral("stripBoundary"));
    layout->addWidget(mBoundariesOrNull);
    mOwnerOrNull = MakeLabel(*this);
    mOwnerOrNull->setObjectName(QStringLiteral("stripOwner"));
    layout->addWidget(mOwnerOrNull);
    selectNode(mSelection.Id);
    connect(mNodesOrNull, &QComboBox::currentIndexChanged, this, [this]() {
        selectNode(mNodesOrNull->currentData().toInt());
        Q_EMIT SelectionChanged();
    });
    connect(mBoundariesOrNull, &QComboBox::activated, this, [this]() {
        SelectBoundary(mBoundariesOrNull->currentData().toString());
    });
}

void WorldStripPanel::selectNode(int32 id)
{
    mGuides = GetScreenGuides(mScreen, id);
    mSelection.Id = GetScreenNode(mScreen, id).isEmpty() == true ? mGuides.Strip : id;
    const QSignalBlocker block(*mNodesOrNull);
    mNodesOrNull->setCurrentIndex(mNodesOrNull->findData(mSelection.Id));
    const QJsonObject node = GetScreenNode(mScreen, mSelection.Id);
    const QJsonObject array = GetScreenNode(mScreen, mGuides.Array);
    const bool hasStrip = mGuides.Strip != 0;
    const bool hasArray = mGuides.Array != 0;
    const bool isStrip = mGuides.Strip == mSelection.Id && hasStrip == true;
    if (mGuides.IsContour == true)
    {
        mCentreVOrNull->setText(FormatNumber(mGuides.CentreV * MILLIMETRES_PER_METRE));
        mHeightOrNull->setText(FormatNumber(mGuides.Height * MILLIMETRES_PER_METRE));
        mRotationOrNull->setText(FormatNumber(mGuides.AngleDegrees));
        for (QLineEdit* field : {mCentreVOrNull, mHeightOrNull, mRotationOrNull})
        {
            field->setEnabled(isStrip);
        }
    }
    mOnlySelectedOrNull->setVisible(mGuides.Lines.size() > 2 || mGuides.Count > 1);
    mOnlySelectedOrNull->setChecked(false);
    mCentreOrNull->setEnabled(mGuides.IsContour == true ? isStrip : hasStrip);
    mWidthOrNull->setEnabled(mGuides.IsContour == true ? isStrip : hasStrip);
    mCentreOrNull->setText(FormatNumber(mGuides.Centre * MILLIMETRES_PER_METRE));
    mWidthOrNull->setText(FormatNumber(mGuides.Width * MILLIMETRES_PER_METRE));
    mPitchOrNull->setEnabled(hasArray);
    mCountOrNull->setEnabled(hasArray);
    mCentredOrNull->setEnabled(hasArray);
    mPitchOrNull->setText(hasArray == true ? FormatNumber(array.value("pitch"_L1).toDouble() * MILLIMETRES_PER_METRE)
                                           : QString{});
    mCountOrNull->setText(hasArray == true ? QString::number(array.value("count"_L1).toInt()) : QString{});
    mCentredOrNull->setChecked(array.value("centred"_L1).toBool());
    mGapOrNull->setText(mGuides.Count > 1
                            ? tr("Gap %1 mm · %2 boundaries")
                                  .arg(FormatNumber((mGuides.Pitch - mGuides.Width) * MILLIMETRES_PER_METRE))
                                  .arg(mGuides.Lines.size())
                            : tr("%1 boundaries").arg(mGuides.Lines.size()));
    mArrayOrNull->setEnabled(isStrip == true && hasArray == false);
    mToggleOrNull->setEnabled(node.contains("enabled"_L1));
    mToggleOrNull->setText(node.value("enabled"_L1).toBool(true) == true ? tr("Disable") : tr("Enable"));
    mRemoveOrNull->setEnabled(isStrip == true || node.contains("enabled"_L1) == true);
    mDuplicateOrNull->setEnabled(isStrip == true || (hasArray == true && mSelection.Id == mGuides.Array));
    mBoundariesOrNull->clear();
    if (mGuides.IsContour == true)
    {
        qsizetype corners = 0;
        for (const ContourGuide& guide : mGuides.Sides)
        {
            mBoundariesOrNull->addItem(guide.Key, guide.Key);
            if (guide.CornerKey.isEmpty() == false)
            {
                mBoundariesOrNull->addItem(guide.CornerKey, guide.CornerKey);
                ++corners;
            }
        }
        mGapOrNull->setText(tr("%1 sides · %2 corners · opaque on right").arg(mGuides.Sides.size()).arg(corners));
    }
    for (const ScreenBoundary& line : mGuides.Lines)
    {
        mBoundariesOrNull->addItem(tr("%1 mm · opaque %2U")
                                       .arg(FormatNumber(line.U * MILLIMETRES_PER_METRE),
                                            line.IsPositive == true ? QStringLiteral("+") : QStringLiteral("−")),
                                   line.Owners);
    }
    if (mSelection.Mode == StripMode::Result && mSelection.BoundaryKey.isEmpty() == true &&
        mGuides.Lines.isEmpty() == false)
    {
        mSelection.BoundaryKey = mGuides.Lines.first().Owners;
    }
    const int32 index = mBoundariesOrNull->findData(mSelection.BoundaryKey);
    mBoundariesOrNull->setCurrentIndex(index < 0 && mSelection.BoundaryKey.isEmpty() == true ? 0 : index);
    mOwnerOrNull->setText(mBoundariesOrNull->count() == 0            ? tr("Opaque plane")
                          : mSelection.BoundaryKey.isEmpty() == true ? tr("Choose a boundary to inspect its source.")
                          : index < 0                                ? tr("Boundary changed. Select a line to rebind.")
                                                                     : mSelection.BoundaryKey);
}

void WorldStripPanel::SelectBoundary(const QString& key)
{
    for (const ContourGuide& guide : mGuides.Sides)
    {
        if (key.isEmpty() == false && (guide.Key == key || guide.CornerKey == key))
        {
            mSelection.BoundaryKey = key;
            selectNode(guide.Operand);
            Q_EMIT SelectionChanged();
            return;
        }
    }
    for (const ScreenBoundary& line : mGuides.Lines)
    {
        if (line.Owners == key)
        {
            mSelection.BoundaryKey = key;
            const int32 id = line.Strip;
            selectNode(id);
            Q_EMIT SelectionChanged();
            return;
        }
    }
}

void WorldStripPanel::ShowError(const QString& message)
{
    mMessage->setText(tr("Revision %1 kept. %2").arg(mRevision).arg(message));
    mMessage->show();
}

void WorldStripPanel::request(const QJsonObject& screen, int32 id)
{
    // Applying rebuilds the inspector. Return from the button or line edit before deleting its controls.
    QTimer::singleShot(0, this, [this, screen, id]() { Q_EMIT ScreenRequested(screen, id); });
}

void WorldStripPanel::submitFields()
{
    float64 centre = 0;
    float64 width = 0;
    float64 angle = 0;
    float64 count = 1;
    float64 pitch = 0;
    if (ReadNumber(*mAngleOrNull, angle) == false || ReadNumber(*mCentreOrNull, centre) == false ||
        ReadNumber(*mWidthOrNull, width) == false || (mGuides.Strip != 0 && width <= 0))
    {
        ShowError(tr("Enter a finite frame angle, centre and positive width in mm."));
        return;
    }
    QJsonObject screen = mScreen;
    screen.insert("version"_L1, mGuides.IsContour == true ? SCREEN_CONTOUR_VERSION : SCREEN_ARRAY_VERSION);
    if (mAngleOrNull->isModified() == false)
    {
        angle = mScreen.value("angleDegrees"_L1).toDouble();
    }
    screen.insert("angleDegrees"_L1, angle);
    screen.insert("strictSlits"_L1, mStrictOrNull->isChecked());
    if (mGuides.Array != 0)
    {
        if (ReadNumber(*mCountOrNull, count) == false || count < 1 || QJsonValue(count).toInt() == 0 ||
            ReadNumber(*mPitchOrNull, pitch) == false || pitch < 0 || (count > 1 && pitch == 0))
        {
            ShowError(tr("Enter a positive whole count and finite positive centre spacing in mm."));
            return;
        }
        QJsonObject array = GetScreenNode(screen, mGuides.Array);
        if (array.value("enabled"_L1).toBool() == true && mStrictOrNull->isChecked() == true && count > 1 &&
            pitch <= width)
        {
            ShowError(tr("Copies 1 and 2 touch or overlap. Increase spacing above %1 mm or reduce width below %2 mm, "
                         "then apply.")
                          .arg(FormatNumber(width), FormatNumber(pitch)));
            return;
        }
        array.insert("count"_L1, count);
        if (mPitchOrNull->isModified() == true)
        {
            array.insert("pitch"_L1, pitch / MILLIMETRES_PER_METRE);
        }
        array.insert("centred"_L1, mCentredOrNull->isChecked());
        ReplaceScreenNode(screen, array);
    }
    QJsonObject strip = GetScreenNode(screen, mGuides.Strip);
    if (mGuides.IsContour == true)
    {
        float64 v = 0;
        float64 height = 0;
        float64 rotation = 0;
        if (ReadNumber(*mCentreVOrNull, v) == false || ReadNumber(*mHeightOrNull, height) == false ||
            ReadNumber(*mRotationOrNull, rotation) == false || height <= 0)
        {
            ShowError(tr("Enter a finite V centre, positive height in mm and a rectangle angle in degrees."));
            return;
        }
        if (mCentreVOrNull->isModified() == true)
        {
            strip.insert("centreV"_L1, v / MILLIMETRES_PER_METRE);
        }
        if (mHeightOrNull->isModified() == true)
        {
            strip.insert("height"_L1, height / MILLIMETRES_PER_METRE);
        }
        if (mRotationOrNull->isModified() == true)
        {
            strip.insert("angleDegrees"_L1, rotation);
        }
    }
    if (mCentreOrNull->isModified() == true)
    {
        strip.insert("centreU"_L1, centre / MILLIMETRES_PER_METRE);
    }
    if (mWidthOrNull->isModified() == true)
    {
        strip.insert("width"_L1, width / MILLIMETRES_PER_METRE);
    }
    ReplaceScreenNode(screen, strip);
    if (mOnlySelectedOrNull->isChecked() == true && angle != mScreen.value("angleDegrees"_L1).toDouble())
    {
        ShowError(tr("Nonparallel cutters are unsupported. Rotate the common frame or keep the existing angle."));
        confirmEdit(tr("Strip #%1 would no longer be parallel. Set the common angle of every strip and array to %2° "
                       "and apply the entered dimensions?")
                        .arg(mGuides.Strip)
                        .arg(FormatNumber(angle)),
                    tr("Rotate all and apply"),
                    screen,
                    mSelection.Id);
        return;
    }
    mMessage->hide();
    request(screen, mSelection.Id);
}

void WorldStripPanel::editNodes(StripAction action)
{
    QJsonObject screen = mScreen;
    int32 id = mSelection.Id;
    QString error;
    if (EditScreenNodes(screen, id, action, error) == false)
    {
        ShowError(error);
        return;
    }
    if (action == StripAction::Remove)
    {
        confirmEdit(
            screen.isEmpty() == true
                ? tr("Remove this construction and return to an opaque plane?")
                : tr("Remove node #%1 and collapse the operations that need it? Undo restores the construction.")
                      .arg(mSelection.Id),
            tr("Remove and apply"),
            screen,
            id);
        return;
    }
    request(screen, id);
}

void WorldStripPanel::confirmEdit(const QString& question, const QString& action, const QJsonObject& screen, int32 id)
{
    QMessageBox* confirm =
        new QMessageBox(QMessageBox::Question, tr("Edit planar screen"), question, QMessageBox::Cancel, this);
    confirm->setAttribute(Qt::WA_DeleteOnClose);
    QPushButton* apply = confirm->addButton(action, QMessageBox::AcceptRole);
    apply->setObjectName(QStringLiteral("stripConfirm"));
    confirm->setDefaultButton(QMessageBox::Cancel);
    connect(confirm, &QMessageBox::finished, this, [this, confirm, apply, screen, id]() {
        if (confirm->clickedButton() == apply)
        {
            request(screen, id);
        }
    });
    confirm->open();
}
} // namespace ludus::editor
