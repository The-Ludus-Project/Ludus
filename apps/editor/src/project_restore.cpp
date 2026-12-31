#include "internal/project_restore.h"

#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace ludus::editor
{
ProjectRestoreDialog::ProjectRestoreDialog(const QString& root, QWidget* parent) : QDialog(parent)
{
    constexpr int DIALOG_WIDTH = 560;
    constexpr int DIALOG_HEIGHT = 400;
    resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    setWindowTitle(QStringLiteral("Restore Removed Files"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    QLabel* label = new QLabel(QStringLiteral("&Removed at (local time)"), this);
    QComboBox* history = new QComboBox(this);
    history->setObjectName(QStringLiteral("projectRemovalHistory"));
    label->setBuddy(history);
    layout->addWidget(label);
    layout->addWidget(history);

    QListWidget* files = new QListWidget(this);
    files->setObjectName(QStringLiteral("projectRemovalFiles"));
    files->setAccessibleName(QStringLiteral("Files to restore"));
    files->setSelectionMode(QAbstractItemView::NoSelection);
    files->setTextElideMode(Qt::ElideNone);
    layout->addWidget(files);
    QLabel* message = new QLabel(this);
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    layout->addWidget(message);

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    QPushButton* restore = buttons->addButton(QStringLiteral("Restore"), QDialogButtonBox::AcceptRole);
    restore->setObjectName(QStringLiteral("restoreProjectFiles"));
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    QString error;
    const QFileInfoList removals = ProjectFiles::GetRemovals(root, error);
    if (removals.isEmpty() == true)
    {
        message->setText(error.isEmpty() == true ? QStringLiteral("This project has no removed files.") : error);
        history->setEnabled(false);
        restore->setEnabled(false);
        return;
    }
    for (const QFileInfo& entry : removals)
    {
        history->addItem(entry.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")), entry.fileName());
    }
    const auto showRemoval = [this, root, history, files, message, restore]() {
        mRemoval = ProjectFiles::InspectRemoval(root, history->currentData().toString());
        files->clear();
        files->addItems(mRemoval.Files);
        restore->setEnabled(mRemoval.Error.isEmpty());
        if (mRemoval.Error.isEmpty() == false)
        {
            message->setText(mRemoval.Error);
            return;
        }
        message->setText(
            mRemoval.WholeFolder.isEmpty() == true
                ? QStringLiteral("Restore all listed files to their original paths. Existing files are never replaced.")
                : QStringLiteral("Restore the entire folder %1. Its original path must be free.")
                      .arg(mRemoval.WholeFolder));
    };
    connect(history, &QComboBox::currentIndexChanged, this, showRemoval);
    showRemoval();
}

const ProjectRemoval& ProjectRestoreDialog::GetRemoval() const
{
    return mRemoval;
}
} // namespace ludus::editor
