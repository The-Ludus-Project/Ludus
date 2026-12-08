// After a repair moves a project's local engine to this editor's, its CI still
// builds the Ludus revision in config/ludus-tools-revision.txt. A project that
// checks its engine against that pin fails to configure until the pin moves. The tooling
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
    const QString engine = offer.ToolsRef.left(SHORT_REVISION_LENGTH);
    const QString publication = QStringLiteral("Moving it checks whether Ludus published SDKs for %1; without them, "
                                               "CI builds the SDK from source.")
                                    .arg(engine);
    if (offer.IsAfterFailedVerification == true)
    {
        // The project's own configure compares the engine with the pin, so the repair cannot pass until it moves.
        dialog->setInformativeText(
            QStringLiteral("Repair selected this editor's engine (%1), but the project checks its engine against "
                           "the CI pin (%2) and failed to configure. Move the pin to %1, and repair runs again. "
                           "Cancel keeps the pin; the project then builds only with an engine built from %2. %3")
                .arg(engine, offer.Previous.left(SHORT_REVISION_LENGTH), publication));
    }
    else
    {
        dialog->setInformativeText(
            QStringLiteral("The project now builds locally with this editor's engine (%1). Its CI still builds the "
                           "revision it pins until you move the pin. %2")
                .arg(engine, publication));
    }
    QPushButton* move =
        dialog->addButton(offer.IsAfterFailedVerification == true ? QStringLiteral("Move CI pin and repair")
                                                                  : QStringLiteral("Move CI pin"),
                          QMessageBox::AcceptRole);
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
