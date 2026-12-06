// After "Use this editor's engine" moves a project's local engine, its CI still
// builds the Ludus revision in config/ludus-tools-revision.txt. The tooling
// (scripts/python/ludus_tools/ci_pin.py) reports the move it would make; this
// file asks the user to confirm it, naming the files it changes, and shows the
// tooling's result. The move itself is the shared `ludus project ci pin` operation.
#include "internal/controller.h"
#include "internal/main_window.h"

#include <QMessageBox>
#include <QPushButton>

namespace ludus::editor
{
namespace
{
// Characters of a commit shown in prose, as ludus_tools.ci_pin prints it.
constexpr qsizetype SHORT_REVISION_LENGTH = 8;
} // namespace

void MainWindow::OnCiPinOffered(const CiPinOffer& offer)
{
    const uint64 epoch = Controller_->State().ProjectEpoch;
    QMessageBox* dialog = new QMessageBox(QMessageBox::Question,
                                          QStringLiteral("Move CI to This Engine?"),
                                          offer.Message,
                                          QMessageBox::Cancel,
                                          this);
    dialog->setObjectName(QStringLiteral("ciPinDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setInformativeText(
        QStringLiteral("The project now builds locally with this editor's engine (%1). Its CI still builds the "
                       "revision it pins until you move the pin. Moving it checks whether Ludus published SDKs "
                       "for %1; without them, CI builds the SDK from source.")
            .arg(offer.ToolsRef.left(SHORT_REVISION_LENGTH)));
    QPushButton* move = dialog->addButton(QStringLiteral("Move CI pin"), QMessageBox::AcceptRole);
    move->setObjectName(QStringLiteral("ciPinMoveButton"));
    dialog->setDefaultButton(QMessageBox::Cancel);
    connect(dialog, &QMessageBox::finished, this, [this, dialog, move, offer, epoch](int) {
        if (dialog->clickedButton() == move && Controller_->State().ProjectEpoch == epoch)
        {
            Controller_->PinCi(offer);
        }
    });
    dialog->open();
}

void MainWindow::OnCiPinFinished(bool isSuccessful, const QString& text)
{
    QMessageBox* dialog =
        new QMessageBox(isSuccessful == true ? QMessageBox::Information : QMessageBox::Warning,
                        isSuccessful == true ? QStringLiteral("CI Pin Moved") : QStringLiteral("CI Pin Not Moved"),
                        text,
                        QMessageBox::Ok,
                        this);
    dialog->setObjectName(QStringLiteral("ciPinResultDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
} // namespace ludus::editor
