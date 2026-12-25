#pragma once

#include "internal/world_cells.h"

#include <QAtomicInt>
#include <QDialog>
#include <QFutureWatcher>
#include <QSharedPointer>
#include <QString>
#include <QStringList>

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QDialogButtonBox;
class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class WorldDocument;

/// Cook World Cells dialog: cooks and publishes one World's cells on a worker, then shows the result or the repair.
///
/// Entities that must load together but lie too far apart are listed with one confirmed repair, which keeps them
/// always loaded. Native editors only: the browser has no worker for it.
class WorldCellsDialog final : public QDialog
{
    Q_OBJECT
public:
    /// One cook, with its own frozen World.
    struct Request final
    {
        QString Root;
        QString RelativeWorld;
        QSharedPointer<const WorldDocument> World;
        /// Whether World holds edits that its file does not.
        bool HasUnsavedEdits = false;
    };

    explicit WorldCellsDialog(QWidget* parentOrNull);
    /// Cancels a running cook and waits until its worker has released the World.
    ~WorldCellsDialog() override;

    /// Start a cook. Ignored while one runs.
    void Cook(const Request& request);
    [[nodiscard]] bool IsCooking() const;
    /// Show a refusal, such as a repair the World rejected.
    void ShowProblem(const QString& text);

Q_SIGNALS:
    /// The user confirmed that these entities stay loaded. The owner edits the World and cooks again.
    void AlwaysLoadedRequested(const QStringList& entityKeys);

private:
    struct Outcome final
    {
        WorldCellsResult Result;
        WorldCellsChange Change;
        bool IsPublished = false;
    };

    void showOutcome(const Outcome& outcome);
    void showState(const QString& text, bool isCooking);

    Request mRequest;
    QStringList mPinKeys;
    QSharedPointer<QAtomicInt> mCancellation;
    /// Set until the outcome is shown: the worker finishes before its result reaches this thread.
    bool mIsCooking = false;
    QFutureWatcher<Outcome> mWatcher;
    QLabel* mStatusOrNull = nullptr;
    QProgressBar* mProgressOrNull = nullptr;
    QLabel* mPinsLabelOrNull = nullptr;
    QListWidget* mPinsOrNull = nullptr;
    QPushButton* mKeepLoadedOrNull = nullptr;
    QDialogButtonBox* mButtonsOrNull = nullptr;
};
} // namespace ludus::editor
