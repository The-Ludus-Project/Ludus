#include "internal/world_project_tags.h"

#include "internal/project_files.h"
#include "internal/render_panel.h"
#include "internal/world_demo_support.h"
#include "internal/world_document.h"
#include "internal/world_grid_save.h"
#include "internal/world_material_document.h"
#include "internal/world_property_editor.h"
#include "internal/world_tag_changes.h"
#include "internal/world_voxel_panel.h"
#include "internal/world_workspace.h"

#include <ludus/content/content.h>

#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
constexpr char TAG_FILE[] = "authoring/world.tags.json";
/// A snapshot holds one World and a short header.
constexpr foundation::int64 MAX_RECOVERY_BYTES = 2 * WorldDocument::MAX_BYTES;

/// Read a project file whose failure the caller explains in its own words.
[[nodiscard]] bool
ReadSavedFile(const QString& root, const QString& path, QByteArray& outBytes, foundation::int64 maximumBytes)
{
    QString ignored;
    return ProjectFiles::Read(root, path, maximumBytes, outBytes, ignored);
}

[[nodiscard]] QString DescribeWorlds(const WorldTagChange& change)
{
    const foundation::int32 entities = change.CountEntities();
    const foundation::int32 worlds = change.CountWorlds();
    return QStringLiteral("%1 %2 in %3 saved %4")
        .arg(entities)
        .arg(entities == 1 ? QStringLiteral("entity") : QStringLiteral("entities"))
        .arg(worlds)
        .arg(worlds == 1 ? QStringLiteral("World") : QStringLiteral("Worlds"));
}
} // namespace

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

QByteArray MakeWorldRecoveryHeader(const QByteArray& schema, const QByteArray& savedWorld)
{
    return QByteArrayLiteral("LUDUS-WORLD-RECOVERY-1\n") +
           QCryptographicHash::hash(schema + '\n' + savedWorld, QCryptographicHash::Sha256).toHex() + '\n';
}

bool WorldWorkspace::addProjectTags(const QStringList& ids, QString& outError)
{
    if (Root_.isEmpty() == true || Pending_ == true || isSceneWorkerActive() == true ||
        (mPropertyEditorOrNull != nullptr && mPropertyEditorOrNull->HasDraft() == true))
    {
        outError =
            QStringLiteral("Open a project, finish any scene operation and apply or reset pending fields first.");
        return false;
    }
    QString ignored;
    QByteArray previous;
    QByteArray schema;
    WorldDocument definition;
    if (SettleInterruptedWorldTags(Root_, *mSaveWriter, ignored, outError) == false ||
        ReadProjectTags(Root_, previous, outError) == false ||
        loadProjectSchema(definition, schema, outError, HasWorldDemoSchema(Document_)) == false)
    {
        return false;
    }
    const bool hasCurrentSchema = schema == SchemaDisk_ && definition.Schema() == Document_.Schema();
    for (const QString& id : ids)
    {
        if (definition.AddProjectTag(id, outError) == false)
        {
            return false;
        }
    }
    QStringList tags = definition.GetProjectTags();
    WorldDocument updated = Document_;
    if (Document_.Loaded() == true)
    {
        // Adding back a tag that was removed from the file while this World was open returns to the open schema.
        QStringList restored = tags;
        QStringList open = Document_.GetProjectTags();
        restored.sort();
        open.sort();
        const bool isReturning = schema == SchemaDisk_ && restored == open;
        if (hasCurrentSchema == false && isReturning == false)
        {
            outError =
                QStringLiteral("The project schema changed. Reconcile it and reopen the World before adding tags.");
            return false;
        }
        if (isReturning == true)
        {
            tags = Document_.GetProjectTags();
        }
        else
        {
            for (const QString& id : ids)
            {
                if (updated.AddProjectTag(id, outError) == false)
                {
                    return false;
                }
            }
        }
    }
    const QDir root(Root_);
    const QString folder = QStringLiteral("authoring");
    if (QFileInfo(root.filePath(folder)).isSymLink() == true || root.mkpath(folder) == false)
    {
        outError = QStringLiteral("Create a writable authoring directory inside the project without links.");
        return false;
    }
    const QByteArray bytes = EncodeProjectTags(tags);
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
        // The same effective schema and IDs passed validation before publication.
        Document_ = foundation::Move(updated);
        RenderInspector();
    }
    return true;
}

bool WorldWorkspace::CreateProjectTag(const QString& id, QString& outError)
{
    if (addProjectTags({id}, outError) == false)
    {
        return false;
    }
    Changed(QStringLiteral("Created %1. Select an entity and choose Add Component to attach it.").arg(id));
    return true;
}

void WorldWorkspace::SetUnsavedTextSource(const QObject& context, ListUnsavedText listPaths)
{
    mUnsavedTextContextOrNull = &context;
    mListUnsavedTextOrNull = listPaths;
}

WorldWorkspace::WorldOpenFailure WorldWorkspace::describeLoadFailure(const WorldDocument& definition,
                                                                     const QByteArray& bytes,
                                                                     const QString& reason) const
{
    WorldOpenFailure failure{ .Reason = reason };
    const QStringList missing = FindMissingProjectTags(QJsonDocument::fromJson(bytes).object(), definition);
    if (missing.isEmpty() == true)
    {
        return failure;
    }
    const QString names = QStringLiteral("“%1”").arg(missing.join(QStringLiteral("”, “")));
    const qsizetype componentCount = definition.Schema().value(QStringLiteral("components")).toArray().size();
    if (componentCount + missing.size() > WorldDocument::MAX_SCHEMA_COMPONENTS)
    {
        failure.NextStep = QStringLiteral("If %1 was a project tag, delete an unused tag under Project → Components → "
                                          "Project Tags to make room, then retry.")
                               .arg(names);
        return failure;
    }
    WorldDocument restored = definition;
    QString error;
    for (const QString& tag : missing)
    {
        if (restored.AddProjectTag(tag, error) == false)
        {
            return failure;
        }
    }
    if (restored.Load(bytes, error) == false)
    {
        return failure;
    }
    failure.Reason = QStringLiteral("It uses %1, which %2 missing from authoring/world.tags.json. The World was "
                                    "preserved.")
                         .arg(names, missing.size() == 1 ? QStringLiteral("is") : QStringLiteral("are"));
    failure.NextStep = missing.size() == 1
                           ? QStringLiteral("Choose Restore tag to define it again and open the World.")
                           : QStringLiteral("Choose Restore tags to define them again and open the World.");
    failure.MissingTags = missing;
    return failure;
}

void WorldWorkspace::restoreMissingTags()
{
    const QString path = mFailedOpenPath;
    const QStringList missing = mMissingTags;
    QString error;
    if (path.isEmpty() == true || missing.isEmpty() == true)
    {
        return;
    }
    if (addProjectTags(missing, error) == false)
    {
        static_cast<void>(reportOpenFailure(path,
                                            {
                                                .Reason = error,
                                                .NextStep = QStringLiteral("Then choose Restore tag again."),
                                                .MissingTags = missing,
                                            }));
        return;
    }
    Changed({});
    static_cast<void>(Open(path));
}

bool WorldWorkspace::checkProjectTagsEditable(QString& outError)
{
    if (Root_.isEmpty() == true)
    {
        outError = QStringLiteral("Open a project first.");
        return false;
    }
    if (isSceneWorkerActive() == true)
    {
        outError = QStringLiteral("Wait for the scene operation to finish or cancel it, then retry.");
        return false;
    }
    if (Document_.Loaded() == true &&
        (Dirty() == true || (mPropertyEditorOrNull != nullptr && mPropertyEditorOrNull->HasDraft() == true)))
    {
        outError = QStringLiteral("%1 has unsaved edits. Save World or discard them, then retry.")
                       .arg(QDir(Root_).relativeFilePath(Path_));
        return false;
    }
    // A hidden window is closing with its edits discarded, as in requestCloseDecision().
    if (mMaterialDocumentOrNull != nullptr && mMaterialDocumentOrNull->isVisible() == true &&
        mMaterialDocumentOrNull->HasUnappliedEdits() == true)
    {
        outError = QStringLiteral("The Material window has unapplied edits. Apply or reset them, then retry.");
        return false;
    }
    QString note;
    if (SettleInterruptedWorldTags(Root_, *mSaveWriter, note, outError) == false)
    {
        return false;
    }
    Changed(note);
    QByteArray current;
    if (Document_.Loaded() == true &&
        (ReadSavedFile(Root_, Path_, current, WorldDocument::MAX_BYTES) == false || current != Disk_))
    {
        outError = QStringLiteral("%1 was changed outside the Editor. Reopen it to use that version, then retry.")
                       .arg(QDir(Root_).relativeFilePath(Path_));
        return false;
    }
    return true;
}

bool WorldWorkspace::loadSavedWorld(const QByteArray& bytes, QByteArray& outSchema, QString& outError) const
{
    const bool isDemo =
        QJsonDocument::fromJson(bytes).object().value(QStringLiteral("schema")) == QJsonValue(GetWorldDemoSchemaId());
    WorldDocument world;
    return loadProjectSchema(world, outSchema, outError, isDemo) == true && world.Load(bytes, outError) == true;
}

bool WorldWorkspace::checkTaggedWorlds(const QStringList& worlds, const QString& tag, QString& outError) const
{
    const QDir root(Root_);
    QStringList unsavedText;
    if (mUnsavedTextContextOrNull != nullptr && mListUnsavedTextOrNull != nullptr)
    {
        for (const QString& path : mListUnsavedTextOrNull(*mUnsavedTextContextOrNull))
        {
            unsavedText.append(QFileInfo(path).canonicalFilePath());
        }
    }
    for (const QString& world : QStringList{QString(PROJECT_TAG_FILE)} + worlds)
    {
        if (unsavedText.contains(root.filePath(world)) == true)
        {
            outError = QStringLiteral("%1 has unsaved text edits in a code tab. Save or close that tab, then retry.")
                           .arg(world);
            return false;
        }
    }
    for (const QString& world : worlds)
    {
        const QString path = root.filePath(world);
        if (QFileInfo::exists(GetWorldSaveRecordPath(path)) == true)
        {
            outError = QStringLiteral("An earlier save of %1 did not finish. Open that World to finish or restore the "
                                      "save, then retry.")
                           .arg(world);
            return false;
        }
        const QString recovery = path + QStringLiteral(".ludus-recovery");
        if (QFileInfo::exists(recovery) == false)
        {
            continue;
        }
        QByteArray bytes;
        QByteArray schema;
        QByteArray snapshot;
        const bool isRead = ReadSavedFile(Root_, path, bytes, WorldDocument::MAX_BYTES) == true &&
                            ReadSavedFile(Root_, recovery, snapshot, MAX_RECOVERY_BYTES) == true;
        const QByteArray name = '"' + tag.toUtf8() + '"';
        if (isRead == true && tag.isEmpty() == false && bytes.contains(name) == false &&
            snapshot.contains(name) == false)
        {
            continue;
        }
        // A snapshot taken from another revision can no longer be restored, so a tag change loses nothing in it.
        QString ignored;
        if (isRead == false || loadSavedWorld(bytes, schema, ignored) == false ||
            snapshot.startsWith(MakeWorldRecoveryHeader(schema, bytes)) == true)
        {
            outError = QStringLiteral("%1 has unsaved edits from an earlier session. Open it, choose Restore Recovery "
                                      "and save it, or delete %2, then retry.")
                           .arg(world, root.relativeFilePath(recovery));
            return false;
        }
    }
    return true;
}

bool WorldWorkspace::PlanProjectTagChange(const QString& id,
                                          const QString& replacement,
                                          WorldTagChange& outChange,
                                          QString& outError)
{
    WorldDocument definition;
    QByteArray schema;
    QByteArray definitions;
    if (checkProjectTagsEditable(outError) == false ||
        loadProjectSchema(definition, schema, outError, HasWorldDemoSchema(Document_)) == false ||
        ReadProjectTags(Root_, definitions, outError) == false)
    {
        return false;
    }
    if (definition.GetProjectTags().contains(id) == false)
    {
        outError =
            QStringLiteral("“%1” is not a project tag any more. Reopen Project Tags to see the current list.").arg(id);
        return false;
    }
    if (replacement == id)
    {
        outError = QStringLiteral("Enter an ID that differs from “%1”.").arg(id);
        return false;
    }
    // Rebuild the list on the schema without tags, so the freed ID and component place are available to the new one.
    WorldDocument renamed;
    QStringList tags;
    if (renamed.LoadSchema(schema, outError) == false)
    {
        return false;
    }
    for (const QString& tag : definition.GetProjectTags())
    {
        if (tag != id)
        {
            tags.append(tag);
        }
    }
    for (const QString& tag : replacement.isEmpty() == true ? tags : tags + QStringList{replacement})
    {
        if (renamed.AddProjectTag(tag, outError) == false)
        {
            return false;
        }
    }
    if (replacement.isEmpty() == false)
    {
        tags.insert(definition.GetProjectTags().indexOf(id), replacement);
    }
    const WorldTagScan scan = ScanWorldTags(Root_, {id});
    if (scan.Problem.isEmpty() == false)
    {
        outError = scan.Problem;
        return false;
    }
    if (checkTaggedWorlds(scan.ReadWorlds, id, outError) == false)
    {
        return false;
    }
    WorldTagChange change{ .Tag = id, .Replacement = replacement, .Files = {} };
    const QByteArray newDefinitions = EncodeProjectTags(tags);
    change.Files.append(
    {
        .Path = QString(PROJECT_TAG_FILE),
        .Before = definitions,
        .After = newDefinitions,
        .AfterDigest = ComputeSaveDigest(newDefinitions),
    });
    for (const WorldTagMembership& membership : scan.Worlds)
    {
        QByteArray bytes;
        QByteArray worldSchema;
        QString reason;
        if (ReadSavedFile(Root_, QDir(Root_).filePath(membership.World), bytes, WorldDocument::MAX_BYTES) == false ||
            loadSavedWorld(bytes, worldSchema, reason) == false)
        {
            outError =
                QStringLiteral("%1 uses “%2” and could not be read. %3 Open it to repair it, or restore a working "
                               "copy, then retry.")
                    .arg(membership.World, id, reason)
                    .simplified();
            return false;
        }
        const QByteArray changed = ReplaceWorldTag(bytes, id, replacement);
        if (changed.size() > WorldDocument::MAX_BYTES)
        {
            outError = QStringLiteral("%1 would grow past the %2 byte limit. Choose a shorter ID.")
                           .arg(membership.World)
                           .arg(WorldDocument::MAX_BYTES);
            return false;
        }
        change.Files.append(
        {
            .Path = membership.World,
            .Before = bytes,
            .After = changed,
            .AfterDigest = ComputeSaveDigest(changed),
            .EntityCount = membership.EntityCounts.value(id),
        });
    }
    outChange = foundation::Move(change);
    return true;
}

bool WorldWorkspace::ApplyProjectTagChange(const WorldTagChange& change, QString& outError)
{
    if (checkProjectTagsEditable(outError) == false)
    {
        return false;
    }
    const WorldTagChangeResult result = ApplyWorldTagChange(Root_, change, *mSaveWriter);
    if (result.Status != WorldTagChangeStatus::Applied)
    {
        outError = result.Problem;
        return false;
    }
    const QString action = change.Replacement.isEmpty() == true
                               ? QStringLiteral("Deleted “%1”").arg(change.Tag)
                               : QStringLiteral("Renamed “%1” to “%2”").arg(change.Tag, change.Replacement);
    reloadTaggedWorld(
        QStringLiteral("%1%2. Restore Previous Tags under Project → Components → Project Tags reverses it.")
            .arg(action,
                 change.CountEntities() == 0 ? QString() : QStringLiteral(" on %1").arg(DescribeWorlds(change))));
    return true;
}

bool WorldWorkspace::RestorePreviousProjectTags(QString& outError)
{
    WorldTagChange change;
    if (checkProjectTagsEditable(outError) == false)
    {
        return false;
    }
    if (ReadPreviousWorldTags(Root_, change) == true)
    {
        QStringList worlds;
        for (const WorldTagFile& file : change.Files)
        {
            if (file.EntityCount > 0)
            {
                worlds.append(file.Path);
            }
        }
        if (checkTaggedWorlds(worlds, {}, outError) == false)
        {
            return false;
        }
    }
    const WorldTagChangeResult result = RestorePreviousWorldTags(Root_, *mSaveWriter);
    if (result.Status != WorldTagChangeStatus::Applied)
    {
        outError = result.Problem;
        return false;
    }
    reloadTaggedWorld(
        QStringLiteral("Restored “%1”%2.")
            .arg(change.Tag,
                 change.CountEntities() == 0 ? QString() : QStringLiteral(" on %1").arg(DescribeWorlds(change))));
    return true;
}

void WorldWorkspace::reloadTaggedWorld(const QString& message)
{
    if (Document_.Loaded() == false)
    {
        Changed(message);
        return;
    }
    WorldDocument candidate;
    QByteArray schema;
    QByteArray bytes;
    QString error;
    if (loadProjectSchema(candidate, schema, error, HasWorldDemoSchema(Document_)) == false ||
        ReadSavedFile(Root_, Path_, bytes, WorldDocument::MAX_BYTES) == false || candidate.Load(bytes, error) == false)
    {
        Changed(QStringLiteral("%1 The open World could not be reloaded. Reopen it before editing. %2")
                    .arg(message, error)
                    .trimmed());
        return;
    }
    // Earlier undo states name tags that the files no longer define, so the history starts again from the new file.
    // The selection and camera follow stable entity keys and stay. The clean voxel editor belongs to the replaced
    // document and closes, as it does when a World opens; a terrain draft offers Refresh Draft.
    mVoxelPanelOrNull->Reset();
    candidate.SetDirectory(QFileInfo(Path_).absolutePath());
    ++DocumentGeneration_;
    Document_ = foundation::Move(candidate);
    SchemaDisk_ = foundation::Move(schema);
    Disk_ = foundation::Move(bytes);
    Render();
    checkTerrainBase();
    RefreshScene();
    Render_->WorldChanged();
    Changed(message);
}

void WorldWorkspace::ShowNewProjectTag(QWidget* parentOrNull)
{
    QDialog* dialog = new QDialog(parentOrNull != nullptr ? parentOrNull : window());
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
