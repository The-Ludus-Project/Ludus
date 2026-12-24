#include "internal/render_graph_node_details.h"
#include "design_tokens.h"
#include "internal/overlay_widgets.h"
#include "internal/theme_colour.h"

#include <ludus/foundation/base/types.h>

#include <algorithm>

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QLabel>
#include <QPalette>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 NODE_EDITOR_WIDTH = 900;
constexpr int32 NODE_EDITOR_HEIGHT = 700;
} // namespace
RenderGraphNodeDetails::RenderGraphNodeDetails(QWidget* parentOrNull)
    : QDialog(parentOrNull), mScroll(new QScrollArea(this)), mPath(new QLabel(this)), mError(new QLabel(this))
{
    setObjectName(QStringLiteral("renderGraphNodeEditor"));
    // The dialog is Properties at full size: the same fields, in the editor's palette, with the same spacing.
    if (parentOrNull != nullptr)
    {
        setPalette(parentOrNull->palette());
    }
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_MEDIUM,
                               design::SPACING_MEDIUM,
                               design::SPACING_MEDIUM,
                               design::SPACING_MEDIUM);
    layout->setSpacing(design::SPACING_SMALL);
    mPath->setTextFormat(Qt::PlainText);
    mPath->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(mPath);
    mError->setObjectName(QStringLiteral("renderGraphNodeError"));
    mError->setTextFormat(Qt::PlainText);
    mError->setWordWrap(true);
    mError->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mError->setMargin(design::SPACING_SMALL);
    mError->setAutoFillBackground(true);
    mError->hide();
    layout->addWidget(mError);
    mScroll->setWidgetResizable(true);
    mScroll->setFrameShape(QFrame::NoFrame);
    layout->addWidget(mScroll);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    resize(NODE_EDITOR_WIDTH, NODE_EDITOR_HEIGHT);
}
void RenderGraphNodeDetails::Refresh(const QString& title, const QString& path)
{
    setWindowTitle(title);
    mPath->setText(path);
    QTabWidget* previousPartsOrNull = mScroll->findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
    const int32 selectedPart = previousPartsOrNull != nullptr ? previousPartsOrNull->currentIndex() : 0;
    QWidget* previousOrNull = mScroll->takeWidget();
    if (previousOrNull != nullptr)
    {
        previousOrNull->blockSignals(true);
        for (QObject* control : previousOrNull->findChildren<QObject*>())
        {
            control->blockSignals(true);
        }
        previousOrNull->hide();
        previousOrNull->setParent(&mRetiredFields);
        previousOrNull->deleteLater();
    }
    QWidget* fields = new QWidget(mScroll);
    QFormLayout* form = new QFormLayout(fields);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setHorizontalSpacing(design::SPACING_MEDIUM);
    form->setVerticalSpacing(design::SPACING_SMALL);
    Q_EMIT PopulateRequested(form, fields);
    QTabWidget* partsOrNull = fields->findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
    if (partsOrNull != nullptr)
    {
        partsOrNull->setCurrentIndex(selectedPart);
    }
    mScroll->setWidget(fields);
    if (isVisible() == false)
    {
        fitHeightToFields(*fields);
    }
    if (partsOrNull != nullptr)
    {
        // Each part frame is as tall as its own content, so the dialog follows the part on show, like a settings
        // window that resizes per pane. The layouts settle before it measures.
        connect(partsOrNull, &QTabWidget::currentChanged, this, [this]() {
            QTimer::singleShot(0, this, [this]() {
                if (mScroll->widget() != nullptr)
                {
                    fitHeightToFields(*mScroll->widget());
                }
            });
        });
    }
}
void RenderGraphNodeDetails::fitHeightToFields(const QWidget& fields)
{
    // As tall as the fields need, up to the default height, so a node with short parts has no empty band above
    // Close. A refresh while open (after an edit) keeps the size the user sees and scrolls instead.
    const QMargins margins = layout()->contentsMargins();
    const int32 fieldsWidth = width() - margins.left() - margins.right() -
                              mScroll->verticalScrollBar()->sizeHint().width() - 2 * mScroll->frameWidth();
    const int32 fieldsHeight =
        fields.hasHeightForWidth() == true ? fields.heightForWidth(fieldsWidth) : fields.sizeHint().height();
    const int32 chrome = layout()->sizeHint().height() - mScroll->sizeHint().height();
    resize(
        width(),
        std::clamp(chrome + fieldsHeight + 2 * mScroll->frameWidth(), minimumSizeHint().height(), NODE_EDITOR_HEIGHT));
}
void RenderGraphNodeDetails::ShowError(const QString& message)
{
    // A banner in the danger tokens, so a failed edit is not mistaken for another field.
    QPalette banner = mError->palette();
    banner.setColor(QPalette::Window, GetThemeQColour(design::ThemeColour::StatusDangerSurface));
    banner.setColor(QPalette::WindowText, GetThemeQColour(design::ThemeColour::TextPrimary));
    mError->setPalette(banner);
    mError->setText(message);
    mError->setVisible(message.isEmpty() == false);
}
bool RenderGraphNodeDetails::ContainsControl(const QWidget* controlOrNull) const
{
    return controlOrNull != nullptr && mScroll->isAncestorOf(controlOrNull) == true;
}
void RenderGraphNodeDetails::RevealDiagnostic(const QString& field, const QString& description)
{
    QWidget* controlOrNull = RevealField(field);
    if (controlOrNull != nullptr)
    {
        controlOrNull->setProperty("isRenderGraphDiagnosticTarget", true);
        DiagnosticOutline::Attach(controlOrNull);
        controlOrNull->setAccessibleDescription(description);
    }
}

QWidget* RenderGraphNodeDetails::RevealField(const QString& field)
{
    if (field.isEmpty() == true)
    {
        return nullptr;
    }
    for (QWidget* control : mScroll->findChildren<QWidget*>())
    {
        if (control->property("renderGraphField").toString() != field &&
            control->objectName() != QStringLiteral("renderGraphField_") + field)
        {
            continue;
        }
        for (QTabWidget* tabs : mScroll->findChildren<QTabWidget*>())
        {
            for (int32 index = 0; index < tabs->count(); ++index)
            {
                if (tabs->widget(index) == control || tabs->widget(index)->isAncestorOf(control) == true)
                {
                    tabs->setCurrentIndex(index);
                }
            }
        }
        control->setFocusPolicy(Qt::StrongFocus);
        control->setFocus(Qt::OtherFocusReason);
        const QPointer<QWidget> targetOrNull(control);
        QTimer::singleShot(0, this, [this, targetOrNull]() {
            if (targetOrNull.isNull() == false && ContainsControl(targetOrNull.data()) == true)
            {
                mScroll->ensureWidgetVisible(targetOrNull.data());
            }
        });
        return control;
    }
    return nullptr;
}
} // namespace ludus::editor
