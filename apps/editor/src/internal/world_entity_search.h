#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QWidget>

class QEvent;
class QLabel;
class QLineEdit;
class QTreeWidget;

namespace ludus::editor
{
class WorldDocument;

/// Entity tree column that shows the entity's name, kind icon and stable key (Qt::UserRole).
inline constexpr foundation::int32 WORLD_ENTITY_NAME_COLUMN = 0;
/// Entity tree column that shows the eye of an entity with a mesh; its Qt::UserRole holds the WorldEntityVisibility.
inline constexpr foundation::int32 WORLD_ENTITY_VISIBILITY_COLUMN = 1;

/// Builds and filters the World entity tree. The workspace owns the borrowed tree and document.
class WorldEntitySearch final : public QWidget
{
    Q_OBJECT
public:
    WorldEntitySearch(QTreeWidget& inoutEntities, QWidget* parentOrNull);
    /// Rebuild rows from the validated draft, retaining expansion and selection by entity key.
    /// @param renderableBinding The World's Renderable binding, as for GetWorldEntityVisibility.
    void Rebuild(const WorldDocument& document,
                 const QStringList& selection,
                 const QString& current,
                 const QJsonObject& renderableBinding);
    /// Update displayed names in place so applying inspector edits preserves focus.
    void UpdateLabels(const WorldDocument& document);
    /// Reveal an entity requested by viewport picking or diagnostic navigation.
    void RevealEntity(const QString& id);

Q_SIGNALS:
    /// Filtering or collapsing hid selected rows or the current row.
    void SelectionChanged();
    /// The eye of the entity `key` was clicked. The click neither selects the row nor frames the entity.
    void VisibilityToggleRequested(const QString& key);

protected:
    bool eventFilter(QObject* watchedOrNull, QEvent* eventOrNull) override;

private:
    void refresh();
    void deselectCollapsedRows();

    QTreeWidget& mEntities;
    QLineEdit* mSearch;
    QLabel* mCount;
};
} // namespace ludus::editor
