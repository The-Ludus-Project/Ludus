#include "internal/render_graph_pipeline.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>

namespace ludus::editor
{
void RenderGraphPipelineEditor::ShowEntryError(const QString& error)
{
    mEntryErrorOrNull->setText(error);
    mEntryErrorOrNull->setVisible(error.isEmpty() == false);
}

void RenderGraphPipelineEditor::SetEntryChoices(const ShaderEntryChoices& choices)
{
    const RenderGraphNodeStage stage = mShaderStages.value(mShaders->currentRow());
    const QSignalBlocker blocker(mEntryPointOrNull);
    mEntryPointOrNull->clear();
    mEntryPointOrNull->addItems(choices.Functions);
    mEntryPointOrNull->setCurrentIndex(mEntryPointOrNull->findText(stage.Function));
    mEntryPointOrNull->setEditText(stage.Function);
    mEntryPointOrNull->lineEdit()->setCursorPosition(0);
    mEntryPointOrNull->lineEdit()->setPlaceholderText(stage.Source.isEmpty() == true
                                                          ? QStringLiteral("Select a shader row")
                                                          : QStringLiteral("Choose an entry point"));
    mEntryPointOrNull->setToolTip(stage.Function);
    const bool canEdit = stage.Source.isEmpty() == false && stage.Variant.isEmpty() == true;
    mAddEntryOrNull->setEnabled(canEdit);
    mUnassignOrNull->setEnabled(canEdit);
    mDeleteEntryOrNull->setEnabled(canEdit);
    ShowEntryError(stage.Variant.isEmpty() == false
                       ? QStringLiteral("Controlled by %1. Change this selection in Options.").arg(stage.Variant)
                       : choices.Problem);
}

void RenderGraphPipelineEditor::requestEntryEdit(ShaderEntryAction action)
{
    const RenderGraphNodeStage stage = mShaderStages.value(mShaders->currentRow());
    QString function = stage.Function;
    if (action == ShaderEntryAction::Add)
    {
        bool isAccepted = false;
        function = QInputDialog::getText(this,
                                         QStringLiteral("Add Entry Point"),
                                         QStringLiteral("New %1 function in %2\nThis row will use the new function.")
                                             .arg(stage.Label, stage.Source),
                                         QLineEdit::Normal,
                                         {},
                                         &isAccepted)
                       .trimmed();
        if (isAccepted == false)
        {
            return;
        }
    }
    else if (action == ShaderEntryAction::Delete)
    {
        Q_EMIT EntryChoicesRequested(stage);
        if (mEntryPointOrNull->count() == 0)
        {
            if (mEntryErrorOrNull->text().isEmpty() == true)
            {
                ShowEntryError(
                    QStringLiteral("No unique %1 definition found in %2. Check signatures and overloaded names.")
                        .arg(stage.Label, stage.Source));
            }
            return;
        }
        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("Delete Entry Point"));
        QFormLayout layout(&dialog);
        QComboBox functions(&dialog);
        functions.setObjectName(QStringLiteral("renderGraphDeleteFunction"));
        for (foundation::int32 index = 0; index < mEntryPointOrNull->count(); ++index)
        {
            functions.addItem(mEntryPointOrNull->itemText(index));
        }
        functions.setCurrentText(stage.Function);
        layout.addRow(QStringLiteral("Function"), &functions);
        QLabel warning(&dialog);
        warning.setTextFormat(Qt::PlainText);
        warning.setWordWrap(true);
        layout.addRow(&warning);
        const auto describe = [&warning, stage](const QString& name) {
            warning.setText(QStringLiteral("Delete the definition of %1 from %2 and its registration, if any, from %3? "
                                           "%4Other references block deletion.")
                                .arg(name,
                                     stage.Source,
                                     stage.Manifest,
                                     name == stage.Function
                                         ? QStringLiteral("This also removes the selected shader row. ")
                                         : QString()));
        };
        connect(&functions, &QComboBox::currentTextChanged, &dialog, describe);
        describe(functions.currentText());
        QDialogButtonBox buttons(QDialogButtonBox::Cancel, &dialog);
        QPushButton* remove = buttons.addButton(QStringLiteral("Delete Function"), QDialogButtonBox::DestructiveRole);
        remove->setObjectName(QStringLiteral("renderGraphConfirmDeleteEntry"));
        buttons.button(QDialogButtonBox::Cancel)->setDefault(true);
        connect(remove, &QPushButton::clicked, &dialog, &QDialog::accept);
        connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout.addRow(&buttons);
        if (dialog.exec() != QDialog::Accepted)
        {
            return;
        }
        function = functions.currentText();
    }
    Q_EMIT EntryEditRequested({stage, action, function});
}
} // namespace ludus::editor
