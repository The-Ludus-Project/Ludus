#include "internal/world_entity_search.h"
#include "internal/world_renderable.h"

#include "design_tokens.h"
#include "internal/builtin_world.h"
#include "internal/editor_icons.h"
#include "internal/theme_preferences.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_aperture.h"
#include "internal/world_document.h"
#include "internal/world_probe_volume.h"
#include "internal/world_virtual_detector.h"
#include "internal/world_visibility.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QColor>
#include <QEvent>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QResizeEvent>
#include <QSet>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <algorithm>

namespace ludus::editor
{
namespace
{
/// Separator between a shared name prefix and the rest of an entity name ("Shelf · timber blocker 1").
constexpr QStringView NAME_PREFIX_SEPARATOR = u" · ";
/// Fewest top-level entities that share a prefix before grouping gives them a row of their own.
constexpr foundation::int32 MINIMUM_GROUP_SIZE = 2;

EditorIcon GetKindIcon(WorldEntityKind kind)
{
    switch (kind)
    {
        case WorldEntityKind::Mesh:
            return EditorIcon::Mesh;
        case WorldEntityKind::SceneMesh:
            return EditorIcon::Mesh;
        case WorldEntityKind::Terrain:
            return EditorIcon::Minimap;
        case WorldEntityKind::Light:
            return EditorIcon::Lighting;
        case WorldEntityKind::Sun:
            return EditorIcon::Sun;
        case WorldEntityKind::Camera:
            return EditorIcon::Camera;
        case WorldEntityKind::Player:
            return EditorIcon::Player;
        case WorldEntityKind::Atmosphere:
            return EditorIcon::Atmosphere;
        case WorldEntityKind::Volume:
            return EditorIcon::FrameAll;
        case WorldEntityKind::Empty:
            break;
    }
    return EditorIcon::Scene;
}

QString GetKindName(WorldEntityKind kind)
{
    switch (kind)
    {
        case WorldEntityKind::Mesh:
            return QStringLiteral("Mesh");
        case WorldEntityKind::SceneMesh:
            return QStringLiteral("Imported mesh");
        case WorldEntityKind::Terrain:
            return QStringLiteral("Terrain");
        case WorldEntityKind::Light:
            return QStringLiteral("Light");
        case WorldEntityKind::Sun:
            return QStringLiteral("Directional light");
        case WorldEntityKind::Camera:
            return QStringLiteral("Camera");
        case WorldEntityKind::Player:
            return QStringLiteral("First Person Player");
        case WorldEntityKind::Atmosphere:
            return QStringLiteral("Atmosphere");
        case WorldEntityKind::Volume:
            return QStringLiteral("Lighting volume");
        case WorldEntityKind::Empty:
            break;
    }
    return QStringLiteral("Entity");
}

/// The filter menu, in order: the filter, its menu text, the noun its empty state uses, and the action's name.
struct FilterChoice
{
    WorldEntityFilter Filter;
    const char* Text;
    const char* Noun;
    const char* ObjectName;
};
constexpr FilterChoice FILTER_CHOICES[] = {
    {WorldEntityFilter::All, "All Entities", "entities", "worldEntityFilterAll"},
    {WorldEntityFilter::Meshes, "Meshes", "meshes", "worldEntityFilterMeshes"},
    {WorldEntityFilter::Lights, "Lights", "lights", "worldEntityFilterLights"},
    {WorldEntityFilter::CamerasAndPlayers, "Cameras and Players", "cameras or players", "worldEntityFilterCameras"},
    {WorldEntityFilter::Environment, "Environment", "environment entities", "worldEntityFilterEnvironment"},
    {WorldEntityFilter::Hidden, "Hidden Entities", "hidden entities", "worldEntityFilterHidden"},
};

const FilterChoice& GetFilterChoice(WorldEntityFilter filter)
{
    for (const FilterChoice& choice : FILTER_CHOICES)
    {
        if (choice.Filter == filter)
        {
            return choice;
        }
    }
    return FILTER_CHOICES[0];
}

bool IsGroupRow(const QTreeWidgetItem& item)
{
    return item.data(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_GROUP_ROLE).toString().isEmpty() == false;
}

bool IsSameRow(const QModelIndex& first, const QModelIndex& second)
{
    return first.isValid() == true && second.isValid() == true && first.row() == second.row() &&
           first.parent() == second.parent();
}

void ExpandAncestors(const QTreeWidgetItem& item)
{
    for (QTreeWidgetItem* ancestorOrNull = item.parent(); ancestorOrNull != nullptr;
         ancestorOrNull = ancestorOrNull->parent())
    {
        ancestorOrNull->setExpanded(true);
    }
}

bool IsBranchExpanded(const QTreeWidgetItem& item)
{
    for (const QTreeWidgetItem* ancestorOrNull = item.parent(); ancestorOrNull != nullptr;
         ancestorOrNull = ancestorOrNull->parent())
    {
        if (ancestorOrNull->isExpanded() == false)
        {
            return false;
        }
    }
    return true;
}

/// IDs of the project tags attached to an entity, in the project's order. Built-in components are left out: the type
/// filter covers them, and matching them would list entities for words such as "light" that no name holds.
QStringList GetEntityProjectTags(const WorldDocument& document, const QJsonObject& entity)
{
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QStringList tags;
    for (const QString& tag : document.GetProjectTags())
    {
        if (components.contains(tag) == true)
        {
            tags.append(tag);
        }
    }
    return tags;
}

QString DescribeVisibility(WorldEntityVisibility visibility, const QString& parentName)
{
    switch (visibility)
    {
        case WorldEntityVisibility::Hidden:
            return QStringLiteral("Hidden");
        case WorldEntityVisibility::HiddenByParent:
            return QStringLiteral("Hidden with its parent “%1”").arg(parentName);
        case WorldEntityVisibility::Visible:
        case WorldEntityVisibility::NotApplicable:
            break;
    }
    return QString();
}

/// Show an entity's visibility in the eye column. EntityRowDelegate draws the name of an entity that is not drawn in
/// the quiet text colour of the current palette.
void ShowVisibility(QTreeWidgetItem& inoutItem, WorldEntityVisibility visibility, const QString& parentName)
{
    inoutItem.setData(WORLD_ENTITY_VISIBILITY_COLUMN, Qt::UserRole, static_cast<foundation::int32>(visibility));
    if (visibility == WorldEntityVisibility::NotApplicable)
    {
        return;
    }
    const bool isVisible = visibility == WorldEntityVisibility::Visible;
    inoutItem.setIcon(WORLD_ENTITY_VISIBILITY_COLUMN,
                      GetEditorIcon(isVisible == true ? EditorIcon::Preview : EditorIcon::Hidden));
    inoutItem.setData(WORLD_ENTITY_VISIBILITY_COLUMN,
                      Qt::AccessibleTextRole,
                      isVisible == true ? QStringLiteral("Visible") : QStringLiteral("Hidden"));
    inoutItem.setToolTip(
        WORLD_ENTITY_VISIBILITY_COLUMN,
        visibility == WorldEntityVisibility::Visible
            ? QStringLiteral("Visible in the viewport and in Play. Click to hide.")
        : visibility == WorldEntityVisibility::Hidden
            ? QStringLiteral("Hidden from the viewport and Play. Click to show.")
            : QStringLiteral("Hidden because its parent “%1” is hidden. Show “%1” to show it.").arg(parentName));
}

bool DeselectRow(QTreeWidget& inoutTree, QTreeWidgetItem& inoutItem)
{
    const bool isCurrent = inoutTree.currentItem() == &inoutItem;
    const bool isSelected = inoutItem.isSelected();
    if (isSelected == true)
    {
        inoutItem.setSelected(false);
    }
    if (isCurrent == true)
    {
        inoutTree.setCurrentItem(nullptr, 0, QItemSelectionModel::NoUpdate);
    }
    return isCurrent == true || isSelected == true;
}

/// The rows' height and the eye. Every row is WorldEntityTree::GetRowHeight tall. The eye is painted only where
/// ShouldShowWorldEntityVisibility asks for it, and its column stays as wide as the eye so rows do not shift when it
/// appears.
class EntityRowDelegate final : public QStyledItemDelegate
{
public:
    explicit EntityRowDelegate(WorldEntityTree& inoutTree) : QStyledItemDelegate(&inoutTree), mTree(inoutTree) {}

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(mTree.GetRowHeight());
        if (index.column() == WORLD_ENTITY_VISIBILITY_COLUMN)
        {
            size.setWidth(std::max(size.width(), mTree.iconSize().width() + 2 * design::SPACING_EXTRA_SMALL));
        }
        return size;
    }

protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        if (index.column() == WORLD_ENTITY_NAME_COLUMN)
        {
            // A hidden entity reads as present but not drawn: quiet text in italics, so the state does not rest on
            // colour alone; once selected it keeps the selection's text colour and stays readable. Group rows are quiet
            // too: they organize the list and are not entities. The colour is read from the palette when the row is
            // drawn, so it follows a theme change.
            const WorldEntityVisibility visibility = static_cast<WorldEntityVisibility>(
                index.siblingAtColumn(WORLD_ENTITY_VISIBILITY_COLUMN).data(Qt::UserRole).toInt());
            const bool isHidden =
                visibility == WorldEntityVisibility::Hidden || visibility == WorldEntityVisibility::HiddenByParent;
            const bool isGroup = index.data(WORLD_ENTITY_GROUP_ROLE).toString().isEmpty() == false;
            if (isHidden == true || isGroup == true)
            {
                const QColor quiet = option->palette.color(QPalette::PlaceholderText);
                option->palette.setColor(QPalette::Text, quiet);
            }
            option->font.setItalic(isHidden);
            return;
        }
        const WorldEntityVisibility visibility = static_cast<WorldEntityVisibility>(index.data(Qt::UserRole).toInt());
        const bool isHovered = IsSameRow(mTree.GetHoveredIndex(), index);
        const bool isSelected = option->state.testFlag(QStyle::State_Selected);
        if (ShouldShowWorldEntityVisibility(visibility, isHovered, isSelected) == false)
        {
            option->icon = QIcon();
            option->features &= ~QStyleOptionViewItem::HasDecoration;
        }
    }

private:
    WorldEntityTree& mTree;
};
/// The hover surface token for the palette's appearance: the palette keeps the raised surface in AlternateBase.
QColor GetHoverRowColour(const QPalette& palette)
{
    const bool isDark = palette.color(QPalette::Base).lightness() < palette.color(QPalette::Text).lightness();
    for (const bool isHighContrast : {false, true})
    {
        if (QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::SurfacePanel, isDark, isHighContrast)) ==
                palette.color(QPalette::Base) &&
            QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::TextPrimary, isDark, isHighContrast)) ==
                palette.color(QPalette::Text))
        {
            return QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::SurfaceHover, isDark, isHighContrast));
        }
    }
    return QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::SurfaceHover, isDark, false));
}

} // namespace

WorldEntityKind GetWorldEntityKind(const QJsonObject& entity)
{
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    if (components.contains(QStringLiteral("camera")) == true)
    {
        return WorldEntityKind::Camera;
    }
    if (components.contains(QStringLiteral("firstPersonPlayer")) == true)
    {
        return WorldEntityKind::Player;
    }
    if (components.contains(QStringLiteral("atmosphere")) == true)
    {
        return WorldEntityKind::Atmosphere;
    }
    if (components.contains(QStringLiteral("light")) == true)
    {
        const QString kind =
            components.value(QStringLiteral("light")).toObject().value(QStringLiteral("kind")).toString();
        return kind == QStringLiteral("directional") ? WorldEntityKind::Sun : WorldEntityKind::Light;
    }
    if (components.contains(QStringLiteral("luminaire")) == true)
    {
        return WorldEntityKind::Light;
    }
    if (components.contains(GetGiProbeVolumeComponentId()) == true ||
        components.contains(GetApertureComponentId()) == true ||
        components.contains(GetAbsorbingMediumComponentId()) == true ||
        components.contains(GetVirtualDetectorComponentId()) == true)
    {
        return WorldEntityKind::Volume;
    }
    if (components.contains(QStringLiteral("terrain")) == true)
    {
        return WorldEntityKind::Terrain;
    }
    if (HasWorldSceneSlot(entity) == true)
    {
        return WorldEntityKind::SceneMesh;
    }
    if (components.contains(QStringLiteral("renderable")) == true ||
        components.contains(GetVoxelComponentId()) == true ||
        components.contains(GetGeneratedHumanComponentId()) == true ||
        components.contains(GetDistanceFieldComponentId()) == true ||
        components.contains(GetAnalyticSurfaceComponentId()) == true)
    {
        return WorldEntityKind::Mesh;
    }
    return WorldEntityKind::Empty;
}

bool IsWorldEntityInFilter(WorldEntityFilter filter, WorldEntityKind kind, WorldEntityVisibility visibility) noexcept
{
    switch (filter)
    {
        case WorldEntityFilter::All:
            return true;
        case WorldEntityFilter::Meshes:
            return kind == WorldEntityKind::Mesh || kind == WorldEntityKind::SceneMesh ||
                   kind == WorldEntityKind::Terrain;
        case WorldEntityFilter::Lights:
            return kind == WorldEntityKind::Light || kind == WorldEntityKind::Sun;
        case WorldEntityFilter::CamerasAndPlayers:
            return kind == WorldEntityKind::Camera || kind == WorldEntityKind::Player;
        case WorldEntityFilter::Environment:
            return kind == WorldEntityKind::Atmosphere || kind == WorldEntityKind::Volume;
        case WorldEntityFilter::Hidden:
            return visibility == WorldEntityVisibility::Hidden || visibility == WorldEntityVisibility::HiddenByParent;
    }
    return true;
}

QString GetWorldEntityNamePrefix(const QString& name)
{
    const qsizetype separator = name.indexOf(NAME_PREFIX_SEPARATOR);
    return separator > 0 ? name.left(separator).trimmed() : QString();
}

bool ShouldShowWorldEntityVisibility(WorldEntityVisibility visibility, bool isRowHovered, bool isRowSelected) noexcept
{
    switch (visibility)
    {
        case WorldEntityVisibility::NotApplicable:
            return false;
        case WorldEntityVisibility::Hidden:
        case WorldEntityVisibility::HiddenByParent:
            return true;
        case WorldEntityVisibility::Visible:
            break;
    }
    return isRowHovered == true || isRowSelected == true;
}

QColor GetInactiveSelectionColour(const QPalette& palette, bool isHighContrast)
{
    const QColor selected = palette.color(QPalette::Active, QPalette::Highlight);
    if (isHighContrast == true)
    {
        return selected;
    }
    const QColor background = palette.color(QPalette::Active, QPalette::Base);
    return QColor::fromRgbF((selected.redF() + background.redF()) * 0.5F,
                            (selected.greenF() + background.greenF()) * 0.5F,
                            (selected.blueF() + background.blueF()) * 0.5F);
}

WorldEntityTree::WorldEntityTree(QWidget* parentOrNull) : QTreeWidget(parentOrNull), mEmptyLabel(new QLabel(viewport()))
{
    // Every row is one line of text beside one icon, so the view can skip measuring each row of a long World.
    setUniformRowHeights(true);
    setMouseTracking(true);
    viewport()->setAttribute(Qt::WA_Hover, true);
    setItemDelegate(new EntityRowDelegate(*this));
    mEmptyLabel->setObjectName(QStringLiteral("worldEntityEmptyState"));
    mEmptyLabel->setTextFormat(Qt::PlainText);
    mEmptyLabel->setWordWrap(true);
    mEmptyLabel->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    mEmptyLabel->setProperty("visualRole", QStringLiteral("secondary"));
    mEmptyLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    mEmptyLabel->hide();
}

foundation::int32 WorldEntityTree::GetRowHeight() const
{
    const foundation::int32 content = std::max(fontMetrics().height(), iconSize().height());
    // Rows are at least the row token tall, the rhythm the style gives other lists and trees.
    return std::max(design::SIZE_ROW, content + design::SPACING_EXTRA_SMALL + 2 * WORLD_ENTITY_FOCUS_RING_CLEARANCE);
}

void WorldEntityTree::SetEmptyText(const QString& text)
{
    mEmptyLabel->setText(text);
    mEmptyLabel->setAccessibleName(text);
    mEmptyLabel->setVisible(text.isEmpty() == false);
    placeEmptyLabel();
}

QString WorldEntityTree::GetEmptyText() const
{
    return mEmptyLabel->isHidden() == true ? QString() : mEmptyLabel->text();
}

void WorldEntityTree::drawRow(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    // The hover fills the whole row, indentation included, in the hover surface: quieter than the selection.
    if (IsSameRow(mHoveredIndex, index) == true && index.flags().testFlag(Qt::ItemIsEnabled) == true &&
        selectionModel()->isSelected(index.siblingAtColumn(WORLD_ENTITY_NAME_COLUMN)) == false)
    {
        painter->fillRect(QRect(0, option.rect.top(), viewport()->width(), option.rect.height()),
                          GetHoverRowColour(palette()));
    }
    QTreeWidget::drawRow(painter, option, index);
}

bool WorldEntityTree::viewportEvent(QEvent* event)
{
    switch (event->type())
    {
        case QEvent::MouseMove:
            setHoveredIndex(indexAt(static_cast<const QMouseEvent*>(event)->position().toPoint()));
            break;
        case QEvent::Leave:
        case QEvent::HoverLeave:
            setHoveredIndex(QModelIndex());
            break;
        default:
            break;
    }
    return QTreeWidget::viewportEvent(event);
}

void WorldEntityTree::focusInEvent(QFocusEvent* event)
{
    QTreeWidget::focusInEvent(event);
    updateSelectionColour();
}

void WorldEntityTree::focusOutEvent(QFocusEvent* event)
{
    QTreeWidget::focusOutEvent(event);
    // The entity menu takes focus while it is open; the list it was opened from stays the active one.
    if (event->reason() != Qt::PopupFocusReason)
    {
        updateSelectionColour();
    }
}

void WorldEntityTree::changeEvent(QEvent* event)
{
    QTreeWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
    {
        updateSelectionColour();
    }
}

void WorldEntityTree::resizeEvent(QResizeEvent* event)
{
    QTreeWidget::resizeEvent(event);
    placeEmptyLabel();
}

void WorldEntityTree::setHoveredIndex(const QModelIndex& index)
{
    if (IsSameRow(mHoveredIndex, index) == true || (mHoveredIndex.isValid() == false && index.isValid() == false))
    {
        return;
    }
    mHoveredIndex = index;
    viewport()->update();
}

void WorldEntityTree::updateSelectionColour()
{
    if (mIsUpdatingPalette == true)
    {
        return;
    }
    const QPalette inherited =
        parentWidget() != nullptr ? parentWidget()->palette() : QApplication::palette(static_cast<QWidget*>(this));
    const QColor selection = hasFocus() == true
                                 ? inherited.color(QPalette::Active, QPalette::Highlight)
                                 : GetInactiveSelectionColour(inherited, GetThemePreferences().IsHighContrast);
    if (palette().color(QPalette::Active, QPalette::Highlight) == selection &&
        palette().color(QPalette::Inactive, QPalette::Highlight) == selection)
    {
        return;
    }
    QPalette next = palette();
    next.setColor(QPalette::Active, QPalette::Highlight, selection);
    next.setColor(QPalette::Inactive, QPalette::Highlight, selection);
    mIsUpdatingPalette = true;
    setPalette(next);
    mIsUpdatingPalette = false;
}

void WorldEntityTree::placeEmptyLabel()
{
    const QRect area = viewport()->rect().adjusted(design::SPACING_MEDIUM,
                                                   design::SPACING_MEDIUM,
                                                   -design::SPACING_MEDIUM,
                                                   -design::SPACING_MEDIUM);
    mEmptyLabel->setGeometry(area.left(), area.top(), area.width(), mEmptyLabel->heightForWidth(area.width()));
}

WorldEntitySearch::WorldEntitySearch(WorldEntityTree& inoutEntities, QWidget* parentOrNull)
    : QWidget(parentOrNull), mEntities(inoutEntities), mSearch(new QLineEdit(this)), mCount(new QLabel(this)),
      mFilterButton(new QToolButton(this)), mFilterActions(new QActionGroup(this)), mGroupAction(nullptr)
{
    // The count sits at the end of the search row in the quiet text colour ("37", "5 of 37"), so it costs no line.
    QHBoxLayout* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    mSearch->setObjectName(QStringLiteral("worldEntitySearch"));
    mSearch->setAccessibleName(QStringLiteral("Search World entities"));
    mSearch->setPlaceholderText(QStringLiteral("Search entities…"));
    mSearch->setToolTip(
        QStringLiteral("Filter by name, label, stable ID or project tag (case insensitive). Ancestors "
                       "of matches remain visible for context. Clear the search to show all entities."));
    mSearch->setClearButtonEnabled(true);
    mCount->setObjectName(QStringLiteral("worldEntityCount"));
    mCount->setTextFormat(Qt::PlainText);
    mCount->setProperty("visualRole", QStringLiteral("secondary"));
    // The type filter and the editor-only grouping share one menu at the end of the row.
    mFilterButton->setObjectName(QStringLiteral("worldEntityFilter"));
    mFilterButton->setAccessibleName(QStringLiteral("Filter World entities"));
    mFilterButton->setIcon(GetEditorIcon(EditorIcon::Configuration));
    mFilterButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mFilterButton->setAutoRaise(true);
    mFilterButton->setCheckable(true);
    mFilterButton->setPopupMode(QToolButton::InstantPopup);
    QMenu* filterMenu = new QMenu(mFilterButton);
    filterMenu->setObjectName(QStringLiteral("worldEntityFilterMenu"));
    filterMenu->setToolTipsVisible(true);
    mFilterActions->setExclusive(true);
    for (const FilterChoice& choice : FILTER_CHOICES)
    {
        QAction* action = filterMenu->addAction(QString::fromUtf8(choice.Text));
        action->setObjectName(QString::fromLatin1(choice.ObjectName));
        action->setCheckable(true);
        action->setChecked(choice.Filter == mFilter);
        action->setData(static_cast<foundation::int32>(choice.Filter));
        mFilterActions->addAction(action);
    }
    filterMenu->addSeparator();
    mGroupAction = filterMenu->addAction(QStringLiteral("Group by Name Prefix"));
    mGroupAction->setObjectName(QStringLiteral("worldEntityGroupByPrefix"));
    mGroupAction->setCheckable(true);
    mGroupAction->setToolTip(QStringLiteral("List entities whose names share a prefix, such as “Shelf · …”, under one "
                                            "row. Only this list changes; the World and its entities do not."));
    mFilterButton->setMenu(filterMenu);
    layout->addWidget(mSearch, 1);
    layout->addWidget(mCount);
    layout->addWidget(mFilterButton);
    connect(mSearch, &QLineEdit::textChanged, this, [this]() { refresh(); });
    connect(mFilterActions, &QActionGroup::triggered, this, [this](const QAction* action) {
        SetFilter(static_cast<WorldEntityFilter>(action->data().toInt()));
    });
    connect(mGroupAction, &QAction::toggled, this, [this](bool isChecked) { SetGroupedByPrefix(isChecked); });
    connect(&mEntities, &QTreeWidget::itemCollapsed, this, [this]() { deselectCollapsedRows(); });
    // A group row is not an entity: double-clicking it opens or closes it rather than framing anything.
    connect(&mEntities, &QTreeWidget::itemDoubleClicked, this, [](QTreeWidgetItem* item) {
        if (item != nullptr && IsGroupRow(*item) == true)
        {
            item->setExpanded(item->isExpanded() == false);
        }
    });
    // The name takes the width; the eye column fits its icon at the right edge.
    mEntities.setColumnCount(WORLD_ENTITY_VISIBILITY_COLUMN + 1);
    mEntities.header()->setStretchLastSection(false);
    mEntities.header()->setSectionResizeMode(WORLD_ENTITY_NAME_COLUMN, QHeaderView::Stretch);
    mEntities.header()->setSectionResizeMode(WORLD_ENTITY_VISIBILITY_COLUMN, QHeaderView::ResizeToContents);
    mEntities.viewport()->installEventFilter(this);
    updateFilterButton();
    refresh();
}

bool WorldEntitySearch::eventFilter(QObject* watchedOrNull, QEvent* eventOrNull)
{
    const QEvent::Type type = eventOrNull != nullptr ? eventOrNull->type() : QEvent::None;
    if (watchedOrNull != mEntities.viewport() ||
        (type != QEvent::MouseButtonPress && type != QEvent::MouseButtonRelease && type != QEvent::MouseButtonDblClick))
    {
        return QWidget::eventFilter(watchedOrNull, eventOrNull);
    }
    const QMouseEvent* mouse = static_cast<const QMouseEvent*>(eventOrNull);
    const QTreeWidgetItem* itemOrNull = mEntities.itemAt(mouse->position().toPoint());
    const QModelIndex index = mEntities.indexAt(mouse->position().toPoint());
    if (itemOrNull == nullptr || index.column() != WORLD_ENTITY_VISIBILITY_COLUMN ||
        static_cast<WorldEntityVisibility>(itemOrNull->data(WORLD_ENTITY_VISIBILITY_COLUMN, Qt::UserRole).toInt()) ==
            WorldEntityVisibility::NotApplicable)
    {
        return QWidget::eventFilter(watchedOrNull, eventOrNull);
    }
    // The eye is a toggle of its own: the click keeps the selection and a double click does not frame the entity.
    if (type == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton)
    {
        Q_EMIT VisibilityToggleRequested(itemOrNull->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString());
    }
    return true;
}

void WorldEntitySearch::Rebuild(const WorldDocument& document,
                                const QStringList& selection,
                                const QString& current,
                                const QJsonObject& renderableBinding)
{
    mDocumentOrNull = &document;
    mRenderableBinding = renderableBinding;
    const QSignalBlocker blocker(&mEntities);
    QSet<QString> collapsed;
    QSet<QString> collapsedGroups;
    for (QTreeWidgetItemIterator iterator(&mEntities); *iterator != nullptr; ++iterator)
    {
        const QTreeWidgetItem* item = *iterator;
        if (item->childCount() > 0 && item->isExpanded() == false)
        {
            if (IsGroupRow(*item) == true)
            {
                collapsedGroups.insert(item->data(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_GROUP_ROLE).toString());
            }
            else
            {
                collapsed.insert(item->data(0, Qt::UserRole).toString());
            }
        }
    }

    mEntities.clear();
    const QJsonArray entities = document.Draft().value(QStringLiteral("entities")).toArray();
    QHash<QString, QTreeWidgetItem*> rows;
    rows.reserve(entities.size());
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QString key = document.GetEntityKey(entity);
        QTreeWidgetItem* item = new QTreeWidgetItem();
        item->setData(0, Qt::UserRole, key);
        rows.insert(key, item);
    }
    // Allocate all rows first so authored order need not put a parent before its children.
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QString key = document.GetEntityKey(entity);
        QTreeWidgetItem* item = rows.value(key);
        const QString parentKey = document.GetHierarchyParent(entity);
        QTreeWidgetItem* parentOrNull = rows.value(parentKey);
        if (parentOrNull != nullptr)
        {
            parentOrNull->addChild(item);
        }
        else
        {
            mEntities.addTopLevelItem(item);
        }
    }
    describeRows(document, rows);
    if (mIsGroupedByPrefix == true)
    {
        groupByPrefix();
    }
    // Disclosure arrows only where there is something to open, so a flat World does not lose an indent to them.
    bool hasBranches = false;
    for (foundation::int32 index = 0; index < mEntities.topLevelItemCount() && hasBranches == false; ++index)
    {
        hasBranches = mEntities.topLevelItem(index)->childCount() > 0;
    }
    mEntities.setRootIsDecorated(hasBranches);
    mEntities.expandAll();
    for (foundation::int32 index = 0; index < mEntities.topLevelItemCount(); ++index)
    {
        QTreeWidgetItem* item = mEntities.topLevelItem(index);
        if (IsGroupRow(*item) == true &&
            collapsedGroups.contains(item->data(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_GROUP_ROLE).toString()) == true)
        {
            item->setExpanded(false);
        }
    }
    for (const QString& key : collapsed)
    {
        QTreeWidgetItem* itemOrNull = rows.value(key);
        if (itemOrNull != nullptr)
        {
            itemOrNull->setExpanded(false);
        }
    }
    for (const QString& key : selection)
    {
        QTreeWidgetItem* itemOrNull = rows.value(key);
        if (itemOrNull != nullptr)
        {
            ExpandAncestors(*itemOrNull);
            itemOrNull->setSelected(true);
        }
    }
    mEntities.setCurrentItem(rows.value(current), 0, QItemSelectionModel::NoUpdate);
    refresh();
}

void WorldEntitySearch::describeRows(const WorldDocument& document, const QHash<QString, QTreeWidgetItem*>& rows)
{
    const QSet<QString> hiddenSceneKeys = GetHiddenSceneEntityKeys(document.Draft());
    const QJsonArray entities = document.Draft().value(QStringLiteral("entities")).toArray();
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QString key = document.GetEntityKey(entity);
        QTreeWidgetItem* itemOrNull = rows.value(key);
        if (itemOrNull == nullptr)
        {
            continue;
        }
        const QString name = entity.value(QStringLiteral("name")).toString();
        const QString label = document.GetEntityLabel(entity);
        const QStringList tags = GetEntityProjectTags(document, entity);
        const WorldEntityKind kind = GetWorldEntityKind(entity);
        itemOrNull->setText(WORLD_ENTITY_NAME_COLUMN, name);
        itemOrNull->setIcon(WORLD_ENTITY_NAME_COLUMN, GetEditorIcon(GetKindIcon(kind)));
        itemOrNull->setData(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_KIND_ROLE, static_cast<foundation::int32>(kind));
        itemOrNull->setData(WORLD_ENTITY_NAME_COLUMN,
                            WORLD_ENTITY_SEARCH_ROLE,
                            (QStringList{name, label, key} + tags).join(QLatin1Char('\n')));
        const WorldEntityVisibility visibility =
            GetWorldEntityVisibility(document, entity, mRenderableBinding, hiddenSceneKeys);
        QString hiddenAncestorName;
        // The nearest hidden ancestor is the one to show. A chain is at most every entity long.
        QString ancestor =
            visibility == WorldEntityVisibility::HiddenByParent ? document.GetHierarchyParent(entity) : QString();
        for (qsizetype depth = 0; depth < entities.size() && ancestor.isEmpty() == false; ++depth)
        {
            const QJsonObject ancestorEntity = document.Entity(ancestor);
            if (IsWorldSceneSlotMarkedHidden(ancestorEntity) == true)
            {
                hiddenAncestorName = ancestorEntity.value(QStringLiteral("name")).toString();
                break;
            }
            ancestor = ReadWorldSceneSlot(ancestorEntity).value(QStringLiteral("parent")).toString();
        }
        ShowVisibility(*itemOrNull, visibility, hiddenAncestorName);
        // The full name heads the tip, so a name the column elides can still be read in full.
        QStringList tip;
        if (name.isEmpty() == false)
        {
            tip.append(name);
        }
        const QString state = DescribeVisibility(visibility, hiddenAncestorName);
        tip.append(state.isEmpty() == true ? GetKindName(kind) : GetKindName(kind) + QStringLiteral(" · ") + state);
        if (label != name && label != key)
        {
            tip.append(label);
        }
        if (tags.isEmpty() == false)
        {
            tip.append(QStringLiteral("Tags: ") + tags.join(QStringLiteral(", ")));
        }
        tip.append(key);
        tip.append(QStringLiteral("Double-click or press F to frame it in the viewport."));
        itemOrNull->setToolTip(WORLD_ENTITY_NAME_COLUMN, tip.join(QLatin1Char('\n')));
    }
}

void WorldEntitySearch::UpdateLabels(const WorldDocument& document)
{
    QHash<QString, QTreeWidgetItem*> rows;
    for (QTreeWidgetItemIterator iterator(&mEntities); *iterator != nullptr; ++iterator)
    {
        QTreeWidgetItem* item = *iterator;
        if (IsGroupRow(*item) == true)
        {
            continue;
        }
        rows.insert(item->data(0, Qt::UserRole).toString(), item);
    }
    describeRows(document, rows);
}

void WorldEntitySearch::RevealEntity(const QString& id)
{
    for (QTreeWidgetItemIterator iterator(&mEntities); *iterator != nullptr; ++iterator)
    {
        QTreeWidgetItem* item = *iterator;
        if (IsGroupRow(*item) == false && item->data(0, Qt::UserRole).toString() == id)
        {
            ExpandAncestors(*item);
            if (item->flags().testFlag(Qt::ItemIsSelectable) == false)
            {
                mSearch->clear();
                SetFilter(WorldEntityFilter::All);
            }
            return;
        }
    }
}

void WorldEntitySearch::SetFilter(WorldEntityFilter filter)
{
    if (filter == mFilter)
    {
        return;
    }
    mFilter = filter;
    updateFilterButton();
    refresh();
}

void WorldEntitySearch::SetGroupedByPrefix(bool isGrouped)
{
    if (isGrouped == mIsGroupedByPrefix)
    {
        return;
    }
    mIsGroupedByPrefix = isGrouped;
    {
        const QSignalBlocker blocker(mGroupAction);
        mGroupAction->setChecked(isGrouped);
    }
    if (mDocumentOrNull == nullptr)
    {
        return;
    }
    QStringList selection;
    for (const QTreeWidgetItem* item : mEntities.selectedItems())
    {
        selection.append(item->data(0, Qt::UserRole).toString());
    }
    const QTreeWidgetItem* currentOrNull = mEntities.currentItem();
    const QString current = currentOrNull != nullptr && IsGroupRow(*currentOrNull) == false
                                ? currentOrNull->data(0, Qt::UserRole).toString()
                                : QString();
    Rebuild(*mDocumentOrNull, selection, current, mRenderableBinding);
    if (currentOrNull != nullptr && mEntities.currentItem() != nullptr)
    {
        mEntities.scrollToItem(mEntities.currentItem());
    }
}

void WorldEntitySearch::groupByPrefix()
{
    QList<QTreeWidgetItem*> topLevel;
    while (mEntities.topLevelItemCount() > 0)
    {
        topLevel.append(mEntities.takeTopLevelItem(0));
    }
    QHash<QString, foundation::int32> counts;
    for (const QTreeWidgetItem* item : topLevel)
    {
        const QString prefix = GetWorldEntityNamePrefix(item->text(WORLD_ENTITY_NAME_COLUMN));
        if (prefix.isEmpty() == false)
        {
            counts[prefix] += 1;
        }
    }
    // A group takes the place of its first member, so the list keeps the authored order of its first appearances.
    QHash<QString, QTreeWidgetItem*> groups;
    for (QTreeWidgetItem* item : topLevel)
    {
        const QString prefix = GetWorldEntityNamePrefix(item->text(WORLD_ENTITY_NAME_COLUMN));
        const foundation::int32 count = counts.value(prefix);
        if (prefix.isEmpty() == true || count < MINIMUM_GROUP_SIZE)
        {
            mEntities.addTopLevelItem(item);
            continue;
        }
        QTreeWidgetItem* groupOrNull = groups.value(prefix);
        if (groupOrNull == nullptr)
        {
            groupOrNull = new QTreeWidgetItem(QStringList{QStringLiteral("%1 (%2)").arg(prefix).arg(count)});
            groupOrNull->setData(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_GROUP_ROLE, prefix);
            groupOrNull->setData(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole, QString());
            groupOrNull->setFlags(Qt::ItemIsEnabled);
            groupOrNull->setIcon(WORLD_ENTITY_NAME_COLUMN, GetEditorIcon(EditorIcon::Folder));
            groupOrNull->setToolTip(WORLD_ENTITY_NAME_COLUMN,
                                    QStringLiteral("%1 entities named “%2 · …”.\nGroups only organize this list; they "
                                                   "are not saved and do not change the World.")
                                        .arg(count)
                                        .arg(prefix));
            groups.insert(prefix, groupOrNull);
            mEntities.addTopLevelItem(groupOrNull);
        }
        groupOrNull->addChild(item);
    }
}

void WorldEntitySearch::updateFilterButton()
{
    const FilterChoice& choice = GetFilterChoice(mFilter);
    for (QAction* action : mFilterActions->actions())
    {
        const QSignalBlocker blocker(action);
        action->setChecked(static_cast<WorldEntityFilter>(action->data().toInt()) == mFilter);
    }
    mFilterButton->setChecked(mFilter != WorldEntityFilter::All);
    mFilterButton->setToolTip(
        mFilter == WorldEntityFilter::All
            ? QStringLiteral("Filter by type (showing all entities), or group entities by name prefix")
            : QStringLiteral("Showing %1 only. Choose All Entities to show every entity.")
                  .arg(QString::fromUtf8(choice.Noun)));
}

void WorldEntitySearch::updateEmptyText(foundation::int32 totalCount,
                                        foundation::int32 matchCount,
                                        const QString& query)
{
    const bool isFiltering = query.isEmpty() == false || mFilter != WorldEntityFilter::All;
    if (totalCount == 0)
    {
        mEntities.SetEmptyText(QStringLiteral("This World has no entities yet.\nRight-click here to add one."));
        return;
    }
    if (isFiltering == false || matchCount > 0)
    {
        mEntities.SetEmptyText(QString());
        return;
    }
    const QString noun = QString::fromUtf8(GetFilterChoice(mFilter).Noun);
    const QString subject = query.isEmpty() == true ? QStringLiteral("No %1 in this World.").arg(noun)
                                                    : QStringLiteral("No %1 match “%2”.").arg(noun, query);
    const QString recovery =
        mFilter == WorldEntityFilter::All ? QStringLiteral("Clear the search to show every entity.")
        : query.isEmpty() == true ? QStringLiteral("Choose All Entities in the filter menu to show every entity.")
                                  : QStringLiteral("Clear the search or choose All Entities to show every entity.");
    mEntities.SetEmptyText(subject + QLatin1Char('\n') + recovery);
}

void WorldEntitySearch::refresh()
{
    const QString query = mSearch->text().trimmed();
    const bool isFiltering = query.isEmpty() == false || mFilter != WorldEntityFilter::All;
    QSet<QTreeWidgetItem*> matches;
    QSet<QTreeWidgetItem*> ancestors;
    foundation::int32 totalCount = 0;
    for (QTreeWidgetItemIterator iterator(&mEntities); *iterator != nullptr; ++iterator)
    {
        QTreeWidgetItem* item = *iterator;
        if (IsGroupRow(*item) == true)
        {
            continue;
        }
        ++totalCount;
        if (isFiltering == false)
        {
            continue;
        }
        const WorldEntityKind kind =
            static_cast<WorldEntityKind>(item->data(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_KIND_ROLE).toInt());
        const WorldEntityVisibility visibility =
            static_cast<WorldEntityVisibility>(item->data(WORLD_ENTITY_VISIBILITY_COLUMN, Qt::UserRole).toInt());
        const bool isQueryMatch =
            query.isEmpty() == true || item->data(WORLD_ENTITY_NAME_COLUMN, WORLD_ENTITY_SEARCH_ROLE)
                                           .toString()
                                           .contains(query, Qt::CaseInsensitive);
        if (isQueryMatch == true && IsWorldEntityInFilter(mFilter, kind, visibility) == true)
        {
            matches.insert(item);
            for (QTreeWidgetItem* ancestorOrNull = item->parent();
                 ancestorOrNull != nullptr && ancestors.contains(ancestorOrNull) == false;
                 ancestorOrNull = ancestorOrNull->parent())
            {
                ancestors.insert(ancestorOrNull);
            }
        }
    }
    bool hasSelectionChanged = false;
    {
        const QSignalBlocker blocker(&mEntities);
        for (QTreeWidgetItemIterator iterator(&mEntities); *iterator != nullptr; ++iterator)
        {
            QTreeWidgetItem* item = *iterator;
            const bool isAncestor = ancestors.contains(item);
            if (IsGroupRow(*item) == true)
            {
                item->setHidden(isFiltering == true && isAncestor == false);
                if (isAncestor == true)
                {
                    item->setExpanded(true);
                }
                continue;
            }
            const bool isMatch = isFiltering == false || matches.contains(item) == true;
            if (isMatch == false && DeselectRow(mEntities, *item) == true)
            {
                hasSelectionChanged = true;
            }
            // Context rows keep the path readable without joining Select All or other group edits.
            item->setFlags(isMatch == true ? item->flags() | Qt::ItemIsSelectable
                                           : item->flags() & ~Qt::ItemIsSelectable);
            item->setHidden(isMatch == false && isAncestor == false);
            if (isAncestor == true)
            {
                item->setExpanded(true);
            }
        }
    }
    const foundation::int32 matchCount = static_cast<foundation::int32>(matches.size());
    mCount->setText(isFiltering == false ? QString::number(totalCount)
                                         : QStringLiteral("%1 of %2").arg(matchCount).arg(totalCount));
    const QString spoken = isFiltering == false
                               ? QStringLiteral("%1 entities").arg(totalCount)
                               : QStringLiteral("%1 of %2 entities match").arg(matchCount).arg(totalCount);
    mCount->setAccessibleName(spoken);
    mCount->setToolTip(matchCount == 0 && isFiltering == true
                           ? QStringLiteral("No matching entities. Clear or change the search to show entities.")
                           : spoken);
    updateEmptyText(totalCount, matchCount, query);
    if (hasSelectionChanged == true)
    {
        Q_EMIT SelectionChanged();
    }
}

void WorldEntitySearch::deselectCollapsedRows()
{
    bool hasSelectionChanged = false;
    {
        // Rebuild the inspector once even when a branch or query hides a large selected group.
        const QSignalBlocker blocker(&mEntities);
        for (QTreeWidgetItem* item : mEntities.selectedItems())
        {
            if (IsBranchExpanded(*item) == false && DeselectRow(mEntities, *item) == true)
            {
                hasSelectionChanged = true;
            }
        }
        QTreeWidgetItem* currentOrNull = mEntities.currentItem();
        if (currentOrNull != nullptr && IsBranchExpanded(*currentOrNull) == false &&
            DeselectRow(mEntities, *currentOrNull) == true)
        {
            hasSelectionChanged = true;
        }
    }
    if (hasSelectionChanged == true)
    {
        Q_EMIT SelectionChanged();
    }
}
} // namespace ludus::editor
