#include "internal/level_workspace.h"
#include "internal/item_selection.h"

#include "internal/editor_identity.h"
#include "internal/import_report.h"
#include "internal/preview_viewport.h"
#include "internal/scene_placement.h"
#include "internal/world_aperture.h"
#include "internal/world_probe_volume.h"
#include <QGuiApplication>
#include <ludus/foundation/base/core.h>

#include <QCryptographicHash>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <ludus/content/scene_cook/limits.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_source/scene_source.h>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/platform/entropy.h>

#include <span>
#include <string_view>

namespace ludus::editor
{
namespace
{
#if !defined(Q_OS_WASM)
// Editor CPU budget for decoding scene import textures, excluding the operation thread,
// which helps in Wait. The user waits on an import, but Qt, RHI submission and a preview
// bake (STATIC_LIGHTING_WORKER_COUNT workers) keep running beside it.
constexpr foundation::uint32 SCENE_IMPORT_WORKER_COUNT = 4;
#endif
} // namespace

LevelWorkspace::LevelWorkspace(const ToolingPaths& tooling, QWidget* parent) : QWidget(parent), Tooling_(tooling)
{
    setObjectName(QStringLiteral("levelWorkspace"));
#if !defined(Q_OS_WASM)
    // Without workers (startup failure) imports decode their textures serially.
    mHasImportJobs =
        mImportJobs.Initialize({ .WorkerCount = SCENE_IMPORT_WORKER_COUNT }) == foundation::threading::JobStatus::Ok;
#endif
    auto* layout = new QVBoxLayout(this);
    auto* actions = new QHBoxLayout;
    mNewButton = new QPushButton(QStringLiteral("New 3D scene"), this);
    mOpenButton = new QPushButton(QStringLiteral("Open 3D scene"), this);
    mImportButton = new QPushButton(QStringLiteral("Import reference scene"), this);
    mSaveButton = new QPushButton(QStringLiteral("Save scene"), this);
    mCancelButton = new QPushButton(QStringLiteral("Cancel import"), this);
    for (QPushButton* button : {mNewButton, mOpenButton, mImportButton, mSaveButton, mCancelButton})
    {
        actions->addWidget(button);
    }
    layout->addLayout(actions);
    mFile = new QLabel(this);
    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("levelStatus"));
    mStatus->setWordWrap(true);
    layout->addWidget(mFile);
    auto* body = new QHBoxLayout;
    Objects_ = new QListWidget(this);
    ConfigureItemSelection(*Objects_);
    Objects_->setObjectName(QStringLiteral("levelObjects"));
    body->addWidget(Objects_, 1);
    Viewport_ = new PreviewViewport(&Preview_, this, false);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    Preview_.SetPresentationVisible(false);
#endif

    Viewport_->setObjectName(QStringLiteral("levelViewport"));
    body->addWidget(Viewport_, 2);
    layout->addLayout(body, 1);
    auto* inspector = new QHBoxLayout;
    Name_ = new QLineEdit(this);
    Name_->setPlaceholderText(QStringLiteral("Object name"));
    inspector->addWidget(Name_);
    for (auto*& translation : Translation_)
    {
        translation = new QDoubleSpinBox(this);
        translation->setRange(-1000000, 1000000);
        translation->setDecimals(4);
        inspector->addWidget(translation);
        connect(translation, &QDoubleSpinBox::editingFinished, this, &LevelWorkspace::Edit);
    }
    mRemoveButton = new QPushButton(QStringLiteral("Remove object"), this);
    inspector->addWidget(mRemoveButton);
    layout->addLayout(inspector);
    layout->addWidget(mStatus);
    mWarnings = new QLabel(this);
    mWarnings->setTextFormat(Qt::PlainText);
    mWarnings->setWordWrap(true);
    layout->addWidget(mWarnings);
    connect(mNewButton, &QPushButton::clicked, this, [this]() {
        const auto path = QFileDialog::getSaveFileName(this,
                                                       QStringLiteral("New 3D scene"),
                                                       QDir(Root_).filePath(QStringLiteral("scenes/main.lulevel")),
                                                       QStringLiteral("Ludus levels (*.lulevel)"));
        if (path.isEmpty() == false)
        {
            (void)Create(path);
        }
    });
    connect(mOpenButton, &QPushButton::clicked, this, [this]() {
        const auto path = QFileDialog::getOpenFileName(this,
                                                       QStringLiteral("Open 3D scene"),
                                                       Root_,
                                                       QStringLiteral("Ludus levels (*.lulevel)"));
        if (path.isEmpty() == false)
        {
            (void)Open(path);
        }
    });
    connect(mImportButton, &QPushButton::clicked, this, [this]() {
        const QString file = QFileDialog::getOpenFileName(
            this,
            QStringLiteral("Import scene"),
            {},
            QStringLiteral("Scenes (*.pbrt *.gltf *.glb *.obj *.luscene.json *.vox *.luvox.json);;PBRT v4 "
                           "(*.pbrt);;glTF 2.0 (*.gltf *.glb);;Wavefront OBJ "
                           "(*.obj);;Ludus scene (*.luscene.json);;Voxels "
                           "(*.vox *.luvox.json)"));
        if (file.isEmpty() == false)
        {
            PreviewSource_ = file;
            (void)PreviewImport(file);
        }
    });
    // Confirm a previewed import: show the dry-run summary, then import on request.
    connect(this, &LevelWorkspace::ImportPreviewFinished, this, [this](bool isAccepted) {
        const QString source = PreviewSource_;
        PreviewSource_.clear();
        if (isAccepted == false || source.isEmpty() == true)
        {
            return;
        }
        QMessageBox* confirm = new QMessageBox(QMessageBox::Question,
                                               QStringLiteral("Import preview"),
                                               DescribeImportPreview(ImportPreview_),
                                               QMessageBox::Ok | QMessageBox::Cancel,
                                               this);
        confirm->setObjectName(QStringLiteral("levelImportPreview"));
        confirm->button(QMessageBox::Ok)->setText(QStringLiteral("Import"));
        confirm->setAttribute(Qt::WA_DeleteOnClose);
        connect(confirm, &QMessageBox::accepted, this, [this, source]() { (void)ImportPreviewed(source); });
        confirm->open();
    });
    connect(mSaveButton, &QPushButton::clicked, this, [this]() { (void)Save(); });
    connect(mCancelButton, &QPushButton::clicked, this, &LevelWorkspace::Cancel);
    connect(Objects_, &QListWidget::currentRowChanged, this, &LevelWorkspace::Inspect);
    connect(Name_, &QLineEdit::editingFinished, this, &LevelWorkspace::Edit);
    connect(mRemoveButton, &QPushButton::clicked, this, [this]() {
        const auto index = Objects_->currentRow();
        if (Busy_ || index < 0)
        {
            return;
        }
        auto objects = Level_.value(QStringLiteral("objects")).toArray();
        const auto id = objects[index].toObject().value(QStringLiteral("id")).toString();
        for (const auto& object : objects)
        {
            if (object.toObject().value(QStringLiteral("parent")).toString() == id)
            {
                mStatus->setText(QStringLiteral("Remove child objects before removing their parent."));
                return;
            }
        }
        auto candidate = Level_;
        objects.removeAt(index);
        candidate.insert(QStringLiteral("objects"), objects);
        Candidate_ = foundation::Move(candidate);
        (void)Start(QStringLiteral("assemble"));
    });
    connect(&Preview_, &RenderPreview::Changed, this, [this]() {
        // Restoring an empty scene clears the preview status. A later notification
        // must preserve the scene operation's diagnostic.
        if (Busy_ == false && Preview_.Status().isEmpty() == false)
        {
            mStatus->setText(Preview_.Status());
        }
    });
    connect(&Preview_, &RenderPreview::Failed, this, [this](const QString& error) {
        if (AwaitingViewport_)
        {
            Rollback(error);
        }
    });
    connect(&Preview_, &RenderPreview::Stopped, this, [this]() {
        // A viewport that stops before its first frame (no GPU sharing, hidden or
        // failed surface) must not leave the operation waiting forever.
        // A failure emits Stopped during teardown before its specific Failed signal.
        // Defer the generic stop fallback so the failure keeps its diagnostic.
        QTimer::singleShot(0, this, [this]() {
            if (AwaitingViewport_ == true && Preview_.Running() == false && mIsPreviewPaused == false)
            {
                Rollback(QStringLiteral("The viewport stopped before rendering the candidate scene."));
            }
        });
    });
    connect(&Preview_, &RenderPreview::FrameReady, this, [this]() {
        if (PublishingCatalog_)
        {
            return;
        }
        if (AwaitingViewport_)
        {
            if (matchesPendingFrame() == false)
            {
                return;
            }
            clearPendingViewportWait();
            if (Operation_ == QStringLiteral("import"))
            {
                CommitImport();
                return;
            }
            CommitCandidate();
        }
        Viewport_->ShowFrame();
    });
    connect(&Decode_, &QThread::finished, this, &LevelWorkspace::Publish);
    Render();
}
LevelWorkspace::~LevelWorkspace()
{
    StopPreview();
    disconnect(&Decode_, nullptr, this, nullptr);
    CancelRequested_.store(true);
    WaitForOperation();
    Decode_.quit();
    (void)Decode_.wait();
}
void LevelWorkspace::SetProject(const QString& root, foundation::uint64 epoch)
{
    if (Epoch_ == epoch && Root_ == root)
    {
        return;
    }
    if (Busy_ == true || mIsValidationRunning == true)
    {
        PendingRoot_ = root;
        PendingEpoch_ = epoch;
        ProjectPending_ = true;
        Cancel();
        CancelPlacementValidation();
        return;
    }
    ClearPlacementPresentation();
    StopPreview();
    (void)Preview_.SetScene({});
    Viewport_->ClearFrame(QStringLiteral("Import a reference scene to render it here."));
    mWarnings->clear();
    mPublicationNotice.clear();
    Scene_ = {};
    Candidate_ = {};
    PreviousScene_ = {};
    Root_ = root;
    Epoch_ = epoch;
    Level_ = {};
    Path_.clear();
    Disk_.clear();
    Dirty_ = false;
    mStatus->setText(
        QStringLiteral("New/open a 3D scene, then import a reference scene. Assets are stored in this project."));
    Render();
}
bool LevelWorkspace::Relative(const QString& path, QString& relative) const
{
    if (Root_.isEmpty())
    {
        return false;
    }
    const auto absolute = QFileInfo(path).absoluteFilePath();
    relative = QDir(Root_).relativeFilePath(absolute);
    auto parent = QFileInfo(absolute).absolutePath();
    while (QFileInfo::exists(parent) == false)
    {
        parent = QFileInfo(parent).absolutePath();
    }
    const auto realParent = QFileInfo(parent).canonicalFilePath();
    const auto realRoot = QFileInfo(Root_).canonicalFilePath();
    return relative.startsWith(QStringLiteral("../")) == false && QDir::isAbsolutePath(relative) == false &&
           absolute.endsWith(QStringLiteral(".lulevel")) &&
           (realParent == realRoot || realParent.startsWith(realRoot + QLatin1Char('/')));
}
bool LevelWorkspace::Create(const QString& path)
{
    QString relative;
    if (CanStartOperation() == false)
    {
        return false;
    }
    if (Relative(path, relative) == false || QFileInfo::exists(path))
    {
        mStatus->setText(QStringLiteral("Choose a new .lulevel path inside this project, or open the existing scene."));
        return false;
    }
    QString levelId;
    if (TryGenerateUuidText(mEntropy, levelId) == false)
    {
        mStatus->setText(DescribeEntropyUnavailable());
        return false;
    }
    if (ConfirmDiscard() == false)
    {
        return false;
    }
    StopPreview();
    (void)Preview_.SetScene({});
    Viewport_->ClearFrame(QStringLiteral("Import a reference scene to render it here."));
    mWarnings->clear();
    mPublicationNotice.clear();
    Level_ = QJsonObject{{QStringLiteral("version"), 1},
                         {QStringLiteral("id"), levelId},
                         {QStringLiteral("name"), QFileInfo(path).completeBaseName()},
                         {QStringLiteral("profile"), QStringLiteral("resident-reference-v1")},
                         {QStringLiteral("objects"), QJsonArray{}},
                         {QStringLiteral("imports"), QJsonArray{}},
                         {QStringLiteral("camera"),
                          QJsonObject{{QStringLiteral("eye"), QJsonArray{0, 0, 3}},
                                      {QStringLiteral("target"), QJsonArray{0, 0, 0}},
                                      {QStringLiteral("up"), QJsonArray{0, 1, 0}},
                                      {QStringLiteral("fov"), 1.0471975512}}}};
    Path_ = foundation::Move(relative);
    Disk_.clear();
    Dirty_ = true;
    Render();
    return true;
}
bool LevelWorkspace::Open(const QString& path)
{
    QString relative;
    if (CanStartOperation() == false || Relative(path, relative) == false || ConfirmDiscard() == false)
    {
        return false;
    }
    return Start(QStringLiteral("open"), relative);
}
bool LevelWorkspace::Import(const QString& source)
{
    if (CanStartOperation() == false || Level_.isEmpty())
    {
        return false;
    }
    const ImportSource split = SplitImportSource(source);
    SourceEntry_ = split.Entry;
    const bool isStarted = Start(QStringLiteral("import"), {}, split.Directory);
    ExpectedSourceDigest_.clear();
    return isStarted;
}
bool LevelWorkspace::ImportPreviewed(const QString& source)
{
    const QString digest = ImportPreview_.value(QStringLiteral("source_digest")).toString();
    if (digest.isEmpty() == true)
    {
        return false;
    }
    ExpectedSourceDigest_ = digest;
    return Import(source);
}
bool LevelWorkspace::PreviewImport(const QString& source)
{
    if (CanStartOperation() == false || Root_.isEmpty() == true)
    {
        return false;
    }
    const ImportSource split = SplitImportSource(source);
    SourceEntry_ = split.Entry;
    Source_ = split.Directory;
    Operation_ = QStringLiteral("preview-import");
    Error_.clear();
    Cancelling_ = false;
    ImportPreview_ = {};
    if (Run({Operation_, {}, Source_, QJsonValue(QJsonValue::Null)}) == false)
    {
        mStatus->setText(QStringLiteral("Could not start the import preview; current scene retained."));
        return false;
    }
    Busy_ = true;
    mStatus->setText(QStringLiteral("Planning the import (dry run)… Previous viewport remains available."));
    Render();
    return true;
}
QWidget* LevelWorkspace::TakeViewport(QWidget* parent)
{
    WorldOwned_ = true;
    Dirty_ = false;
    Viewport_->setParent(parent);
    return Viewport_;
}
void LevelWorkspace::ShowSceneFailure(const QString& error)
{
    if (Preview_.FrameAvailable() == false && Viewport_->HasRetainedGraphFrame() == false)
    {
        Viewport_->ClearFrame(QStringLiteral("Scene unavailable: ") + error);
    }
}
QString LevelWorkspace::StatusText() const
{
    return mStatus->text();
}
bool LevelWorkspace::VerifyAssets(const QJsonObject& level)
{
    if (CanStartOperation() == false || level.isEmpty())
    {
        return false;
    }
    VerificationOnly_ = true;
    Candidate_ = level;
    if (Start(QStringLiteral("assemble")) == false)
    {
        VerificationOnly_ = false;
        return false;
    }
    return true;
}
bool LevelWorkspace::Assemble(const QJsonObject& level)
{
    if (CanStartOperation() == false || level.isEmpty())
    {
        return false;
    }
    VerificationOnly_ = false;
    Candidate_ = level;
    return Start(QStringLiteral("assemble"));
}
bool LevelWorkspace::ImportInto(const QJsonObject& level, const QString& source)
{
    if (CanStartOperation() == false || level.isEmpty())
    {
        return false;
    }
    // Start(import) copies Level_. Retain the authoritative document for this service operation.
    Level_ = level;
    return Import(source);
}
bool LevelWorkspace::ImportPreviewedInto(const QJsonObject& level, const QString& source)
{
    if (CanStartOperation() == false || level.isEmpty() == true)
    {
        return false;
    }
    Level_ = level;
    return ImportPreviewed(source);
}
bool LevelWorkspace::SetImportEnvironment(const QString& file, bool shouldSeparateSun)
{
    if (Busy_ == true || isOperationActive() == true)
    {
        return false;
    }
    mImportEnvironmentFile = file;
    mShouldSeparateSun = shouldSeparateSun;
    ExpectedSourceDigest_.clear();
    ImportPreview_ = {};
    return true;
}
void LevelWorkspace::ClearImportState()
{
    PreviewSource_.clear();
    mImportEnvironmentFile.clear();
    mShouldSeparateSun = false;
    ImportPreview_ = {};
    ImportReports_ = {};
    PendingImportReports_ = {};
    mImportSources = {};
    mPendingImportSources = {};
}
bool LevelWorkspace::Save()
{
    if (CanSave() == false)
    {
        return false;
    }
    return Start(QStringLiteral("save"), Path_);
}
bool LevelWorkspace::Start(const QString& operation, const QString& path, const QString& source)
{
    if (CanStartOperation() == false || Root_.isEmpty() == true)
    {
        return false;
    }
    if (operation != QStringLiteral("assemble"))
    {
        Candidate_ = Level_;
    }
    Error_.clear();
    Scene_ = {};
    mPreviousMaterials = mPresentedScene.TerrainMaterials;
    mPreviousFoliage = mPresentedScene.Foliage;
    mPreviousHumans = mPresentedScene.Humans;
    Success_ = false;
    Cancelling_ = false;
    Source_ = source;
    Operation_ = operation;
    CandidatePath_ = path;
    const QJsonValue expected = Disk_.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(Disk_);
    if (Run({operation, path, source, expected}) == false)
    {
        mStatus->setText(QStringLiteral("Could not start the scene operation; current scene retained."));
        return false;
    }
    Busy_ = true;
    mStatus->setText(QStringLiteral("Validating scene assets… Previous viewport remains available."));
    Render();
    return true;
}
namespace
{
std::span<const foundation::uint8> ToSpan(const QByteArray& bytes) noexcept
{
    return {reinterpret_cast<const foundation::uint8*>(bytes.constData()),
            static_cast<foundation::usize>(bytes.size())};
}

std::string_view ToView(const QByteArray& bytes) noexcept
{
    return {bytes.constData(), static_cast<foundation::usize>(bytes.size())};
}

bool IsCancelRequested(void* context) noexcept
{
    return static_cast<const std::atomic<bool>*>(context)->load() == true;
}

QString DescribeSceneWarnings(const QJsonObject& result)
{
    QStringList warnings;
    for (const QJsonValue warning : result.value(QStringLiteral("warnings")).toArray())
    {
        warnings.append(warning.toString());
    }
    return warnings.join(QLatin1Char('\n'));
}

QString DescribeStage(std::string_view stage)
{
    if (stage == "import")
    {
        return QStringLiteral("Importing reference scene… Previous viewport remains available.");
    }
    if (stage == "preview")
    {
        return QStringLiteral("Planning the import (dry run)… Nothing is written.");
    }
    if (stage == "commit")
    {
        return QStringLiteral("Committing prepared scene assets…");
    }
    if (stage == "save")
    {
        return QStringLiteral("Saving scene…");
    }
    if (stage == "assemble")
    {
        return QStringLiteral("Assembling scene assets…");
    }
    return {};
}
} // namespace
bool LevelWorkspace::Run(const SceneOperationRequest& request)
{
    const QString& operation = request.Operation;
    const QString& path = request.Path;
    const QString& source = request.Source;
    const QJsonValue& expected = request.Expected;
    using namespace ludus::content::scene_cook;
    EditorSceneOperation kind = EditorSceneOperation::Assemble;
    if (operation == QStringLiteral("open"))
    {
        kind = EditorSceneOperation::Open;
    }
    else if (operation == QStringLiteral("import"))
    {
        kind = EditorSceneOperation::Import;
    }
    else if (operation == QStringLiteral("commit-import"))
    {
        kind = EditorSceneOperation::CommitImport;
    }
    else if (operation == QStringLiteral("preview-import"))
    {
        kind = EditorSceneOperation::PreviewImport;
    }
    else if (operation == QStringLiteral("save"))
    {
        kind = EditorSceneOperation::Save;
    }
    else if (operation != QStringLiteral("assemble"))
    {
        return false;
    }
    // The worker owns copies of every input; the widget only reads the results
    // after the thread has finished.
    const bool isPreview = kind == EditorSceneOperation::PreviewImport;
    const bool hasWorld = WorldSnapshot_.Loaded();
    // A preview plans against the document the import would change; Candidate_ belongs to the last operation.
    const QJsonObject current = isPreview == false ? Candidate_
                                : hasWorld == true ? WorldSnapshot_.SceneLevel()
                                                   : Level_;
    QByteArray level = current.isEmpty() == true && isPreview == true
                           ? QByteArray()
                           : QJsonDocument(current).toJson(QJsonDocument::Compact);
    const QJsonArray hiddenObjects = hasWorld == true && (isPreview == true || kind == EditorSceneOperation::Import)
                                         ? WorldSnapshot_.GetHiddenSceneObjects()
                                         : QJsonArray();
    QByteArray hidden =
        hiddenObjects.isEmpty() == true ? QByteArray() : QJsonDocument(hiddenObjects).toJson(QJsonDocument::Compact);
    constexpr qsizetype MAX_LEVEL_BYTES = static_cast<qsizetype>(MAX_METADATA_BYTES);
    if (level.size() > MAX_LEVEL_BYTES || hidden.size() > MAX_LEVEL_BYTES)
    {
        return false;
    }
    QByteArray root = Root_.toUtf8();
    QByteArray relative = path.toUtf8();
    QByteArray from = source.toUtf8();
    struct SceneImportInputs final
    {
        QByteArray Entry;
        QByteArray Environment;
        bool ShouldSeparateSun = false;
    };
    const SceneImportInputs files{SourceEntry_.toUtf8(), mImportEnvironmentFile.toUtf8(), mShouldSeparateSun};
    QByteArray expectedSource = kind == EditorSceneOperation::Import ? ExpectedSourceDigest_.toUtf8() : QByteArray();
    QByteArray digest = expected.isString() ? expected.toString().toUtf8() : QByteArray();
    QByteArray catalog = kind == EditorSceneOperation::CommitImport ? CandidateCatalog_ : QByteArray();
    const bool hasExpected = expected.isString();
    // A default World generates scene source apertures as editable entities, so the cook leaves them out.
    const bool shouldDeferApertures = WorldSnapshot_.Loaded() == true && WorldSnapshot_.HasBuiltInAperture() == true;
    Response_.clear();
    SceneBytes_.clear();
    OperationError_.clear();
    mPublishedRevision.clear();
    if (kind != EditorSceneOperation::Assemble)
    {
        mPublicationNotice.clear();
    }
    mIsPublicationUnconfirmed = false;
    const bool shouldDropResponse = mShouldDropPublicationResponse == true &&
                                    (kind == EditorSceneOperation::Save || kind == EditorSceneOperation::CommitImport);
    if (shouldDropResponse == true)
    {
        mShouldDropPublicationResponse = false;
    }
    if (kind != EditorSceneOperation::CommitImport)
    {
        CandidateCatalog_.clear();
    }
    CancelRequested_.store(false);
    const auto work = [this,
                       kind,
                       hasExpected,
                       shouldDeferApertures,
                       shouldDropResponse,
                       level,
                       hidden,
                       root,
                       relative,
                       from,
                       files,
                       expectedSource,
                       digest,
                       catalog]() {
        EditorSceneProgress progress;
        progress.ContextOrNull = this;
        progress.Report = [](void* context, std::string_view stage) noexcept {
            LevelWorkspace* self = static_cast<LevelWorkspace*>(context);
            const QString text = DescribeStage(stage);
            if (text.isEmpty() == false)
            {
                QMetaObject::invokeMethod(
                    self,
                    [self, text]() {
                        if (self->Busy_ == true && self->Cancelling_ == false)
                        {
                            self->mStatus->setText(text);
                        }
                    },
                    Qt::QueuedConnection);
            }
        };
        Cancellation cancel;
        cancel.Requested = &IsCancelRequested;
        cancel.ContextOrNull = &CancelRequested_;
        // SetEntropySource() is refused while an operation runs, so this read does not race.
        const foundation::identity::EntropySource entropy = mEntropy;
        AssetOptions options;
        options.CancelOrNull = &cancel;
        options.EntropyOrNull = &entropy;
        options.SourceEntry = ToView(files.Entry);
        options.EnvironmentFile = ToView(files.Environment);
        options.ShouldSeparateSun = files.ShouldSeparateSun;
        options.ShouldDeferApertures = shouldDeferApertures;
        options.ExpectedSourceDigest = ToView(expectedSource);
        options.JobsOrNull = mHasImportJobs == true ? &mImportJobs : nullptr;
        EditorSceneRequest request;
        request.Operation = kind;
        request.Root = ToView(root);
        request.Path = ToView(relative);
        request.Source = ToView(from);
        request.Level = kind == EditorSceneOperation::Open ? std::span<const foundation::uint8>() : ToSpan(level);
        request.HiddenObjects = {reinterpret_cast<const foundation::uint8*>(hidden.constData()),
                                 static_cast<foundation::usize>(hidden.size())};
        request.Catalog = ToSpan(catalog);
        request.HasExpected = hasExpected;
        request.Expected = ToView(digest);
        request.ProgressOrNull = &progress;
        EditorSceneResult result;
        AssetError error;
        EditorSceneReceipt receipt;
        const bool isComplete = OperateEditorScene(request, options, result, error, &receipt);
        if (receipt.Publication != EditorScenePublication::None)
        {
            // The save draft and the decoded import candidate already belong to this operation.
            // Only the revision is needed to accept them. Never retry the write to recover JSON.
            if (shouldDropResponse == true)
            {
                result.Response.Clear();
            }
            if (isComplete == false || result.Response.GetSize() == 0)
            {
                if (VerifyEditorScenePublication(request, receipt, error) == false)
                {
                    mIsPublicationUnconfirmed = true;
                    const std::string_view message = error.Message.View();
                    OperationError_ = QString::fromUtf8(message.data(), static_cast<qsizetype>(message.size()));
                    return;
                }
            }
            const QByteArray revision(reinterpret_cast<const char*>(receipt.Revision.Data),
                                      sizeof(receipt.Revision.Data));
            mPublishedRevision = QString::fromLatin1(revision.toHex());
            if (result.Response.GetSize() != 0)
            {
                Response_ = QByteArray(reinterpret_cast<const char*>(result.Response.GetData()),
                                       static_cast<qsizetype>(result.Response.GetSize()));
            }
            return;
        }
        if (isComplete == true)
        {
            Response_ = QByteArray(reinterpret_cast<const char*>(result.Response.GetData()),
                                   static_cast<qsizetype>(result.Response.GetSize()));
            SceneBytes_ = QByteArray(reinterpret_cast<const char*>(result.Scene.GetData()),
                                     static_cast<qsizetype>(result.Scene.GetSize()));
            if (kind == EditorSceneOperation::Import)
            {
                CandidateCatalog_ = QByteArray(reinterpret_cast<const char*>(result.Catalog.GetData()),
                                               static_cast<qsizetype>(result.Catalog.GetSize()));
            }
        }
        else
        {
            const std::string_view message = error.Message.View();
            OperationError_ = QString::fromUtf8(message.data(), static_cast<qsizetype>(message.size()));
        }
    };
#if defined(Q_OS_WASM)
    // The browser Editor is single-threaded: run the cook in-process on the GUI thread after
    // the status text paints. Progress text from the cook is applied when the operation ends.
    constexpr int BROWSER_PAINT_DELAY_MILLISECONDS = 50;
    mIsOperationQueued = true;
    QTimer::singleShot(BROWSER_PAINT_DELAY_MILLISECONDS, this, [this, work]() {
        work();
        mIsOperationQueued = false;
        Completed();
    });
#else
    Operate_ = QThread::create(work);
    connect(Operate_, &QThread::finished, this, [this]() {
        Operate_->deleteLater();
        Operate_ = nullptr;
        Completed();
    });
    Operate_->start();
#endif
    return true;
}
void LevelWorkspace::WaitForOperation()
{
    if (Operate_ != nullptr)
    {
        disconnect(Operate_, nullptr, this, nullptr);
        (void)Operate_->wait();
        delete Operate_;
        Operate_ = nullptr;
    }
}
void LevelWorkspace::Completed()
{
    const QJsonObject result = QJsonDocument::fromJson(Response_).object();
    const bool succeeded = OperationError_.isEmpty() && result.value(QStringLiteral("ok")).toBool();
    if (Operation_ == QStringLiteral("preview-import"))
    {
        const bool isAccepted =
            Cancelling_ == false && succeeded == true && result.value(QStringLiteral("schema")).toInt() == 1;
        Busy_ = false;
        if (isAccepted == true)
        {
            ImportPreview_ = result;
            mStatus->setText(QStringLiteral("Import preview ready; nothing was written."));
        }
        else
        {
            mStatus->setText(Cancelling_ == true                  ? QStringLiteral("Import preview cancelled.")
                             : OperationError_.isEmpty() == false ? OperationError_
                                                                  : QStringLiteral("Import preview failed."));
        }
        Cancelling_ = false;
        Render();
        Q_EMIT ImportPreviewFinished(isAccepted);
        ApplyPendingProject();
        startPlacementValidation();
        return;
    }
    if (mPublishedRevision.isEmpty() == false || mIsPublicationUnconfirmed == true)
    {
        // A late cancel cannot undo a rename, even while a project switch is waiting.
        Cancelling_ = false;
    }
    if (PublishingCatalog_ == true)
    {
        PublishingCatalog_ = false;
        if (mPublishedRevision.isEmpty() == false)
        {
            if (succeeded == false || result.value(QStringLiteral("committed")).toBool() == false)
            {
                mPublicationNotice =
                    QStringLiteral("Import published. Verified the catalog after the response was lost.");
            }
            Viewport_->ShowFrame();
            CommitCandidate();
        }
        else
        {
            Rollback(OperationError_.isEmpty() ? QStringLiteral("Could not publish the prepared catalog.")
                                               : OperationError_);
        }
        return;
    }
    if (Operation_ == QStringLiteral("save") && mPublishedRevision.isEmpty() == false)
    {
        // Save only refreshes metadata. It does not replace the active preview or edit history.
        if (succeeded == true && result.value(QStringLiteral("disk")).toString() == mPublishedRevision)
        {
            ImportReports_ = result.value(QStringLiteral("import_reports")).toObject();
            mImportSources = result.value(QStringLiteral("import_sources")).toObject();
            mWarnings->setText(DescribeSceneWarnings(result));
        }
        else
        {
            mPublicationNotice = QStringLiteral(
                "Scene saved. Verified the file after the response was lost. Reopen to refresh warnings.");
        }
        Disk_ = mPublishedRevision;
        Dirty_ = false;
        Busy_ = false;
        mStatus->setText(mPublicationNotice.isEmpty() == true
                             ? QStringLiteral("Scene saved with verified project-owned assets.")
                             : mPublicationNotice);
        Render();
        Q_EMIT OperationFinished(true);
        ApplyPendingProject();
        startPlacementValidation();
        return;
    }
    if (Cancelling_ == true || succeeded == false || result.value(QStringLiteral("schema")).toInt() != 1)
    {
        Error_ = Cancelling_ == true
                     ? QStringLiteral("Scene operation cancelled before publication. Current scene retained.")
                     : OperationError_;
        if (Error_.isEmpty())
        {
            Error_ = QStringLiteral("Scene operation failed; current scene retained.");
        }
        Publish();
        return;
    }
    PendingImportReports_ = result.value(QStringLiteral("import_reports")).toObject();
    mPendingImportSources = result.value(QStringLiteral("import_sources")).toObject();
    Candidate_ = result.value(QStringLiteral("level")).toObject();
    mImportPlan = result.value(QStringLiteral("import_plan")).toObject();
    CandidateRevisions_ = result.value(QStringLiteral("artifacts")).toObject();
    CatalogExpected_ = result.value(QStringLiteral("catalog_expected"));
    PendingWarnings_ = DescribeSceneWarnings(result);
    if (Operation_ == QStringLiteral("open"))
    {
        CandidateDisk_ = result.value(QStringLiteral("disk")).toString();
    }
#if defined(Q_OS_WASM)
    QTimer::singleShot(0, this, [this]() {
        decodeCandidate();
        Publish();
    });
#else
    auto* worker = new QObject;
    worker->moveToThread(&Decode_);
    connect(&Decode_, &QThread::started, worker, [this]() {
        decodeCandidate();
        Decode_.quit();
    });
    connect(&Decode_, &QThread::finished, worker, &QObject::deleteLater);
    Decode_.start();
#endif
}
void LevelWorkspace::decodeCandidate()
{
    if (SceneBytes_.size() > static_cast<qsizetype>(content::scene_format::MAX_ASSEMBLED_BUNDLE_BYTES))
    {
        Error_ = QStringLiteral("World needs %1 encoded bytes, above the %2-byte limit. Import a smaller source or "
                                "split the content across Worlds.")
                     .arg(SceneBytes_.size())
                     .arg(content::scene_format::MAX_ASSEMBLED_BUNDLE_BYTES);
    }
    else
    {
        const QByteArray& bytes = SceneBytes_;
        Success_ = bytes.isEmpty() && Candidate_.value(QStringLiteral("objects")).toArray().isEmpty();
        if (Success_ == false)
        {
            Success_ = RenderScene::LoadCooked(bytes, Candidate_, Scene_, Error_, CandidateRevisions_);
        }
        WorldDocument authoredWorld = WorldSnapshot_;
        mImportedEntities = {};
        if (Success_ == true && VerificationOnly_ == false && authoredWorld.Loaded() == true &&
            Operation_ == QStringLiteral("import") && authoredWorld.HasBuiltInAperture() == true)
        {
            Success_ = makeImportedEntities(authoredWorld);
        }
        if (Success_ == true && VerificationOnly_ == false && authoredWorld.Loaded() == true &&
            (Operation_ == QStringLiteral("import") || Operation_ == QStringLiteral("open")))
        {
            // Validate the complete entity/component transaction before any
            // candidate viewport or catalog can be published.
            Success_ = authoredWorld.ImportScene(Candidate_, Error_, mImportedEntities, mImportPlan);
        }
        if (Success_ == true && VerificationOnly_ == false && authoredWorld.Loaded() == true &&
            RenderScene::GetSource(Root_, authoredWorld) == RenderSceneSource::ProjectBindings)
        {
            // Scene_ is LoadCooked's decode of these bytes: composing reuses it instead of decoding the bundle again.
            RenderScene authored;
            Success_ =
                RenderScene::Load(Root_,
                                  authoredWorld,
                                  authored,
                                  Error_,
                                  false,
                                  mPreviousMaterials,
                                  mPreviousFoliage,
                                  mPreviousHumans) &&
                RenderScene::MergeLoaded(authored, bytes, Candidate_, Scene_, Scene_, Error_, CandidateRevisions_);
        }
        // The World's switched-off lights; missing sources are listed by the World's light panel.
        LightSwitchReport lightSwitchReport;
        if (Success_ == true && WorldSnapshot_.Loaded() == true &&
            ApplyLightSwitches(WorldSnapshot_.GetLightSwitches(), Scene_, lightSwitchReport) == false)
        {
            Success_ = false;
            Error_ = QStringLiteral("Cooked light table exceeds viewport capacity.");
        }
        if (Success_ == true)
        {
            if (WorldOwned_ == true && Scene_.Identity.isEmpty() == true)
            {
                // An empty World still has a drawable grid. Keep its viewport device and camera alive.
                Scene_.Identity = QCryptographicHash::hash(QByteArrayLiteral("ludus-empty-world-preview") +
                                                               QJsonDocument(Candidate_).toJson(QJsonDocument::Compact),
                                                           QCryptographicHash::Sha256);
            }
            Scene_.SourceWorld = authoredWorld.Loaded() == true
                                     ? QSharedPointer<const WorldDocument>::create(authoredWorld)
                                     : QSharedPointer<const WorldDocument>{};
            Scene_.HasStartView =
                TryParseStartView(Candidate_.value(QStringLiteral("camera")).toObject(), Scene_.StartView);
        }
    }
}
bool LevelWorkspace::makeImportedEntities(const WorldDocument& world)
{
    // The cook detected the format from the file's content; read the same prefix it read.
    constexpr foundation::int64 SCENE_SOURCE_PREFIX_BYTES = 256;
    QFile file(QDir(Source_).filePath(SourceEntry_));
    if (SourceEntry_.isEmpty() == true || file.open(QIODevice::ReadOnly) == false)
    {
        return true; // The reference profile reads a directory; it has no scene source apertures.
    }
    const QByteArray prefix = file.peek(SCENE_SOURCE_PREFIX_BYTES);
    if (content::scene_source::IsSceneSourcePrefix(
            std::string_view(prefix.constData(), static_cast<foundation::usize>(prefix.size()))) == false)
    {
        return true;
    }
    if (file.size() > static_cast<foundation::int64>(content::scene_source::MAX_SCENE_SOURCE_BYTES))
    {
        Error_ = QStringLiteral("%1 exceeds the scene source size limit.").arg(SourceEntry_);
        return false;
    }
    const QByteArray bytes = file.readAll();
    ImportedApertures apertures;
    if (file.error() != QFileDevice::NoError || MakeImportedApertures(bytes,
                                                                      world,
                                                                      Candidate_.value(QStringLiteral("id")).toString(),
                                                                      SourceEntry_,
                                                                      apertures,
                                                                      Error_) == false)
    {
        if (Error_.isEmpty() == true)
        {
            Error_ = QStringLiteral("Could not read %1 again to create its apertures.").arg(SourceEntry_);
        }
        return false;
    }
    mImportedEntities = apertures.Entities;
    for (const QString& warning : apertures.Warnings)
    {
        PendingWarnings_ += (PendingWarnings_.isEmpty() == true ? QString() : QStringLiteral("\n")) + warning;
    }
    return true;
}
void LevelWorkspace::CommitImport()
{
    PublishingCatalog_ = true;
    if (Run({QStringLiteral("commit-import"), {}, Source_, CatalogExpected_}) == false)
    {
        PublishingCatalog_ = false;
        Rollback(QStringLiteral("Could not publish the prepared catalog."));
        return;
    }
    mStatus->setText(QStringLiteral("Committing prepared scene assets…"));
}
void LevelWorkspace::CommitCandidate()
{
    const bool hasNewStartView = Operation_ == QStringLiteral("import") &&
                                 Level_.value(QStringLiteral("camera")) != Candidate_.value(QStringLiteral("camera"));
    Level_ = Candidate_;
    acceptCommittedScene();
    ImportReports_ = PendingImportReports_;
    mImportSources = mPendingImportSources;
    if (Scene_.Identity.isEmpty())
    {
        Viewport_->ClearFrame(QStringLiteral("No visible scene instances."));
    }
    mWarnings->setText(PendingWarnings_);
    if (Operation_ == QStringLiteral("open"))
    {
        Disk_ = CandidateDisk_;
        Path_ = CandidatePath_;
    }
    Dirty_ = WorldOwned_ == false && Operation_ != QStringLiteral("open");
    Busy_ = false;
    PreviousScene_ = {};
    mStatus->setText(Operation_ == QStringLiteral("import") && mPublicationNotice.isEmpty() == false
                         ? mPublicationNotice
                         : QStringLiteral("Scene ready."));
    if (hasNewStartView == true)
    {
        // The first import can supply a start view. Add-on imports retain the active camera.
        static_cast<void>(Preview_.GoToStartView());
    }
    Render();
    Q_EMIT OperationFinished(true);
    ApplyPendingProject();
    startPlacementValidation();
}
// The copy is the contract: error may alias RenderPreview's status, which SetScene below clears.
void LevelWorkspace::Rollback(QString error) // NOLINT(performance-unnecessary-value-param)
{
    const bool hasPreviousFrame = Viewport_->HasRetainedGraphFrame();
    clearPendingViewportWait();
    PublishingCatalog_ = false;
    // A retained native image leases this device and Qt window. Keep both alive while restoring
    // the accepted scene; stopping would erase the image before a replacement is drawable.
    if (hasPreviousFrame == false)
    {
        Preview_.Stop();
    }
    if (Preview_.SetScene(PreviousScene_) == true && PreviousScene_.Identity.isEmpty() == false)
    {
        (void)Preview_.Start();
    }
    if (Preview_.Running() == false && hasPreviousFrame == false)
    {
        // Show the refusal in the viewport, not only in the status line.
        Viewport_->ClearFrame(error);
    }
    PreviousScene_ = {};
    Busy_ = false;
    mStatus->setText(error + QStringLiteral(" Previous scene and level retained."));
    Render();
    Q_EMIT OperationFinished(false);
    ApplyPendingProject();
    startPlacementValidation();
}
bool LevelWorkspace::matchesPendingFrame() const noexcept
{
    const PreviewFrameIdentity& completed = Preview_.GetCompletedFrameIdentity();
    return mPendingValidationRequest != 0 && completed.ValidationRequest == mPendingValidationRequest &&
           completed.WorldRevision == mPendingWorldRevision && completed.SceneIdentity == mPendingSceneIdentity &&
           completed.DeviceSerial != 0 && completed.DeviceSerial == Preview_.GetDeviceSerial();
}
void LevelWorkspace::clearPendingViewportWait() noexcept
{
    const foundation::uint64 request = mPendingValidationRequest;
    AwaitingViewport_ = false;
    mPendingValidationRequest = 0;
    mPendingWorldRevision = 0;
    mPendingSceneIdentity.clear();
    Preview_.EndValidationFrame(request);
}
void LevelWorkspace::Publish()
{
    if (mIsValidationRunning == true)
    {
        finishPlacementValidation();
        return;
    }
    if (Success_ == false || Cancelling_)
    {
        Busy_ = false;
        mStatus->setText(Error_);
        const bool verification = VerificationOnly_;
        VerificationOnly_ = false;
        Render();
        if (verification)
        {
            Q_EMIT AssetsVerified(false);
        }
        else
        {
            Q_EMIT OperationFinished(false);
        }
        ApplyPendingProject();
        startPlacementValidation();
        return;
    }
    if (VerificationOnly_)
    {
        VerificationOnly_ = false;
        Busy_ = false;
        mStatus->setText(QStringLiteral("World scene assets verified."));
        Render();
        Q_EMIT AssetsVerified(true);
        ApplyPendingProject();
        startPlacementValidation();
        return;
    }
    PreviousScene_ = Preview_.Scene();
    // A frame that predates PreviousScene_ does not validate it, so it cannot validate an identical candidate.
    const bool hasExistingFrame = Preview_.HasCurrentSceneFrame() &&
                                  PreviousScene_.PacketIdentity == Scene_.PacketIdentity &&
                                  PreviousScene_.AssetsIdentity == Scene_.AssetsIdentity;
    if (hasExistingFrame == false)
    {
        Viewport_->HoldFrame();
    }
    Q_EMIT PreviewStarting();
    if (Preview_.SetScene(Scene_) == false)
    {
        Rollback(Preview_.Status());
        return;
    }
    if (Scene_.Identity.isEmpty() || hasExistingFrame)
    {
        if (Operation_ == QStringLiteral("import"))
        {
            CommitImport();
        }
        else
        {
            CommitCandidate();
        }
        return;
    }
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (PreviewViewport::CanPresent() == false)
    {
        // Commit without a rendered frame, but say why the viewport stays empty
        // instead of leaving the generic placeholder.
        Viewport_->ClearFrame(QStringLiteral("Scene ready, but this Editor cannot show the GPU viewport here: native "
                                             "GPU sharing needs macOS (Metal), or X11/Wayland with Vulkan "
                                             "(this build uses Qt %1 on platform '%2').")
                                  .arg(QStringLiteral(QT_VERSION_STR), QGuiApplication::platformName()));
        if (Operation_ == QStringLiteral("import"))
        {
            CommitImport();
        }
        else
        {
            CommitCandidate();
        }
        return;
    }
    AwaitingViewport_ = true;
    mPendingSceneIdentity = Scene_.Identity;
    mPendingWorldRevision = Preview_.GetWorldRevision();
    mPendingValidationRequest = Preview_.BeginValidationFrame();
    const bool isStarting = Preview_.Start();
    if (AwaitingViewport_ == false)
    {
        // The viewport finished the operation while starting: a device that cannot start (the browser
        // viewport with neither WebGPU nor WebGL 2) emits Failed, and Rollback already named that cause.
        // Rolling back again would replace it with the status the restored scene cleared.
        return;
    }
    if (isStarting == false)
    {
        Rollback(Preview_.Status());
        return;
    }
    mStatus->setText(
        QStringLiteral("Preparing candidate viewport; the current level stays active until its first rendered frame."));
#else
    if (Operation_ == QStringLiteral("import"))
    {
        CommitImport();
    }
    else
    {
        CommitCandidate();
    }
    Viewport_->ClearFrame(QStringLiteral("Scene ready. This Editor build has no native rendered viewport "
                                         "(configure with LUDUS_EDITOR_RENDER_PREVIEW)."));
    mStatus->setText(QStringLiteral("Scene ready. This Editor build has no native rendered viewport."));
#endif
}
void LevelWorkspace::ApplyPendingProject()
{
    if (ProjectPending_ && Busy_ == false)
    {
        ProjectPending_ = false;
        SetProject(PendingRoot_, PendingEpoch_);
    }
}
void LevelWorkspace::Cancel()
{
    if (Busy_ == false)
    {
        return;
    }
    Cancelling_ = true;
    if (AwaitingViewport_)
    {
        Rollback(QStringLiteral("Import cancelled."));
        return;
    }
    CancelRequested_.store(true);
    mStatus->setText(QStringLiteral("Cancelling; waiting for the owned operation to drain…"));
}
bool LevelWorkspace::ConfirmDiscard()
{
    if (Busy_)
    {
        mStatus->setText(
            QStringLiteral("Finish or cancel the current scene operation before closing/changing projects."));
        return false;
    }
    if (WorldOwned_ || Dirty_ == false)
    {
        return true;
    }
    const auto choice = QMessageBox::warning(this,
                                             QStringLiteral("Unsaved 3D scene"),
                                             QStringLiteral("Discard unsaved scene edits?"),
                                             QMessageBox::Discard | QMessageBox::Cancel,
                                             QMessageBox::Cancel);
    return choice == QMessageBox::Discard;
}
void LevelWorkspace::SetSelection(const QString& id)
{
    Preview_.SetSelection(id);
}
void LevelWorkspace::StopPreview() noexcept
{
    mIsPreviewPaused = false;
    Preview_.Stop();
}
void LevelWorkspace::PausePreview() noexcept
{
    mIsPreviewPaused = true;
    Preview_.Stop();
}
void LevelWorkspace::Render()
{
    Rendering_ = true;
    const auto selected = Objects_->currentRow();
    Objects_->clear();
    for (const auto& value : Level_.value(QStringLiteral("objects")).toArray())
    {
        Objects_->addItem(value.toObject().value(QStringLiteral("name")).toString());
    }
    if (selected >= 0 && selected < Objects_->count())
    {
        Objects_->setCurrentRow(selected);
    }
    mFile->setText(Path_.isEmpty() ? QStringLiteral("No 3D scene open")
                                   : Path_ + (Dirty_ ? QStringLiteral(" *") : QString()));
    mNewButton->setEnabled(Busy_ == false && Root_.isEmpty() == false);
    mOpenButton->setEnabled(Busy_ == false && Root_.isEmpty() == false);
    mImportButton->setEnabled(Busy_ == false && Level_.isEmpty() == false);
    mSaveButton->setEnabled(CanSave());
    mCancelButton->setEnabled(Busy_ && Operation_ != QStringLiteral("save") && PublishingCatalog_ == false);
    Objects_->setEnabled(Busy_ == false);
    Rendering_ = false;
    Inspect();
    Q_EMIT DocumentChanged();
}
void LevelWorkspace::Inspect()
{
    if (Rendering_)
    {
        return;
    }
    Rendering_ = true;
    const auto index = Objects_->currentRow();
    const auto objects = Level_.value(QStringLiteral("objects")).toArray();
    const bool isAvailable = Busy_ == false && index >= 0 && index < objects.size();
    Name_->setEnabled(isAvailable);
    mRemoveButton->setEnabled(isAvailable);
    const QJsonObject object = isAvailable ? objects[index].toObject() : QJsonObject{};
    Name_->setText(object.value(QStringLiteral("name")).toString());
    const auto transform = object.value(QStringLiteral("transform")).toArray();
    for (foundation::int32 i = 0; i < 3; ++i)
    {
        Translation_[i]->setEnabled(isAvailable);
        Translation_[i]->setValue(transform.size() == 12 ? transform[9 + i].toDouble() : 0);
    }
    Rendering_ = false;
}
void LevelWorkspace::Edit()
{
    if (Rendering_ || Busy_ || Objects_->currentRow() < 0 || Name_->text().isEmpty())
    {
        return;
    }
    auto objects = Level_.value(QStringLiteral("objects")).toArray();
    const auto index = Objects_->currentRow();
    auto object = objects[index].toObject();
    auto transform = object.value(QStringLiteral("transform")).toArray();
    object.insert(QStringLiteral("name"), Name_->text());
    for (foundation::int32 i = 0; i < 3; ++i)
    {
        transform[9 + i] = Translation_[i]->value();
    }
    object.insert(QStringLiteral("transform"), transform);
    if (objects[index].toObject() == object)
    {
        return;
    }
    objects[index] = object;
    Candidate_ = Level_;
    Candidate_.insert(QStringLiteral("objects"), objects);
    (void)Start(QStringLiteral("assemble"));
}
PlacementPublication LevelWorkspace::PublishPlacement(const QJsonObject& level, const WorldDocument& world)
{
    if (Busy_ == true || WorldOwned_ == false)
    {
        return PlacementPublication::RequiresAssembly;
    }
    const QJsonObject unplacedWorld = world.MakeDraftWithoutScenePlacements();
    if (unplacedWorld != mPresentedWorld)
    {
        return PlacementPublication::RequiresAssembly;
    }
    if (level == mPresentedLevel)
    {
        followSourceWorld(world);
        return PlacementPublication::Unchanged;
    }
    if (mPresentedScene.Definition == nullptr)
    {
        return PlacementPublication::RequiresAssembly;
    }
    if (mPlacementValidation != PlacementValidation::Ready && level == mValidatedLevel &&
        unplacedWorld == mValidatedWorld)
    {
        // Back to the validated placement (Undo): that cook's own scene needs no validation.
        if (presentScene(mValidatedScene) == false)
        {
            return PlacementPublication::RequiresAssembly;
        }
        ++mPlacementGeneration;
        mPresentedLevel = mValidatedLevel;
        mPlacementValidation = PlacementValidation::Ready;
        mStatus->setText(QStringLiteral("Scene ready."));
        return PlacementPublication::Published;
    }
    RenderScene placed;
    QString error;
    const PlacedSceneStatus status = DerivePlacedScene(mPresentedScene, mPresentedLevel, level, placed, error);
    if (status == PlacedSceneStatus::Unchanged)
    {
        followSourceWorld(world);
        return PlacementPublication::Unchanged;
    }
    placed.SourceWorld = QSharedPointer<const WorldDocument>::create(world);
    // A failed derivation (for example a placement outside float32 range) is reported by the full assembly.
    if (status == PlacedSceneStatus::RequiresAssembly || presentScene(placed) == false)
    {
        return PlacementPublication::RequiresAssembly;
    }
    ++mPlacementGeneration;
    mPresentedLevel = level;
    mPlacementWorld = world;
    mPlacementValidation = PlacementValidation::Pending;
    mStatus->setText(QStringLiteral("Objects placed. Validating scene assets in the background…"));
    startPlacementValidation();
    return PlacementPublication::Published;
}
PlacementPublication LevelWorkspace::PublishLightSwitches(const QJsonObject& level, const WorldDocument& world)
{
    if (Busy_ == true || WorldOwned_ == false || mPresentedScene.Definition == nullptr ||
        mPlacementValidation != PlacementValidation::Ready || level != mPresentedLevel)
    {
        return PlacementPublication::RequiresAssembly;
    }
    const QJsonObject unplacedWorld = world.MakeDraftWithoutScenePlacements();
    QJsonObject unswitchedWorld = unplacedWorld;
    unswitchedWorld.remove(QStringLiteral("disabled_lights"));
    QJsonObject presentedUnswitchedWorld = mPresentedWorld;
    presentedUnswitchedWorld.remove(QStringLiteral("disabled_lights"));
    if (unswitchedWorld != presentedUnswitchedWorld)
    {
        return PlacementPublication::RequiresAssembly;
    }
    if (unplacedWorld == mPresentedWorld)
    {
        followSourceWorld(world);
        return PlacementPublication::Unchanged;
    }
    RenderScene switched = mPresentedScene;
    switched.SourceWorld = QSharedPointer<const WorldDocument>::create(world);
    LightSwitchReport report;
    if (ApplyLightSwitches(world.GetLightSwitches(), switched, report) == false || presentScene(switched) == false)
    {
        return PlacementPublication::RequiresAssembly;
    }
    // Ready means the presented scene is the validated one; switches need no cook to stay valid.
    mPresentedWorld = unplacedWorld;
    mValidatedScene = mPresentedScene;
    mValidatedWorld = mPresentedWorld;
    mStatus->setText(QStringLiteral("Light switches applied."));
    return PlacementPublication::Published;
}
void LevelWorkspace::followSourceWorld(const WorldDocument& world)
{
    if (mPresentedScene.Definition != nullptr && Busy_ == false)
    {
        mPresentedScene.SourceWorld = QSharedPointer<const WorldDocument>::create(world);
        Preview_.SetSourceWorld(mPresentedScene.SourceWorld);
    }
}
bool LevelWorkspace::PublishProbeVolume(const QJsonObject& level, const WorldDocument& world)
{
    if (Busy_ == true || WorldOwned_ == false || level != mPresentedLevel || mValidatedWorld != mPresentedWorld)
    {
        return false;
    }
    const QJsonObject unplacedWorld = world.MakeDraftWithoutScenePlacements();
    graphics::renderer::GiProbeGrid grid;
    if (TryReadStandaloneProbeEdit(mPresentedWorld, unplacedWorld, world, mPresentedScene, grid) == false)
    {
        return false;
    }
    // Both placement snapshots share the authored probe data. A placement rollback only rolls back the meshes.
    mPresentedWorld = unplacedWorld;
    mValidatedWorld = unplacedWorld;
    mPlacementWorld = world;
    mPresentedScene.ProbeGrid = grid;
    mValidatedScene.ProbeGrid = grid;
    Preview_.SetProbeGrid(grid);
    followSourceWorld(world);
    mValidatedScene.SourceWorld = mPresentedScene.SourceWorld;
    return true;
}
bool LevelWorkspace::IsPresentingWorld(const WorldDocument& world) const
{
    return mPresentedScene.Definition != nullptr && mPresentedLevel == world.SceneLevel() &&
           mPresentedWorld == world.MakeDraftWithoutScenePlacements();
}

void LevelWorkspace::CancelPlacementValidation() noexcept
{
    if (mIsValidationRunning == true)
    {
        mIsValidationCancelled = true;
        CancelRequested_.store(true);
    }
}
void LevelWorkspace::ClearPlacementPresentation() noexcept
{
    CancelPlacementValidation();
    ++mPlacementGeneration;
    mPlacementValidation = PlacementValidation::Ready;
    mPresentedScene = {};
    mPresentedLevel = {};
    mPresentedWorld = {};
    mValidatedScene = {};
    mValidatedLevel = {};
    mValidatedWorld = {};
    mPlacementWorld = {};
}
bool LevelWorkspace::presentScene(const RenderScene& scene)
{
    if (Preview_.SetScene(scene) == false)
    {
        Error_ = Preview_.Status();
        return false;
    }
    mPresentedScene = scene;
    return true;
}
void LevelWorkspace::acceptCommittedScene()
{
    ++mPlacementGeneration;
    mPlacementValidation = PlacementValidation::Ready;
    mPresentedScene = Scene_;
    mPresentedLevel = Level_;
    mPresentedWorld =
        WorldSnapshot_.Loaded() == true ? WorldSnapshot_.MakeDraftWithoutScenePlacements() : QJsonObject{};
    mValidatedScene = mPresentedScene;
    mValidatedLevel = mPresentedLevel;
    mValidatedWorld = mPresentedWorld;
}
void LevelWorkspace::startPlacementValidation()
{
    if (mPlacementValidation != PlacementValidation::Pending || CanStartOperation() == false || Root_.isEmpty() == true)
    {
        return;
    }
    // The fields Start() resets, without Busy_: placement edits continue while this cook runs.
    Candidate_ = mPresentedLevel;
    WorldSnapshot_ = mPlacementWorld;
    VerificationOnly_ = false;
    Error_.clear();
    Scene_ = {};
    mPreviousMaterials = mPresentedScene.TerrainMaterials;
    mPreviousFoliage = mPresentedScene.Foliage;
    mPreviousHumans = mPresentedScene.Humans;
    Success_ = false;
    Cancelling_ = false;
    Source_.clear();
    Operation_ = QStringLiteral("assemble");
    CandidatePath_.clear();
    mIsValidationCancelled = false;
    mValidationGeneration = mPlacementGeneration;
    mIsValidationRunning = true;
    mPlacementValidation = PlacementValidation::Running;
    const QJsonValue expected = Disk_.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(Disk_);
    if (Run({Operation_, {}, {}, expected}) == false)
    {
        Error_ = QStringLiteral("Could not start the scene validation.");
        finishPlacementValidation();
    }
}
void LevelWorkspace::finishPlacementValidation()
{
    RenderScene cooked = foundation::Move(Scene_);
    Scene_ = {};
    mIsValidationRunning = false;
    const bool isCurrent = mIsValidationCancelled == false && mValidationGeneration == mPlacementGeneration;
    mIsValidationCancelled = false;
    PlacementValidationResult result = PlacementValidationResult::Superseded;
    if (isCurrent == true)
    {
        bool isAccepted = Success_ == true;
        // A probe edit can arrive while this worker validates mesh placements from an older World snapshot.
        cooked.ProbeGrid = mPresentedScene.ProbeGrid;
        cooked.SourceWorld = mPresentedScene.SourceWorld;
        if (isAccepted == true && IsSamePlacedScene(mPresentedScene, cooked) == false)
        {
            // The cook is authoritative: present its scene when it differs from the derived one.
            isAccepted = presentScene(cooked);
        }
        if (isAccepted == true)
        {
            Level_ = Candidate_;
            mWarnings->setText(PendingWarnings_);
            mPresentedLevel = Level_;
            mValidatedScene = mPresentedScene;
            mValidatedLevel = mPresentedLevel;
            mValidatedWorld = mPresentedWorld;
            mStatus->setText(QStringLiteral("Scene ready."));
            result = PlacementValidationResult::Accepted;
        }
        else
        {
            if (Error_.isEmpty() == true)
            {
                Error_ = QStringLiteral("Scene validation failed.");
            }
            // As after a failed assembly, the last validated scene returns and the World keeps the edit.
            if (presentScene(mValidatedScene) == true)
            {
                mPresentedLevel = mValidatedLevel;
                mPresentedWorld = mValidatedWorld;
            }
            else
            {
                mPresentedScene = {};
                mPresentedLevel = {};
                mPresentedWorld = {};
            }
            mStatus->setText(Error_ + QStringLiteral(" Previous scene retained."));
            result = PlacementValidationResult::Rejected;
        }
        ++mPlacementGeneration;
        mPlacementValidation = PlacementValidation::Ready;
    }
    else if (mPlacementValidation == PlacementValidation::Running)
    {
        // Cancelled for a full assembly: the derived scene still waits for its validation.
        mPlacementValidation = PlacementValidation::Pending;
    }
    Render();
    Q_EMIT PlacementValidationFinished(result);
    ApplyPendingProject();
    startPlacementValidation();
}
} // namespace ludus::editor
