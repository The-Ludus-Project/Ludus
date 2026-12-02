#pragma once

#include <ludus/foundation/base/types.h>

#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QEvent;
class QJsonObject;
class QLabel;
class QListWidget;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
[[nodiscard]] bool IsRenderGraphPlanActivationKey(const QEvent& event);

/// Read-only relationships from the optional compiler report for one accepted plan.
/// The Operations pane hosts the reverse links to this view.
class RenderGraphPlanResourceUses final : public QWidget
{
    Q_OBJECT
public:
    explicit RenderGraphPlanResourceUses(QWidget& inoutParent);
    void SetPlan(const QJsonObject& plan, const QJsonObject& payload, bool hasSinglePlan);
    void SetOperation(foundation::int32 order);
    void SetNavigation(const QSet<foundation::int32>& availableOrders, const QString& snapshot);
    [[nodiscard]] QWidget* GetOperationUses() const noexcept;

Q_SIGNALS:
    void RevealRequested(foundation::int32 order);
    void ResourceSelected();

private:
    struct Use final
    {
        QString Label;
        QString Relationship;
        foundation::int32 Order = 0;
        foundation::int32 Writer = -1;
    };
    struct Resource final
    {
        QString Label;
        QList<Use> Uses;
        foundation::int32 First = 0;
        foundation::int32 Last = 0;
        foundation::int32 SelectedUse = -1;
    };
    struct Link final
    {
        foundation::int32 ResourceIndex;
        foundation::int32 UseIndex;
    };

    bool eventFilter(QObject* watched, QEvent* event) override;
    void openOperationUse(foundation::int32 row);
    void requestReveal(foundation::int32 order);
    void refreshUses();
    void refreshUseDescriptions();
    void refreshSelection();
    void selectUse(foundation::int32 row);
    [[nodiscard]] Resource* getResourceOrNull();
    [[nodiscard]] const Use* getUseOrNull() const;
    QListWidget* mResources;
    QListWidget* mUses;
    QListWidget* mOperationUses;
    QLabel* mSummary;
    QLabel* mSelection;
    QPushButton* mFirstUse;
    QPushButton* mLastUse;
    QPushButton* mReveal;
    QPushButton* mWriter;
    QList<Resource> mRows;
    QHash<foundation::int32, QList<Link>> mUsesByOperation;
    QSet<foundation::int32> mAvailableOrders;
    QList<Link> mOperationLinks;
    QString mSnapshot;
    QString mUnavailable;
};
} // namespace ludus::editor
