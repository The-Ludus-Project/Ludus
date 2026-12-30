#pragma once

#include <QJsonObject>
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

namespace ludus::editor
{
class RendererWorkspace;

/// Session controls and the last successfully checked assignment.
class GraphExecutionPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit GraphExecutionPanel(RendererWorkspace& inoutWorkspace, QWidget& inoutParent);
    void SetRunning(bool isRunning);

Q_SIGNALS:
    void ValidateRequested();

private:
    void updateRequest();
    void display(const QJsonObject& report);
    void replay();

    RendererWorkspace& mWorkspace;
    QComboBox* mPlacement;
    QComboBox* mSchedule;
    QLineEdit* mAllowed;
    QLineEdit* mPins;
    QLabel* mStatus;
    QTreeWidget* mPlan;
    QPushButton* mCopy;
    QJsonObject mReport;
};
} // namespace ludus::editor
