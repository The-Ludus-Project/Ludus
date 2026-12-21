#include "internal/code_document_tab.h"
#include "internal/code_editor_area.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_language.h"
#include "internal/renderer_workspace.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
QMap<QString, QString> RendererWorkspace::getProgramSources() const
{
    QMap<QString, QString> sources;
    const QJsonArray programs = QJsonDocument::fromJson(mDocument.GetDraft(manifestFile()))
                                    .object()
                                    .value(QStringLiteral("programs"))
                                    .toArray();
    for (const QJsonValueConstRef value : programs)
    {
        const QJsonObject program = value.toObject();
        sources.insert(program.value(QStringLiteral("id")).toString(),
                       program.value(QStringLiteral("source")).toString());
    }
    return sources;
}

QStringList RendererWorkspace::getShaderFolders() const
{
    QStringList folders;
    for (const QString& file : mDocument.GetFiles())
    {
        const qsizetype separator = file.lastIndexOf(QLatin1Char('/'));
        if (IsRenderGraphShaderSource(file) == true && separator > 0 && folders.contains(file.left(separator)) == false)
        {
            folders.append(file.left(separator));
        }
    }
    folders.sort();
    return folders;
}

bool RendererWorkspace::RequestMoveShaderSource(const QString& file)
{
    return openMoveShaderSource(*this, file);
}

bool RendererWorkspace::openMoveShaderSource(QWidget& inoutParent, const QString& file)
{
    if (mDocument.IsLoaded() == false || mDocument.GetFiles().contains(file) == false ||
        IsRenderGraphShaderSource(file) == false)
    {
        return false;
    }
    QDialog dialog(&inoutParent);
    dialog.setObjectName(QStringLiteral("renderGraphMoveShaderDialog"));
    dialog.setWindowTitle(QStringLiteral("Rename or Move Shader File"));
    QFormLayout fields(&dialog);
    QLabel* current = new QLabel(file, &dialog);
    current->setTextFormat(Qt::PlainText);
    current->setTextInteractionFlags(Qt::TextSelectableByMouse);
    fields.addRow(QStringLiteral("Current file"), current);
    QLineEdit* path = new QLineEdit(file, &dialog);
    path->setObjectName(QStringLiteral("renderGraphMoveShaderPath"));
    path->setAccessibleName(QStringLiteral("New package-relative path"));
    // Select the name without its suffix, the part most renames change.
    const qsizetype nameStart = file.lastIndexOf(QLatin1Char('/')) + 1;
    const qsizetype suffixStart = file.indexOf(QLatin1Char('.'), nameStart);
    path->setSelection(static_cast<int>(nameStart),
                       static_cast<int>((suffixStart > nameStart ? suffixStart : file.size()) - nameStart));
    fields.addRow(QStringLiteral("New path"), path);
    QLabel* hint = new QLabel(QStringLiteral("Use '/' for folders, such as shaders/%1. Programs, Buffer structs and "
                                             "includes that use this file follow it. Save writes the new file and "
                                             "removes the old one; Undo restores both.")
                                  .arg(QFileInfo(file).fileName()),
                              &dialog);
    hint->setObjectName(QStringLiteral("renderGraphMoveShaderHint"));
    hint->setWordWrap(true);
    fields.addRow(hint);
    QLabel* problem = new QLabel(&dialog);
    problem->setObjectName(QStringLiteral("renderGraphMoveShaderError"));
    problem->setTextFormat(Qt::PlainText);
    problem->setWordWrap(true);
    fields.addRow(problem);
    connect(path, &QLineEdit::textEdited, problem, &QLabel::clear);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    QPushButton* move = buttons->addButton(QStringLiteral("Move"), QDialogButtonBox::AcceptRole);
    move->setObjectName(QStringLiteral("renderGraphApplyShaderMove"));
    move->setDefault(true);
    fields.addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(move, &QPushButton::clicked, &dialog, [this, path, problem, file, &dialog]() {
        QString destination = path->text().trimmed();
        while (destination.startsWith(QStringLiteral("./")) == true)
        {
            destination.remove(0, 2);
        }
        if (destination == file)
        {
            dialog.reject();
            return;
        }
        // The Source view and any Code tab showing the file follow it to its new path.
        const bool isShown = GetSourceFile() == file;
        bool wasOpen = false;
        if (mShaderCodeArea.isNull() == false)
        {
            for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
            {
                wasOpen = wasOpen == true || tab->GetPath() == file;
            }
        }
        QString error;
        const RenderGraphDocumentStatus status = mDocument.MoveShaderSource(file, destination, error);
        if (status != RenderGraphDocumentStatus::Ok)
        {
            problem->setText(error);
            path->setFocus();
            return;
        }
        dialog.accept();
        documentEdited(status);
        if (isShown == true && mShaderCodeArea.isNull() == true)
        {
            mSourceFile->setCurrentText(destination);
            renderSource();
        }
        if (wasOpen == true)
        {
            static_cast<void>(openShaderCodeTab(destination, false));
        }
        mStatus->setText(QStringLiteral("Moved %1 to %2. Save publishes the change.").arg(file, destination));
    });
    path->setFocus();
    return dialog.exec() == QDialog::Accepted;
}
} // namespace ludus::editor
