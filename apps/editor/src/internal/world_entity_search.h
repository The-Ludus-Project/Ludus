#pragma once

#include "internal/world_visibility.h"

#include <ludus/foundation/base/types.h>

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QModelIndex>
#include <QPersistentModelIndex>
#include <QString>
#include <QStringList>
#include <QTreeWidget>
#include <QWidget>

class QAction;
class QActionGroup;
class QEvent;
class QFocusEvent;
class QLabel;
class QLineEdit;
class QPainter;
class QPalette;
class QResizeEvent;
class QToolButton;

namespace ludus::editor
{
class WorldDocument;

/// Entity tree column that shows the entity's name, kind icon and stable key (Qt::UserRole).
inline constexpr foundation::int32 WORLD_ENTITY_NAME_COLUMN = 0;
/// Entity tree column that shows the eye of an entity with a mesh; its Qt::UserRole holds the WorldEntityVisibility.
inline constexpr foundation::int32 WORLD_ENTITY_VISIBILITY_COLUMN = 1;
/// Name column role holding the row's WorldEntityKind.
inline constexpr foundation::int32 WORLD_ENTITY_KIND_ROLE = Qt::UserRole + 1;
/// Name column role holding the text the search matches: the name, the label, the stable key and the IDs of the
/// attached project tags, one per line.
inline constexpr foundation::int32 WORLD_ENTITY_SEARCH_ROLE = Qt::UserRole + 2;
/// Name column role holding the shared name prefix of an editor-only group row; empty on entity rows.
inline constexpr foundation::int32 WORLD_ENTITY_GROUP_ROLE = Qt::UserRole + 3;

/// Pixels between a row's edge and the focus ring drawn inside the current row, above and below its content.
inline constexpr foundation::int32 WORLD_ENTITY_FOCUS_RING_CLEARANCE = 1;

/// What an entity is, from the components it carries. It picks the row's icon and the type filter it passes.
enum class WorldEntityKind : foundation::uint8
{
    Empty,      ///< No mesh, light or other drawn component, such as a parent that only holds a Transform.
    Mesh,       ///< An authored mesh (a Renderable), analytic sphere, plane, half-plane or planar mask.
    SceneMesh,  ///< A mesh placed by an imported scene.
    Terrain,    ///< A heightfield terrain.
    Light,      ///< A point, spot or fixture light.
    Sun,        ///< A directional light, such as a Sun or Moon.
    Camera,     ///< A camera.
    Player,     ///< A First Person Player.
    Atmosphere, ///< The sky and its clouds.
    /// A volume that shapes light without being drawn (GI probes, apertures, absorbing media), or a virtual detector.
    Volume,
};

/// Which entities the hierarchy lists. Every filter keeps the ancestors of a match for context.
enum class WorldEntityFilter : foundation::uint8
{
    All,
    Meshes,            ///< Authored and imported meshes and terrain.
    Lights,            ///< Lights, the Sun and the Moon.
    CamerasAndPlayers, ///< Cameras and First Person Players.
    Environment,       ///< The Atmosphere and lighting volumes.
    Hidden,            ///< Meshes hidden by their own setting or a hidden parent.
};

/// Classify an entity from its components.
[[nodiscard]] WorldEntityKind GetWorldEntityKind(const QJsonObject& entity);
/// Whether an entity of the kind and visibility passes the filter.
[[nodiscard]] bool
IsWorldEntityInFilter(WorldEntityFilter filter, WorldEntityKind kind, WorldEntityVisibility visibility) noexcept;
/// The part of an entity name before " · " (as in "Shelf · timber blocker 1"), or an empty string when it has none.
[[nodiscard]] QString GetWorldEntityNamePrefix(const QString& name);
/// Whether a row paints its eye. A visible mesh shows it only while its row is hovered or selected, so a long list
/// is not a column of identical eyes; a hidden mesh always shows the closed eye.
[[nodiscard]] bool
ShouldShowWorldEntityVisibility(WorldEntityVisibility visibility, bool isRowHovered, bool isRowSelected) noexcept;
/// The fill of a selected row while its list does not have keyboard focus: the selection colour halfway to the list
/// background, so the active list reads at a glance and the inactive one still shows what is selected. High contrast
/// keeps the full selection colour.
[[nodiscard]] QColor GetInactiveSelectionColour(const QPalette& palette, bool isHighContrast);

/// @brief The World entity list: a tree with a full-row hover, a quieter selection while another control has focus,
/// an eye that steps back until it is needed, and a message in place of rows when it lists nothing.
///
/// The workspace owns it and the rows; WorldEntitySearch fills it.
class WorldEntityTree final : public QTreeWidget
{
    Q_OBJECT
public:
    explicit WorldEntityTree(QWidget* parentOrNull);
    /// The row under the pointer, or an invalid index.
    [[nodiscard]] QModelIndex GetHoveredIndex() const
    {
        return mHoveredIndex;
    }
    /// Height of every row: one line of text or one icon, the extra-small spacing and room for the focus ring, so a
    /// long World stays dense while each row is still an easy target (22 logical pixels with a 16 pixel icon).
    [[nodiscard]] foundation::int32 GetRowHeight() const;
    /// Show the text in place of rows, or nothing when it is empty. The message never takes mouse clicks, so a right
    /// click on it still opens the entity menu.
    void SetEmptyText(const QString& text);
    /// The message shown while the list has no rows to show; empty while it shows rows.
    [[nodiscard]] QString GetEmptyText() const;
    /// The empty-state label, for layout tests.
    [[nodiscard]] const QLabel& GetEmptyLabel() const
    {
        return *mEmptyLabel;
    }

protected:
    void drawRow(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    bool viewportEvent(QEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void setHoveredIndex(const QModelIndex& index);
    void updateSelectionColour();
    void placeEmptyLabel();

    QPersistentModelIndex mHoveredIndex;
    QLabel* mEmptyLabel;
    bool mIsUpdatingPalette = false;
};

/// Builds and filters the World entity tree. The workspace owns the borrowed tree and document.
class WorldEntitySearch final : public QWidget
{
    Q_OBJECT
public:
    WorldEntitySearch(WorldEntityTree& inoutEntities, QWidget* parentOrNull);
    /// Rebuild rows from the validated draft, retaining expansion and selection by entity key.
    /// @param renderableBinding The World's Renderable binding, as for GetWorldEntityVisibility.
    void Rebuild(const WorldDocument& document,
                 const QStringList& selection,
                 const QString& current,
                 const QJsonObject& renderableBinding);
    /// Update names, tooltips and searched text in place so applying inspector edits preserves focus. The current
    /// query is not applied again: a renamed row stays listed until the query or filter changes.
    void UpdateLabels(const WorldDocument& document);
    /// Reveal an entity requested by viewport picking or diagnostic navigation.
    void RevealEntity(const QString& id);
    /// List only the entities the filter passes. The search text still applies.
    void SetFilter(WorldEntityFilter filter);
    [[nodiscard]] WorldEntityFilter GetFilter() const noexcept
    {
        return mFilter;
    }
    /// Group top-level entities that share a name prefix ("Shelf · ...") under an editor-only row. Nothing in the
    /// World changes: the group rows are not entities, cannot be selected and are never saved.
    void SetGroupedByPrefix(bool isGrouped);
    [[nodiscard]] bool IsGroupedByPrefix() const noexcept
    {
        return mIsGroupedByPrefix;
    }

Q_SIGNALS:
    /// Filtering or collapsing hid selected rows or the current row.
    void SelectionChanged();
    /// The eye of the entity with this key was clicked. The click neither selects the row nor frames the entity.
    void VisibilityToggleRequested(const QString& key);

protected:
    bool eventFilter(QObject* watchedOrNull, QEvent* eventOrNull) override;

private:
    void refresh();
    /// Write what each row shows and is searched by. Rebuild and UpdateLabels share it, so they cannot disagree.
    void describeRows(const WorldDocument& document, const QHash<QString, QTreeWidgetItem*>& rows);
    void deselectCollapsedRows();
    void groupByPrefix();
    void updateEmptyText(foundation::int32 totalCount, foundation::int32 matchCount, const QString& query);
    void updateFilterButton();

    WorldEntityTree& mEntities;
    QLineEdit* mSearch;
    QLabel* mCount;
    QToolButton* mFilterButton;
    QActionGroup* mFilterActions;
    QAction* mGroupAction;
    /// The document and binding of the last Rebuild, so switching the grouping can rebuild the rows on its own.
    const WorldDocument* mDocumentOrNull = nullptr;
    QJsonObject mRenderableBinding;
    WorldEntityFilter mFilter = WorldEntityFilter::All;
    bool mIsGroupedByPrefix = false;
};
} // namespace ludus::editor
