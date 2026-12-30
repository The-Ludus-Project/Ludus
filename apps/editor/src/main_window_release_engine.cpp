// New projects select a Development engine only, so the first Package Release usually finds no Release engine. The
// tooling (scripts/python/ludus_tools/project_setup.py, select_release_sdk) uses this editor's engine when it is
// already prepared. When it is not, building it is long enough that this file asks first; the same Package job then
// prepares the engine and continues to the package.
#include "internal/controller.h"
#include "internal/main_window.h"

#include <QDockWidget>
#include <QMessageBox>
#include <QPushButton>

namespace ludus::editor
{
void MainWindow::onReleaseEngineOffered(const QString& profile, const QString& version)
{
    const uint64 epoch = Controller_->State().ProjectEpoch;
    QMessageBox* dialog = new QMessageBox(QMessageBox::Question,
                                          QStringLiteral("Prepare a Release Engine?"),
                                          QStringLiteral("Packaging needs a Release engine, and none is ready."),
                                          QMessageBox::Cancel,
                                          this);
    dialog->setObjectName(QStringLiteral("releaseEngineDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setInformativeText(
        QStringLiteral("Ludus can build one now and then package version %1. The first build can take half an hour or "
                       "more; later packages reuse it. Output shows the progress, and Stop cancels it. Your project's "
                       "Development engine and earlier packages stay as they are.")
            .arg(version));
    QPushButton* prepare = dialog->addButton(QStringLiteral("Prepare and Package"), QMessageBox::AcceptRole);
    prepare->setObjectName(QStringLiteral("releaseEnginePrepareButton"));
    dialog->setDefaultButton(QMessageBox::Cancel);
    connect(dialog, &QMessageBox::finished, this, [this, dialog, prepare, profile, version, epoch](int) {
        if (dialog->clickedButton() != prepare || Controller_->State().ProjectEpoch != epoch)
        {
            return;
        }
        if (Controller_->Caps().CanPackage == false)
        {
            // Something started or changed while the question was open; say so where the author is looking.
            QMessageBox* notice = new QMessageBox(
                QMessageBox::Information,
                QStringLiteral("Release Was Not Started"),
                QStringLiteral("Finish the current task and save Project Settings, then package again."),
                QMessageBox::Ok,
                this);
            notice->setAttribute(Qt::WA_DeleteOnClose);
            notice->open();
            return;
        }
        showToolWindow(OutputDock_);
        Controller_->PackageRelease(profile, version, QString(), true);
    });
    dialog->open();
}
} // namespace ludus::editor
