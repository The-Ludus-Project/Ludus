#include "internal/world_project_tags.h"

#include "internal/project_files.h"
#include "internal/world_demo_support.h"
#include "internal/world_document.h"
#include "internal/world_property_editor.h"
#include "internal/world_workspace.h"

#include <ludus/content/content.h>

#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
constexpr char TAG_FILE[] = "authoring/world.tags.json";
}

bool ReadProjectTags(const QString& root, QByteArray& outBytes, QString& outError)
{
    outBytes.clear();
    const QString path = QDir(root).filePath(QString::fromLatin1(TAG_FILE));
    const QFileInfo file(path);
    if (root.isEmpty() == true || (file.exists() == false && file.isSymLink() == false))
    {
        return true;
    }
    if (ProjectFiles::Read(root, path, WorldDocument::MAX_SCHEMA_BYTES, outBytes, outError) == false ||
        outBytes.isEmpty() == true)
    {
        outError = QStringLiteral("Restore a readable, nonempty authoring/world.tags.json inside the project.");
        return false;
    }
    return true;
}

bool WorldWorkspace::CreateProjectTag(const QString& id, QString& outError)
{
    if (Root_.isEmpty() == true || Pending_ == true || isSceneWorkerActive() == true ||
        (mPropertyEditorOrNull != nullptr && mPropertyEditorOrNull->HasDraft() == true))
    {
        outError =
            QStringLiteral("Open a project, finish any scene operation and apply or reset pending fields first.");
        return false;
    }
    QByteArray previous;
    QByteArray schema;
    WorldDocument definition;
    if (ReadProjectTags(Root_, previous, outError) == false ||
        loadProjectSchema(definition, schema, outError, HasWorldDemoSchema(Document_)) == false)
    {
        return false;
    }
    if (Document_.Loaded() == true && (schema != SchemaDisk_ || definition.Schema() != Document_.Schema()))
    {
        outError = QStringLiteral("The project schema changed. Reconcile it and reopen the World before adding tags.");
        return false;
    }
    if (definition.AddProjectTag(id, outError) == false)
    {
        return false;
    }
    const QDir root(Root_);
    const QString folder = QStringLiteral("authoring");
    if (QFileInfo(root.filePath(folder)).isSymLink() == true || root.mkpath(folder) == false)
    {
        outError = QStringLiteral("Create a writable authoring directory inside the project without links.");
        return false;
    }
    const QByteArray bytes =
        QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                  {QStringLiteral("tags"), QJsonArray::fromStringList(definition.GetProjectTags())}})
            .toJson();
    const content::Digest expected = content::Hash({reinterpret_cast<const foundation::uint8*>(previous.constData()),
                                                    static_cast<foundation::usize>(previous.size())});
    const QByteArray directory = Root_.toUtf8();
    if (content::SaveFile({directory.constData(), static_cast<foundation::usize>(directory.size())},
                          TAG_FILE,
                          {reinterpret_cast<const foundation::uint8*>(bytes.constData()),
                           static_cast<foundation::usize>(bytes.size())},
                          previous.isEmpty() == true ? nullptr : &expected) != content::Status::Ok)
    {
        outError = QStringLiteral(
            "Could not save authoring/world.tags.json. Check permissions and external changes, then retry.");
        return false;
    }
    if (Document_.Loaded() == true)
    {
        // The same effective schema and ID passed validation before publication.
        if (Document_.AddProjectTag(id, outError) == false)
        {
            return false;
        }
        RenderInspector();
    }
    Changed(QStringLiteral("Created %1. Select an entity and choose Add Component to attach it.").arg(id));
    return true;
}

void WorldWorkspace::ShowNewProjectTag()
{
    QDialog* dialog = new QDialog(window());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::WindowModal);
    dialog->setWindowTitle(QStringLiteral("New Tag Component"));
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    layout->addWidget(new QLabel(QStringLiteral("Project tag ID"), dialog));
    QLineEdit* name = new QLineEdit(dialog);
    name->setPlaceholderText(QStringLiteral("Group.Tag"));
    layout->addWidget(name);
    QLabel* message =
        new QLabel(QStringLiteral("A tag has no fields. Its ID is saved in authoring/world.tags.json."), dialog);
    message->setWordWrap(true);
    message->setTextFormat(Qt::PlainText);
    layout->addWidget(message);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    QPushButton* create = buttons->addButton(QStringLiteral("Create Tag"), QDialogButtonBox::AcceptRole);
    create->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, name, message]() {
        QString error;
        if (CreateProjectTag(name->text().trimmed(), error) == false)
        {
            message->setText(error);
            name->setFocus();
            return;
        }
        dialog->accept();
    });
    dialog->open();
}
} // namespace ludus::editor
