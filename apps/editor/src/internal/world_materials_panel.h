#pragma once

#include "internal/world_list_fit.h"

#include <QString>
#include <QVector>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QEvent;
class QJsonObject;
class QPushButton;
class QShowEvent;
class QTreeWidget;
class QTreeWidgetItem;
QT_END_NAMESPACE

namespace ludus::editor
{
class CaptionLabel;
class WorldDocument;
struct RenderScene;

struct WorldMaterialUser final
{
    QString EntityId;
    QString Name;

    [[nodiscard]] bool operator==(const WorldMaterialUser&) const = default;
};

struct WorldMaterialRow final
{
    QString ResourceId;
    QString Name;
    QVector<WorldMaterialUser> Users;

    [[nodiscard]] bool operator==(const WorldMaterialRow&) const = default;
};

/// Group imported renderables in the applied World by effective resource ID. Names are borrowed
/// from the decoded viewport only when its level associates the renderable with that same resource.
[[nodiscard]] QVector<WorldMaterialRow> CollectWorldMaterialRows(const WorldDocument& world,
                                                                 const QJsonObject& presentedLevel,
                                                                 const RenderScene& presentedScene);

/// The World sidebar's resource list. Expanding a resource reveals its renderables.
class WorldMaterialsPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit WorldMaterialsPanel(QWidget* parent);
    void SetRows(const QVector<WorldMaterialRow>& rows);
    void RevealResource(const QString& id);
    void ShowMissingRenderable();
    void ShowScatteringReport(const QString& report);
    void ShowStatus(const QString& message);
    /// The height this panel wants at its current width: its list fitted to its visible rows (WorldListFit), plus
    /// its actions and caption. The World sidebar sizes the divider above its tabs from it.
    [[nodiscard]] foundation::int32 GetPreferredHeight() const;

Q_SIGNALS:
    /// The rows or the expanded materials changed, so the height GetPreferredHeight reports may have too.
    void PreferredHeightChanged();
    void RenderableActivated(const QString& entityId);
    void ScatteringCheckRequested(const QString& entityId);
    void MaterialEditRequested(const QString& entityId);

private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    /// Fit the list to its visible rows and tell the sidebar when that changed the height the panel wants.
    void fitList();
    [[nodiscard]] bool tryActivateRenderable(const QTreeWidgetItem* itemOrNull);
    void updateActions();

    QTreeWidget* mTree;
    WorldListFit mListFit;
    QPushButton* mCopy;
    QPushButton* mEdit;
    QPushButton* mCheck;
    CaptionLabel* mStatus;
    QVector<WorldMaterialRow> mRows;
};
} // namespace ludus::editor
