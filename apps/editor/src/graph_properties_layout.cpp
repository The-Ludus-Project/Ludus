#include "internal/graph_properties_layout.h"

#include "design_tokens.h"
#include "internal/disclosure_button.h"
#include "internal/theme_fonts.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QEvent>
#include <QFormLayout>
#include <QLabel>
#include <QLayout>
#include <QMargins>
#include <QObject>
#include <QPainter>
#include <QPalette>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidget>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Same column proportions as the entity inspector, so both Properties views share one grid.
constexpr int32 LABEL_COLUMN_PERCENT = 35;
constexpr int32 PERCENT = 100;
constexpr int32 LABEL_MINIMUM_CHARACTERS = 12;
constexpr int32 LABEL_MAXIMUM_CHARACTERS = 22;
constexpr int32 FIELD_MINIMUM_CHARACTERS = 14;
constexpr const char* GRID_ROOT_PROPERTY = "graphPropertiesGrid";
constexpr const char* GRID_FORM_PROPERTY = "isGraphPropertiesGrid";
constexpr const char* HELP_SPACER_PROPERTY = "isGraphPropertiesHelpSpacer";

class GraphPropertiesGrid final : public QObject
{
public:
    explicit GraphPropertiesGrid(QWidget& inoutRoot) : QObject(&inoutRoot), mRoot(inoutRoot)
    {
        mRoot.installEventFilter(this);
    }

    void Update()
    {
        if (mIsUpdating == true)
        {
            return;
        }
        mIsUpdating = true;
        int32 width = mRoot.contentsRect().width();
        const QLayout* layoutOrNull = mRoot.layout();
        if (layoutOrNull != nullptr)
        {
            const QMargins margins = layoutOrNull->contentsMargins();
            width -= margins.left() + margins.right();
        }
        const int32 character = mRoot.fontMetrics().averageCharWidth();
        const int32 labelWidth = foundation::math::Clamp(width * LABEL_COLUMN_PERCENT / PERCENT,
                                                         character * LABEL_MINIMUM_CHARACTERS,
                                                         character * LABEL_MAXIMUM_CHARACTERS);
        const bool isStacked =
            width > 0 && width - labelWidth - design::SPACING_MEDIUM < character * FIELD_MINIMUM_CHARACTERS;
        for (QFormLayout* form : mRoot.findChildren<QFormLayout*>())
        {
            if (form->property(GRID_FORM_PROPERTY).toBool() == false)
            {
                continue;
            }
            bool hasChanged = false;
            const QFormLayout::RowWrapPolicy wrapPolicy =
                isStacked == true ? QFormLayout::WrapAllRows : QFormLayout::DontWrapRows;
            if (form->rowWrapPolicy() != wrapPolicy)
            {
                form->setRowWrapPolicy(wrapPolicy);
                hasChanged = true;
            }
            for (int32 row = 0; row < form->rowCount(); ++row)
            {
                const QLayoutItem* itemOrNull = form->itemAt(row, QFormLayout::LabelRole);
                QLabel* labelOrNull = itemOrNull != nullptr ? qobject_cast<QLabel*>(itemOrNull->widget()) : nullptr;
                if (labelOrNull == nullptr)
                {
                    continue;
                }
                if (labelOrNull->property(HELP_SPACER_PROPERTY).toBool() == true)
                {
                    if (labelOrNull->isHidden() != (isStacked == true))
                    {
                        labelOrNull->setVisible(isStacked == false);
                        hasChanged = true;
                    }
                }
                labelOrNull->setWordWrap(true);
                if (isStacked == true)
                {
                    if (labelOrNull->minimumWidth() != 0 || labelOrNull->maximumWidth() != QWIDGETSIZE_MAX)
                    {
                        labelOrNull->setMinimumWidth(0);
                        labelOrNull->setMaximumWidth(QWIDGETSIZE_MAX);
                        hasChanged = true;
                    }
                }
                else if (labelOrNull->minimumWidth() != labelWidth || labelOrNull->maximumWidth() != labelWidth)
                {
                    labelOrNull->setFixedWidth(labelWidth);
                    hasChanged = true;
                }
            }
            if (hasChanged == true)
            {
                // The enclosing Properties form caches its minimum width; discard it now so a narrower panel
                // does not keep the wider panel's minimum and show a horizontal scrollbar.
                form->invalidate();
                for (QWidget* ancestorOrNull = form->parentWidget(); ancestorOrNull != nullptr;
                     ancestorOrNull = ancestorOrNull->parentWidget())
                {
                    ancestorOrNull->updateGeometry();
                    if (ancestorOrNull->layout() != nullptr)
                    {
                        ancestorOrNull->layout()->invalidate();
                    }
                    if (ancestorOrNull == &mRoot)
                    {
                        break;
                    }
                }
            }
        }
        mIsUpdating = false;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == &mRoot && (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest ||
                                  event->type() == QEvent::Show || event->type() == QEvent::FontChange))
        {
            Update();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QWidget& mRoot;
    bool mIsUpdating = false;
};

GraphPropertiesGrid* FindGridOrNull(const QWidget& root)
{
    return static_cast<GraphPropertiesGrid*>(root.property(GRID_ROOT_PROPERTY).value<QObject*>());
}
} // namespace

DisclosureButton& AddGraphDisclosureSection(QFormLayout& inoutForm,
                                            QWidget& inoutParent,
                                            const QString& title,
                                            QWidget& inoutContent,
                                            bool isExpanded)
{
    // One form row holds both. With the content in a row of its own, Qt 6.4 gives this header no height while the
    // content is hidden and an earlier section is open.
    QWidget* box = new QWidget(&inoutParent);
    QVBoxLayout* rows = new QVBoxLayout(box);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(design::SPACING_SMALL);
    DisclosureButton* section = new DisclosureButton(title, box);
    section->SetExpanded(isExpanded);
    rows->addWidget(section);
    rows->addWidget(&inoutContent);
    inoutContent.setVisible(isExpanded);
    QObject::connect(section, &QToolButton::toggled, &inoutContent, [&inoutContent](bool isNowExpanded) {
        inoutContent.setVisible(isNowExpanded);
    });
    inoutForm.setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    inoutForm.addRow(box);
    return *section;
}

void AddGraphPropertiesGrid(QFormLayout& inoutForm, QWidget& inoutRoot)
{
    inoutForm.setProperty(GRID_FORM_PROPERTY, true);
    inoutForm.setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    inoutForm.setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    inoutForm.setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    inoutForm.setHorizontalSpacing(design::SPACING_MEDIUM);
    inoutForm.setVerticalSpacing(design::SPACING_SMALL);
    GraphPropertiesGrid* gridOrNull = FindGridOrNull(inoutRoot);
    if (gridOrNull == nullptr)
    {
        gridOrNull = new GraphPropertiesGrid(inoutRoot);
        inoutRoot.setProperty(GRID_ROOT_PROPERTY, QVariant::fromValue(static_cast<QObject*>(gridOrNull)));
    }
    gridOrNull->Update();
}

QWidget& MakeGraphPropertiesSeparator(QWidget& inoutParent)
{
    class Separator final : public QWidget
    {
    public:
        explicit Separator(QWidget& inoutRoot) : QWidget(&inoutRoot)
        {
            setFixedHeight(design::SPACING_EXTRA_SMALL);
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        }

    protected:
        void paintEvent(QPaintEvent* event) override
        {
            static_cast<void>(event);
            QPainter painter(this);
            painter.setPen(palette().color(QPalette::Midlight));
            const int32 y = height() - 1;
            painter.drawLine(0, y, width() - 1, y);
        }
    };
    return *new Separator(inoutParent);
}

void AddGraphPropertiesHelp(QFormLayout& inoutForm, QLabel& inoutHelp)
{
    QLabel* spacer = new QLabel(inoutForm.parentWidget());
    spacer->setProperty(HELP_SPACER_PROPERTY, true);
    inoutHelp.setWordWrap(true);
    inoutHelp.setFont(MakeTypeFont(inoutHelp.font(), TypeRole::Caption));
    inoutHelp.setForegroundRole(QPalette::PlaceholderText);
    inoutHelp.setAlignment(Qt::AlignLeft | Qt::AlignTop);
    inoutForm.addRow(spacer, &inoutHelp);
}
} // namespace ludus::editor
