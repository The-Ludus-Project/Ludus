#include "internal/render_script_actions.h"

#include "internal/graph_bindings_document.h"
#include "internal/render_graph_variables.h"
#include "internal/render_script_operations.h"

#include <QAction>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFormLayout>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 DIALOG_WIDTH = 620;
/// Interval a new "Every N renders" trigger starts with.
constexpr int32 DEFAULT_INTERVAL = 16;
/// Callback files the picker lists.
constexpr qsizetype MAX_LISTED_SOURCES = 256;
/// Values one read can deliver (runtime/render_scripts MAX_RESULTS).
constexpr int32 MAX_RECORDS = 32;
constexpr int32 PRODUCER_ROLE = Qt::UserRole + 1;
const QString EVERY = QStringLiteral("every");
const QString EVERY_PREFIX = QStringLiteral("every:");
const QString NEW_PREFIX = QStringLiteral("new:");
const QString FILE_PREFIX = QStringLiteral("file:");
const QString JOIN_PREFIX = QStringLiteral("join:");
const QString NATIVE = QStringLiteral("native");
const QString THIS_TARGET = QStringLiteral("this");
const QString EVERY_TARGET = QStringLiteral("all");
const QString KEEP_TARGETS = QStringLiteral("keep");
const QString ADD_TARGET = QStringLiteral("add");
const QString SOURCE_FOLDER = QStringLiteral("scripts/render");

/// Saved callbacks below the project's scripts folder, as project-relative paths.
[[nodiscard]] QStringList FindSources(const QString& projectRoot)
{
    QStringList sources;
    const QDir root(projectRoot);
    QDirIterator files(root.filePath(QStringLiteral("scripts")),
                       {QLatin1Char('*') + GetRenderScriptSuffix()},
                       QDir::Files | QDir::NoSymLinks,
                       QDirIterator::Subdirectories);
    while (files.hasNext() == true && sources.size() < MAX_LISTED_SOURCES)
    {
        sources.append(root.relativeFilePath(files.next()));
    }
    sources.sort();
    return sources;
}

[[nodiscard]] bool DoTargetsOverlap(const RenderScriptAttachment& first, const RenderScriptAttachment& second)
{
    if (first.IsForAllTargets == true || second.IsForAllTargets == true)
    {
        return true;
    }
    for (const GraphBindingScope& target : first.Targets)
    {
        if (second.Targets.contains(target) == true)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] QStringList GetIds(const QJsonArray& ports)
{
    QStringList ids;
    for (const QJsonValueConstRef port : ports)
    {
        ids.append(port.toObject().value(QStringLiteral("id")).toString());
    }
    return ids;
}

/// Same resource, range and layout, whatever the endpoint is called.
[[nodiscard]] bool AreEquivalent(QJsonObject first, QJsonObject second)
{
    first.remove(QStringLiteral("id"));
    second.remove(QStringLiteral("id"));
    return first == second;
}

/// True when candidate can replace the producer of port without changing the callback.
[[nodiscard]] bool CanRebind(const QJsonObject& port, const RenderScriptCandidate& candidate)
{
    const bool isWrite = port.value(QStringLiteral("access")).toString() == QStringLiteral("Write");
    return port.value(QStringLiteral("kind")).toString() == candidate.Kind && candidate.IsWrite == isWrite &&
           (candidate.Kind != QStringLiteral("Input") || port.value(QStringLiteral("layout")) == candidate.Layout);
}

void DisableLastItem(QComboBox& inoutBox)
{
    QStandardItemModel* modelOrNull = qobject_cast<QStandardItemModel*>(inoutBox.model());
    if (modelOrNull != nullptr)
    {
        modelOrNull->item(inoutBox.count() - 1)->setEnabled(false);
    }
}
} // namespace

RenderScriptActions::RenderScriptActions(RenderGraphDocument& inoutDocument,
                                         RenderScriptController& inoutController,
                                         QObject* parentOrNull)
    : QObject(parentOrNull), mDocument(inoutDocument), mController(inoutController)
{
}

void RenderScriptActions::SetGraphBindings(const GraphBindingsDocument* bindingsOrNull)
{
    mBindingsOrNull = bindingsOrNull;
}

bool RenderScriptActions::ShouldOfferBinding() const
{
    const RenderScriptContext& context = mController.GetContext();
    if (context.Root.isEmpty() == true || mBindingsOrNull == nullptr || mBindingsOrNull->GetSaved().IsPresent == false)
    {
        return false;
    }
    const GraphBindings& bindings = mBindingsOrNull->GetSaved();
    const QString key = bindings.FindKey(context.Root);
    return key.isEmpty() == true || (context.Target.IsShared() == false &&
                                     bindings.GetEffectiveChoice(context.Target).Allowed.contains(key) == false);
}

QString RenderScriptActions::DescribeAddProblem() const
{
    const RenderScriptContext& context = mController.GetContext();
    if (context.Root.isEmpty() == true)
    {
        return QStringLiteral("Render scripts belong to a project graph. Open or create a project graph package first; "
                              "Customize copies the built-in graph into the project.");
    }
    if (context.Configuration.isEmpty() == true)
    {
        return QStringLiteral("Show a configuration of the root graph, then add a script.");
    }
    if (ShouldOfferBinding() == false)
    {
        return {};
    }
    return mBindingsOrNull->GetSaved().FindKey(context.Root).isEmpty() == true
               ? QStringLiteral("No World or scene can select this graph yet, so a script would never run. Bind the "
                                "graph and save Project Settings, then add the script.")
               : QStringLiteral("%1 cannot select this graph. Allow the graph for it and save Project Settings, then "
                                "add the script.")
                     .arg(DescribeGraphBindingScope(context.Target));
}

const RenderScriptRow* RenderScriptActions::findRowOrNull(const QString& id)
{
    mRows = mController.GetRows();
    for (const RenderScriptRow& row : mRows)
    {
        if (row.Attachment.Id == id)
        {
            return &row;
        }
    }
    Q_EMIT Failed(
        QStringLiteral("The render script %1 is no longer in the project. Undo restores a removed script.").arg(id));
    return nullptr;
}

void RenderScriptActions::Add(QWidget& inoutSurface, const QString& producer, const QString& port)
{
    const QString problem = DescribeAddProblem();
    if (problem.isEmpty() == false)
    {
        QMessageBox box(QMessageBox::Information,
                        QStringLiteral("Add Render Script"),
                        problem,
                        {},
                        inoutSurface.window());
        box.setObjectName(QStringLiteral("renderScriptAddProblem"));
        QPushButton* bindOrNull = nullptr;
        if (ShouldOfferBinding() == true)
        {
            bindOrNull = box.addButton(QStringLiteral("Bind to World or Scene..."), QMessageBox::AcceptRole);
            bindOrNull->setObjectName(QStringLiteral("renderScriptBind"));
        }
        box.setDefaultButton(box.addButton(QMessageBox::Cancel));
        static_cast<void>(box.exec());
        if (bindOrNull != nullptr && box.clickedButton() == bindOrNull)
        {
            Q_EMIT BindingRequested();
        }
        return;
    }
    mController.RequestCandidates();
    RenderScriptDialog dialog(*this, RenderScriptDialog::Purpose::Add, {}, producer, port, inoutSurface.window());
    static_cast<void>(dialog.exec());
}

void RenderScriptActions::Edit(QWidget& inoutSurface, const QString& id)
{
    if (const RenderScriptRow* rowOrNull = findRowOrNull(id); rowOrNull != nullptr)
    {
        const RenderScriptAttachment attachment = rowOrNull->Attachment;
        if (attachment.Ports.isEmpty() == true)
        {
            Q_EMIT EventEditRequested(&inoutSurface, id);
            return;
        }
        mController.RequestCandidates();
        RenderScriptDialog dialog(*this, RenderScriptDialog::Purpose::Edit, attachment, {}, {}, inoutSurface.window());
        static_cast<void>(dialog.exec());
    }
}

void RenderScriptActions::Rebind(QWidget& inoutSurface, const QString& id, const QString& port)
{
    if (const RenderScriptRow* rowOrNull = findRowOrNull(id); rowOrNull != nullptr)
    {
        mController.RequestCandidates();
        const RenderScriptAttachment attachment = rowOrNull->Attachment;
        const QString wanted = port.isEmpty() == true ? rowOrNull->Port : port;
        RenderScriptDialog dialog(*this,
                                  RenderScriptDialog::Purpose::Rebind,
                                  attachment,
                                  {},
                                  wanted,
                                  inoutSurface.window());
        static_cast<void>(dialog.exec());
    }
}

void RenderScriptActions::Remove(QWidget& inoutSurface, const QString& id)
{
    const RenderScriptRow* rowOrNull = findRowOrNull(id);
    if (rowOrNull == nullptr)
    {
        return;
    }
    RenderGraphSnapshot candidate = mDocument.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    QMessageBox box(QMessageBox::Question,
                    QStringLiteral("Remove Render Script"),
                    DescribeRenderScriptRemoval(candidate, mDocument.GetRootGraph(), rowOrNull->Attachment),
                    {},
                    inoutSurface.window());
    box.setObjectName(QStringLiteral("renderScriptRemoval"));
    QPushButton* remove = box.addButton(QStringLiteral("Remove Script"), QMessageBox::DestructiveRole);
    remove->setObjectName(QStringLiteral("renderScriptConfirmRemoval"));
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    static_cast<void>(box.exec());
    if (box.clickedButton() != remove)
    {
        return;
    }
    QString error;
    const bool isRemoved = rowOrNull->Attachment.HasVariableBindings == true
                               ? RemoveRenderEvent(candidate, mDocument.GetRootGraph(), id, error)
                               : RemoveRenderScript(candidate, mDocument.GetRootGraph(), id, error);
    if (isRemoved == false || Commit(candidate, "Remove Render Script", id, error) == false)
    {
        Q_EMIT Failed(error);
    }
}

void RenderScriptActions::Repair(QWidget& inoutSurface, const QString& id)
{
    const RenderScriptRow* rowOrNull = findRowOrNull(id);
    if (rowOrNull == nullptr)
    {
        return;
    }
    if (rowOrNull->Action == QStringLiteral("Rebind"))
    {
        Rebind(inoutSurface, id);
    }
    else if (rowOrNull->Action == QStringLiteral("ChooseSource"))
    {
        Edit(inoutSurface, id);
    }
    else
    {
        const RenderScriptSite site =
            rowOrNull->Sites.isEmpty() == true ? RenderScriptSite{} : rowOrNull->Sites.first();
        GoToCode(id, site.Line, site.Column);
    }
}

void RenderScriptActions::Run(const QString& id)
{
    QString error;
    if (mController.Run(id, error) == false)
    {
        Q_EMIT Failed(error);
    }
}

void RenderScriptActions::Cancel(const QString& id)
{
    if (mController.Cancel(id) == false)
    {
        Q_EMIT Failed(QStringLiteral("%1 has nothing to cancel.").arg(id));
    }
}

void RenderScriptActions::GoToCode(const QString& id, int32 line, int32 column)
{
    if (const RenderScriptRow* rowOrNull = findRowOrNull(id); rowOrNull != nullptr)
    {
        Q_EMIT CodeRequested(id, rowOrNull->Attachment.Source, line, column);
    }
}

bool RenderScriptActions::Commit(const RenderGraphSnapshot& candidate,
                                 const char* name,
                                 const QString& id,
                                 QString& outError)
{
    const RenderGraphDocumentStatus status = mDocument.CommitScripts(candidate, name);
    if (status != RenderGraphDocumentStatus::Ok)
    {
        outError =
            status == RenderGraphDocumentStatus::Conflict
                ? QStringLiteral("The project's files changed on disk. Reload or keep them from the graph's "
                                 "status line, then try again.")
            : status == RenderGraphDocumentStatus::Capacity
                ? DescribePackageCapacity()
                : QStringLiteral("The graph did not accept this edit. Open the project graph again, then retry.");
        return false;
    }
    Q_EMIT Edited(id);
    return true;
}

void RenderScriptActions::AddMenu(QMenu& inoutMenu, QWidget& inoutSurface, const QString& producer)
{
    QWidget* surfaceAddress = &inoutSurface;
    QAction* add = inoutMenu.addAction(QStringLiteral("Add Render Script..."));
    add->setObjectName(QStringLiteral("renderScriptAddAction"));
    add->setEnabled(mController.GetContext().Root.isEmpty() == false);
    add->setToolTip(add->isEnabled() == true
                        ? QStringLiteral("Drive a value of this graph, or read its results, with project code.")
                        : DescribeAddProblem());
    connect(add, &QAction::triggered, this, [this, surfaceAddress, producer]() { Add(*surfaceAddress, producer); });
    const QVector<RenderScriptRow> rows = mController.GetRows();
    for (const RenderScriptRow& row : rows)
    {
        bool isShown = producer.isEmpty();
        for (const QJsonValueConstRef port : row.Attachment.Ports)
        {
            isShown = isShown == true || port.toObject().value(QStringLiteral("producer")).toString() == producer;
        }
        if (isShown == false)
        {
            continue;
        }
        const QString id = row.Attachment.Id;
        QMenu* menu =
            inoutMenu.addMenu(QStringLiteral("Script %1 — %2").arg(id, DescribeRenderScriptState(row.Report.State)));
        menu->setObjectName(QStringLiteral("renderScriptMenu:") + id);
        menu->setToolTipsVisible(true);
        if (row.Action.isEmpty() == false)
        {
            QAction* repair = menu->addAction(row.Action == QStringLiteral("Rebind") ? QStringLiteral("Rebind...")
                                              : row.Action == QStringLiteral("ChooseSource")
                                                  ? QStringLiteral("Choose Another Source...")
                                                  : QStringLiteral("Go to Problem"));
            repair->setObjectName(QStringLiteral("renderScriptRepairAction"));
            repair->setToolTip(row.Report.Message);
            connect(repair, &QAction::triggered, this, [this, surfaceAddress, id]() { Repair(*surfaceAddress, id); });
        }
        QAction* run =
            menu->addAction(row.Report.IsRunning == true ? QStringLiteral("Cancel Run") : QStringLiteral("Run Now"));
        run->setObjectName(QStringLiteral("renderScriptRunAction"));
        run->setEnabled(row.IsInConfiguration);
        const bool isRunning = row.Report.IsRunning;
        connect(run, &QAction::triggered, this, [this, id, isRunning]() { isRunning == true ? Cancel(id) : Run(id); });
        QAction* bypass = menu->addAction(QStringLiteral("Bypass in This Session"));
        bypass->setObjectName(QStringLiteral("renderScriptBypassAction"));
        bypass->setCheckable(true);
        bypass->setChecked(mController.IsBypassed(id));
        connect(bypass, &QAction::triggered, this, [this, id](bool isBypassed) {
            mController.SetBypassed(id, isBypassed);
        });
        menu->addSeparator();
        QAction* code = menu->addAction(QStringLiteral("Edit Code"));
        code->setObjectName(QStringLiteral("renderScriptCodeAction"));
        connect(code, &QAction::triggered, this, [this, id]() { GoToCode(id); });
        QAction* edit = menu->addAction(QStringLiteral("Edit Trigger, Targets, Source and Builds..."));
        edit->setObjectName(QStringLiteral("renderScriptEditAction"));
        connect(edit, &QAction::triggered, this, [this, surfaceAddress, id]() { Edit(*surfaceAddress, id); });
        if (row.Action != QStringLiteral("Rebind") && row.Attachment.Ports.isEmpty() == false)
        {
            QAction* rebind = menu->addAction(QStringLiteral("Rebind..."));
            rebind->setObjectName(QStringLiteral("renderScriptRebindAction"));
            connect(rebind, &QAction::triggered, this, [this, surfaceAddress, id]() { Rebind(*surfaceAddress, id); });
        }
        QAction* remove = menu->addAction(QStringLiteral("Remove Script..."));
        remove->setObjectName(QStringLiteral("renderScriptRemoveAction"));
        connect(remove, &QAction::triggered, this, [this, surfaceAddress, id]() { Remove(*surfaceAddress, id); });
    }
}

RenderScriptDialog::RenderScriptDialog(RenderScriptActions& inoutActions,
                                       Purpose purpose,
                                       const RenderScriptAttachment& attachment,
                                       const QString& producer,
                                       const QString& port,
                                       QWidget* parentOrNull)
    : QDialog(parentOrNull), mActions(inoutActions), mPurpose(purpose), mAttachment(attachment),
      mWantedProducer(producer), mWantedPort(port), mForm(new QFormLayout), mStatus(new QLabel(this)),
      mEndpoint(new QComboBox(this)), mImplementation(new QComboBox(this)), mName(new QLineEdit(this)),
      mTrigger(new QComboBox(this)), mInterval(new QSpinBox(this)), mTargets(new QComboBox(this)),
      mBuilds(new QComboBox(this)), mFieldType(new QComboBox(this)), mCount(new QSpinBox(this)),
      mSummary(new QLabel(this)), mSetup(new QLabel(this)),
      mCopyStub(new QPushButton(QStringLiteral("Copy C++ Stub"), this)), mError(new QLabel(this)), mAccept(nullptr)
{
    setObjectName(QStringLiteral("renderScriptDialog"));
    setWindowTitle(purpose == Purpose::Add    ? QStringLiteral("Add Render Script")
                   : purpose == Purpose::Edit ? QStringLiteral("Edit Render Script — %1").arg(attachment.Id)
                                              : QStringLiteral("Rebind Render Script — %1").arg(attachment.Id));
    const QStringList endpoints = GetRenderScriptIdentity(attachment).Endpoints;
    mRebindPort = endpoints.contains(port) == true ? port : endpoints.value(0);
    mEndpoint->setObjectName(QStringLiteral("renderScriptEndpoint"));
    mImplementation->setObjectName(QStringLiteral("renderScriptImplementation"));
    mName->setObjectName(QStringLiteral("renderScriptName"));
    mName->setValidator(new QRegularExpressionValidator(
        QRegularExpression(
            QStringLiteral("[A-Za-z][A-Za-z0-9_-]{0,%1}").arg(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - 1)),
        mName));
    mTrigger->setObjectName(QStringLiteral("renderScriptTrigger"));
    mInterval->setObjectName(QStringLiteral("renderScriptInterval"));
    mInterval->setRange(static_cast<int32>(graphics::renderer::MIN_READBACK_INTERVAL),
                        static_cast<int32>(graphics::renderer::MAX_READBACK_INTERVAL));
    mInterval->setValue(DEFAULT_INTERVAL);
    mInterval->setPrefix(QStringLiteral("Every "));
    mInterval->setSuffix(QStringLiteral(" renders"));
    mTargets->setObjectName(QStringLiteral("renderScriptTargets"));
    mBuilds->setObjectName(QStringLiteral("renderScriptBuilds"));
    mBuilds->addItem(DescribeRenderScriptBuilds(false), false);
    mBuilds->addItem(DescribeRenderScriptBuilds(true), true);
    mBuilds->setCurrentIndex(attachment.IsDevelopment == true ? 1 : 0);
    mBuilds->setToolTip(QStringLiteral("A shipping build removes a development script, with the results and exports "
                                       "that only it reads."));
    mFieldType->setObjectName(QStringLiteral("renderScriptFieldType"));
    mFieldType->addItems({QStringLiteral("Float32"), QStringLiteral("UInt32"), QStringLiteral("Int32")});
    mCount->setObjectName(QStringLiteral("renderScriptCount"));
    mCount->setRange(1, MAX_RECORDS);
    mSummary->setObjectName(QStringLiteral("renderScriptSummary"));
    mSetup->setObjectName(QStringLiteral("renderScriptSetup"));
    mCopyStub->setObjectName(QStringLiteral("renderScriptCopyStub"));
    mError->setObjectName(QStringLiteral("renderScriptError"));
    mStatus->setObjectName(QStringLiteral("renderScriptStatus"));
    mError->setProperty("visualRole", QStringLiteral("error"));
    for (QLabel* label : {mStatus, mSummary, mSetup, mError})
    {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    }
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(mStatus);
    if (mPurpose != Purpose::Edit)
    {
        mForm->addRow(mPurpose == Purpose::Add ? QStringLiteral("Endpoint")
                                               : QStringLiteral("Bind %1 to").arg(mRebindPort),
                      mEndpoint);
    }
    if (mPurpose != Purpose::Rebind)
    {
        mForm->addRow(QStringLiteral("Implementation"), mImplementation);
    }
    if (mPurpose == Purpose::Add)
    {
        mForm->addRow(QStringLiteral("Name"), mName);
        mForm->addRow(QStringLiteral("Buffer field"), mFieldType);
        mForm->addRow(QStringLiteral("Records"), mCount);
    }
    if (mPurpose != Purpose::Rebind)
    {
        mForm->addRow(QStringLiteral("Trigger"), mTrigger);
        mForm->addRow(QStringLiteral("Interval"), mInterval);
        mForm->addRow(QStringLiteral("Runs for"), mTargets);
        mForm->addRow(QStringLiteral("Included in"), mBuilds);
    }
    for (QWidget* unused : std::initializer_list<
             QWidget*>{mEndpoint, mImplementation, mName, mFieldType, mCount, mTrigger, mInterval, mTargets, mBuilds})
    {
        if (mForm->indexOf(unused) < 0)
        {
            unused->hide();
        }
    }
    layout->addLayout(mForm);
    layout->addWidget(mSummary);
    layout->addWidget(mSetup);
    layout->addWidget(mCopyStub);
    layout->addWidget(mError);
    layout->addStretch();
    mCopyStub->hide();
    mError->hide();
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    mAccept = buttons->addButton(mPurpose == Purpose::Add    ? QStringLiteral("Add Script")
                                 : mPurpose == Purpose::Edit ? QStringLiteral("Apply")
                                                             : QStringLiteral("Rebind"),
                                 QDialogButtonBox::AcceptRole);
    mAccept->setObjectName(QStringLiteral("renderScriptAccept"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &RenderScriptDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(mEndpoint, &QComboBox::currentIndexChanged, this, &RenderScriptDialog::refreshChoices);
    connect(mImplementation, &QComboBox::currentIndexChanged, this, &RenderScriptDialog::refreshSummary);
    connect(mTrigger, &QComboBox::currentIndexChanged, this, &RenderScriptDialog::refreshSummary);
    connect(mCount, &QSpinBox::valueChanged, this, &RenderScriptDialog::refreshSummary);
    connect(mName, &QLineEdit::textEdited, this, [this]() { mIsNameEdited = true; });
    connect(mCopyStub, &QPushButton::clicked, this, [this]() {
        if (const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull(); candidateOrNull != nullptr)
        {
            QGuiApplication::clipboard()->setText(MakeNativeRenderScriptStub(getProposedId(), *candidateOrNull));
            mSetup->setText(QStringLiteral("The C++ stub is on the clipboard. ") + DescribeNativeRenderScriptSetup());
        }
    });
    connect(&mActions.GetController(), &RenderScriptController::Changed, this, &RenderScriptDialog::refreshEndpoints);
    resize(DIALOG_WIDTH, sizeHint().height());
    refreshEndpoints();
    if (mPurpose == Purpose::Edit)
    {
        refreshChoices();
    }
}

void RenderScriptDialog::showError(const QString& message)
{
    mError->setText(message);
    mError->setVisible(message.isEmpty() == false);
}

const RenderScriptCandidate* RenderScriptDialog::selectedCandidateOrNull() const
{
    const int32 index = mEndpoint->currentData().toInt();
    return mEndpoint->currentIndex() >= 0 && index >= 0 && index < mCandidates.size() ? &mCandidates.at(index)
                                                                                      : nullptr;
}

QString RenderScriptDialog::getImplementation() const
{
    return mImplementation->currentData().toString();
}

void RenderScriptDialog::refreshEndpoints()
{
    const RenderScriptController& controller = mActions.GetController();
    if (mPurpose == Purpose::Edit)
    {
        return;
    }
    if (controller.HasCandidates() == false)
    {
        mStatus->setText(controller.GetProblem().isEmpty() == false
                             ? controller.GetProblem()
                             : QStringLiteral("Checking which values and results this configuration offers…"));
        mStatus->show();
        mAccept->setEnabled(false);
        return;
    }
    if (mCandidates == controller.GetCandidates() && mEndpoint->count() > 0)
    {
        return;
    }
    const RenderScriptCandidate* previousOrNull = selectedCandidateOrNull();
    const QString previous = previousOrNull == nullptr ? QString() : previousOrNull->GetName();
    mCandidates = controller.GetCandidates();
    QJsonObject port;
    for (const QJsonValueConstRef value : mAttachment.Ports)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == mRebindPort)
        {
            port = value.toObject();
        }
    }
    const QSignalBlocker blocker(mEndpoint);
    mEndpoint->clear();
    int32 selected = -1;
    for (int32 index = 0; index < mCandidates.size(); ++index)
    {
        const RenderScriptCandidate& candidate = mCandidates.at(index);
        if (mPurpose == Purpose::Rebind && CanRebind(port, candidate) == false)
        {
            continue;
        }
        const QString reason =
            candidate.UnsupportedReason.isEmpty() == false ? candidate.UnsupportedReason : candidate.PreviewReason;
        mEndpoint->addItem(QStringLiteral("%1 %2 (%3)")
                               .arg(candidate.IsWrite == true ? QStringLiteral("Drive") : QStringLiteral("Read"),
                                    candidate.GetName(),
                                    candidate.Kind),
                           index);
        const int32 item = mEndpoint->count() - 1;
        mEndpoint->setItemData(item, candidate.Producer, PRODUCER_ROLE);
        if (candidate.UnsupportedReason.isEmpty() == false)
        {
            DisableLastItem(*mEndpoint);
        }
        if (reason.isEmpty() == false)
        {
            mEndpoint->setItemData(item, reason, Qt::ToolTipRole);
        }
        const bool isWanted = previous.isEmpty() == false
                                  ? candidate.GetName() == previous
                                  : candidate.Producer == mWantedProducer &&
                                        (mWantedPort.isEmpty() == true || candidate.Port == mWantedPort);
        if (candidate.UnsupportedReason.isEmpty() == true && (selected < 0 || isWanted == true) &&
            (isWanted == true || mWantedProducer.isEmpty() == true))
        {
            selected = isWanted == true && selected >= 0 &&
                               mEndpoint->itemData(selected, PRODUCER_ROLE).toString() == mWantedProducer
                           ? selected
                           : item;
        }
    }
    mEndpoint->setCurrentIndex(selected);
    mStatus->setText(
        mEndpoint->count() == 0
            ? QStringLiteral("This configuration has nothing a script can bind here. Add a ToneMap or "
                             "Accumulate node to drive a value, or a persistent Buffer or fixed-size RGBA8 "
                             "export to read a result.")
        : selected < 0 ? QStringLiteral("This node has nothing a script can bind. Choose another endpoint.")
                       : QString());
    mStatus->setVisible(mStatus->text().isEmpty() == false);
    refreshChoices();
}

void RenderScriptDialog::refreshChoices()
{
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    const RenderScriptContext& context = mActions.GetController().GetContext();
    const bool isBuffer = candidateOrNull != nullptr && candidateOrNull->Kind == QStringLiteral("Buffer");
    if (mPurpose == Purpose::Add)
    {
        mForm->setRowVisible(mFieldType, isBuffer);
        mForm->setRowVisible(mCount, isBuffer);
        if (isBuffer == true)
        {
            mCount->setMaximum(static_cast<int32>(
                qBound(int64{1}, candidateOrNull->Bytes / static_cast<int64>(sizeof(uint32)), int64{MAX_RECORDS})));
        }
    }
    const QString previousImplementation = getImplementation();
    const QString previousTrigger = mTrigger->currentData().toString();
    const QString previousTargets = mTargets->currentData().toString();
    const QSignalBlocker implementationBlocker(mImplementation);
    const QSignalBlocker triggerBlocker(mTrigger);
    mImplementation->clear();
    mTrigger->clear();
    mTargets->clear();
    QStringList cadences;
    if (candidateOrNull != nullptr)
    {
        cadences = candidateOrNull->Cadences;
        if (candidateOrNull->IsWrite == false)
        {
            cadences.append(EVERY);
        }
        for (const RenderScriptOperation& operation : GetRenderScriptOperations(*candidateOrNull))
        {
            mImplementation->addItem(QStringLiteral("New Luau callback: %1").arg(operation.Label),
                                     NEW_PREFIX + operation.Id);
            mImplementation->setItemData(mImplementation->count() - 1, operation.Description, Qt::ToolTipRole);
        }
    }
    if (mPurpose == Purpose::Edit)
    {
        cadences =
            mAttachment.IsReader() == true
                ? QStringList{QStringLiteral("OnDemand"),
                              QStringLiteral("AfterAccumulation"),
                              QStringLiteral("EveryRender"),
                              EVERY}
                : QStringList{QStringLiteral("BeforeRender"), QStringLiteral("HostFrame"), QStringLiteral("Activated")};
    }
    if (mPurpose == Purpose::Add && candidateOrNull != nullptr)
    {
        // A script binds several endpoints of one direction, so its callback can relate them.
        const QVector<RenderScriptRow> rows = mActions.GetController().GetRows();
        for (const RenderScriptRow& row : rows)
        {
            if (row.IsInConfiguration == true && row.Attachment.HasVariableBindings == false &&
                row.Attachment.IsReader() != candidateOrNull->IsWrite)
            {
                mImplementation->addItem(QStringLiteral("Add as endpoint %1 of %2")
                                             .arg(row.Attachment.Ports.size() + 1)
                                             .arg(row.Attachment.Id),
                                         JOIN_PREFIX + row.Attachment.Id);
            }
        }
    }
    QStringList sources = FindSources(context.ProjectRoot);
    if (mAttachment.Source.isEmpty() == false && sources.contains(mAttachment.Source) == false)
    {
        sources.prepend(mAttachment.Source);
    }
    for (const QString& source : sources)
    {
        mImplementation->addItem(QStringLiteral("File %1").arg(source), FILE_PREFIX + source);
    }
    if (mPurpose == Purpose::Add)
    {
        mImplementation->addItem(QStringLiteral("New C++ callback"), NATIVE);
    }
    for (const QString& cadence : cadences)
    {
        mTrigger->addItem(cadence == EVERY ? QStringLiteral("Every several renders")
                                           : DescribeRenderScriptTrigger(cadence),
                          cadence);
    }
    if (mPurpose == Purpose::Edit)
    {
        mTargets->addItem(mAttachment.IsForAllTargets == true
                              ? QStringLiteral("Every World and scene that can use this graph")
                          : mAttachment.Targets.size() == 1
                              ? DescribeGraphBindingScope(mAttachment.Targets.first())
                              : QStringLiteral("Its %1 Worlds and scenes").arg(mAttachment.Targets.size()),
                          KEEP_TARGETS);
    }
    if (context.Target.IsShared() == false && mAttachment.Targets.contains(context.Target) == false)
    {
        if (mPurpose == Purpose::Edit && mAttachment.IsForAllTargets == false)
        {
            mTargets->addItem(QStringLiteral("The above and %1").arg(DescribeGraphBindingScope(context.Target)),
                              ADD_TARGET);
        }
        mTargets->addItem(QStringLiteral("Only %1").arg(DescribeGraphBindingScope(context.Target)), THIS_TARGET);
    }
    if (mAttachment.IsForAllTargets == false)
    {
        mTargets->addItem(QStringLiteral("Every World and scene that can use this graph"), EVERY_TARGET);
    }
    const QString trigger =
        mAttachment.Ports.isEmpty() == true
            ? QString()
            : GetRenderScriptTrigger(mAttachment.Ports.first().toObject().value(QStringLiteral("cadence")));
    if (trigger.startsWith(EVERY_PREFIX) == true)
    {
        mInterval->setValue(trigger.mid(EVERY_PREFIX.size()).toInt());
    }
    const QString wantedTrigger = previousTrigger.isEmpty() == false         ? previousTrigger
                                  : trigger.startsWith(EVERY_PREFIX) == true ? EVERY
                                  : trigger.isEmpty() == false               ? trigger
                                                                             : QStringLiteral("BeforeRender");
    mTrigger->setCurrentIndex(qMax(0, mTrigger->findData(wantedTrigger)));
    const QString wantedImplementation = previousImplementation.isEmpty() == false || mPurpose == Purpose::Add
                                             ? previousImplementation
                                             : FILE_PREFIX + mAttachment.Source;
    mImplementation->setCurrentIndex(qMax(0, mImplementation->findData(wantedImplementation)));
    mTargets->setCurrentIndex(qMax(0, mTargets->findData(previousTargets)));
    refreshSummary();
}

QString RenderScriptDialog::getProposedId() const
{
    if (mIsNameEdited == true)
    {
        return mName->text();
    }
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    if (candidateOrNull == nullptr)
    {
        return {};
    }
    QStringList taken;
    QVector<RenderScriptAttachment> attachments;
    QString ignored;
    static_cast<void>(ParseRenderScripts(mActions.GetDocument().GetScripts(), attachments, ignored));
    for (const RenderScriptAttachment& attachment : attachments)
    {
        taken.append(attachment.Id);
    }
    const QDir folder(QDir(mActions.GetController().GetContext().ProjectRoot).filePath(SOURCE_FOLDER));
    for (const QString& file : folder.entryList(QDir::Files))
    {
        // A new callback never replaces a file.
        taken.append(file.section(QLatin1Char('.'), 0, 0));
    }
    return GetAvailableRenderScriptId(candidateOrNull->Producer.section(QLatin1Char('/'), -1) + QLatin1Char('_') +
                                          candidateOrNull->Port,
                                      taken);
}

void RenderScriptDialog::refreshSummary()
{
    showError({});
    const RenderScriptController& controller = mActions.GetController();
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    const QString implementation = getImplementation();
    const bool isJoin = implementation.startsWith(JOIN_PREFIX);
    const bool isNative = implementation == NATIVE;
    if (mPurpose != Purpose::Rebind)
    {
        // A joined script keeps its own name, trigger and targets.
        mForm->setRowVisible(mTrigger, isJoin == false && isNative == false);
        mForm->setRowVisible(mInterval, isJoin == false && isNative == false && mTrigger->currentData() == EVERY);
        mForm->setRowVisible(mTargets, isJoin == false && isNative == false);
        mForm->setRowVisible(mBuilds, isJoin == false && isNative == false);
    }
    if (mPurpose == Purpose::Add)
    {
        mForm->setRowVisible(mName, isJoin == false);
        if (mIsNameEdited == false)
        {
            mName->setText(getProposedId());
        }
    }
    QStringList summary;
    if (mPurpose == Purpose::Edit)
    {
        for (const QJsonValueConstRef port : mAttachment.Ports)
        {
            summary.append(QStringLiteral("%1 · %2 bytes")
                               .arg(DescribeRenderScriptPort(port.toObject()))
                               .arg(GetRenderScriptPortBytes(port.toObject())));
        }
    }
    else if (candidateOrNull != nullptr)
    {
        const int64 bytes = candidateOrNull->Kind == QStringLiteral("Buffer")
                                ? static_cast<int64>(sizeof(uint32)) * mCount->value()
                                : candidateOrNull->Bytes;
        summary.append(
            candidateOrNull->IsWrite == true
                ? QStringLiteral(
                      "Writes %1 bytes per run. The authored value %2 returns when the script is bypassed or "
                      "removed.")
                      .arg(bytes)
                      .arg(candidateOrNull->Authored.toDouble())
                : QStringLiteral("Copies %1 bytes from the GPU per run, after the render completes.").arg(bytes));
        if (candidateOrNull->PreviewReason.isEmpty() == false)
        {
            summary.append(candidateOrNull->PreviewReason);
        }
    }
    mSummary->setText(summary.join(QLatin1Char('\n')));
    mSummary->setVisible(summary.isEmpty() == false);
    mCopyStub->setVisible(isNative);
    const QStringList commands = controller.GetSetupCommands();
    mSetup->setText(isNative == true ? DescribeNativeRenderScriptSetup()
                    : commands.isEmpty() == true
                        ? QString()
                        : QStringLiteral("You can add the script now, but it cannot run yet. %1\n%2")
                              .arg(controller.GetSetupMessage(), commands.join(QLatin1Char('\n'))));
    mSetup->setVisible(mSetup->text().isEmpty() == false);
    mAccept->setEnabled(isNative == false && (mPurpose == Purpose::Edit || candidateOrNull != nullptr));
}

bool RenderScriptDialog::readTargets(RenderScriptAttachment& inoutAttachment, QString& outError) const
{
    const QString choice = mTargets->currentData().toString();
    const GraphBindingScope& target = mActions.GetController().GetContext().Target;
    if (choice == EVERY_TARGET)
    {
        inoutAttachment.IsForAllTargets = true;
        inoutAttachment.Targets.clear();
    }
    else if (choice == THIS_TARGET)
    {
        inoutAttachment.IsForAllTargets = false;
        inoutAttachment.Targets = {target};
    }
    else if (choice == ADD_TARGET)
    {
        inoutAttachment.Targets.append(target);
    }
    if (inoutAttachment.IsForAllTargets == false && inoutAttachment.Targets.isEmpty() == true)
    {
        outError = QStringLiteral("Open a World or scene, or choose every World and scene that can use this graph.");
        return false;
    }
    return true;
}

bool RenderScriptDialog::commitAdd(QString& outError)
{
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    if (candidateOrNull == nullptr)
    {
        outError = QStringLiteral("Choose an endpoint first.");
        return false;
    }
    const RenderScriptContext& context = mActions.GetController().GetContext();
    const QString implementation = getImplementation();
    const QVector<RenderScriptRow> rows = mActions.GetController().GetRows();
    RenderScriptAttachment attachment;
    QString trigger = mTrigger->currentData().toString();
    if (trigger == EVERY)
    {
        trigger = EVERY_PREFIX + QString::number(mInterval->value());
    }
    const bool isJoin = implementation.startsWith(JOIN_PREFIX);
    if (isJoin == true)
    {
        for (const RenderScriptRow& row : rows)
        {
            attachment = row.Attachment.Id == implementation.mid(JOIN_PREFIX.size()) ? row.Attachment : attachment;
        }
        if (attachment.Ports.isEmpty() == true)
        {
            outError = QStringLiteral("That script is no longer in the project. Choose another implementation.");
            return false;
        }
        trigger = GetRenderScriptTrigger(attachment.Ports.first().toObject().value(QStringLiteral("cadence")));
    }
    else
    {
        if (mName->hasAcceptableInput() == false)
        {
            outError = QStringLiteral("Name the script with a letter followed by letters, digits, - or _.");
            return false;
        }
        attachment.Id = mName->text();
        attachment.Graph = context.Graph;
        attachment.Root = context.Root;
        attachment.Configuration = context.Configuration;
        attachment.IsDevelopment = mBuilds->currentData().toBool();
        if (readTargets(attachment, outError) == false)
        {
            return false;
        }
    }
    for (const RenderScriptRow& row : rows)
    {
        for (const QJsonValueConstRef value : row.Attachment.Ports)
        {
            const QJsonObject port = value.toObject();
            if (candidateOrNull->IsWrite == true && row.IsInConfiguration == true &&
                port.value(QStringLiteral("access")).toString() == QStringLiteral("Write") &&
                port.value(QStringLiteral("producer")).toString() == candidateOrNull->Producer &&
                port.value(QStringLiteral("port")).toString() == candidateOrNull->Port &&
                DoTargetsOverlap(row.Attachment, attachment) == true)
            {
                outError = QStringLiteral("%1 already drives %2 for this World. Edit that script, or limit the two to "
                                          "different Worlds.")
                               .arg(row.Attachment.Id, candidateOrNull->GetName());
                return false;
            }
        }
    }
    RenderGraphSnapshot candidate = mActions.GetDocument().CaptureRecoverySnapshot(RenderGraphSource::Draft);
    const QString rootGraph = mActions.GetDocument().GetRootGraph();
    const QJsonArray declared = GetRenderScriptEndpoints(candidate, rootGraph, context.Configuration);
    QJsonObject port = MakeRenderScriptPort(*candidateOrNull,
                                            GetAvailableRenderScriptId(candidateOrNull->Port, GetIds(declared)),
                                            trigger,
                                            mFieldType->currentText(),
                                            mCount->value());
    for (const QJsonValueConstRef endpoint : declared)
    {
        // Scripts share an endpoint that already grants exactly this.
        if (AreEquivalent(endpoint.toObject(), port) == true)
        {
            port = endpoint.toObject();
        }
    }
    attachment.Ports.append(port);
    if (isJoin == true)
    {
        return ReplaceRenderScript(candidate, rootGraph, attachment.Id, attachment, outError) == true &&
               mActions.Commit(candidate, "Add Render Script Endpoint", attachment.Id, outError) == true;
    }
    QByteArray source;
    if (implementation.startsWith(NEW_PREFIX) == true)
    {
        attachment.Source = SOURCE_FOLDER + QLatin1Char('/') + attachment.Id + GetRenderScriptSuffix();
        source = MakeRenderScriptSource(implementation.mid(NEW_PREFIX.size()), *candidateOrNull);
        if (QFileInfo::exists(QDir(context.ProjectRoot).filePath(attachment.Source)) == true)
        {
            outError = QStringLiteral("%1 already exists. Choose it under Implementation, or use another name.")
                           .arg(attachment.Source);
            return false;
        }
    }
    else
    {
        attachment.Source = implementation.mid(FILE_PREFIX.size());
    }
    return AddRenderScript(candidate, rootGraph, attachment, source, outError) == true &&
           mActions.Commit(candidate, "Add Render Script", attachment.Id, outError) == true;
}

bool RenderScriptDialog::commitEdit(QString& outError)
{
    RenderScriptAttachment attachment = mAttachment;
    QString trigger = mTrigger->currentData().toString();
    if (trigger == EVERY)
    {
        trigger = EVERY_PREFIX + QString::number(mInterval->value());
    }
    attachment.Source = getImplementation().mid(FILE_PREFIX.size());
    attachment.IsDevelopment = mBuilds->currentData().toBool();
    if (readTargets(attachment, outError) == false)
    {
        return false;
    }
    for (qsizetype index = 0; index < attachment.Ports.size(); ++index)
    {
        QJsonObject port = attachment.Ports.at(index).toObject();
        port.insert(QStringLiteral("cadence"), MakeRenderScriptCadence(trigger));
        attachment.Ports.replace(index, port);
    }
    RenderGraphSnapshot candidate = mActions.GetDocument().CaptureRecoverySnapshot(RenderGraphSource::Draft);
    return ReplaceRenderScript(candidate, mActions.GetDocument().GetRootGraph(), attachment.Id, attachment, outError) ==
               true &&
           mActions.Commit(candidate, "Edit Render Script", attachment.Id, outError) == true;
}

bool RenderScriptDialog::commitRebind(QString& outError)
{
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    if (candidateOrNull == nullptr)
    {
        outError = QStringLiteral("Choose an endpoint first.");
        return false;
    }
    RenderGraphSnapshot candidate = mActions.GetDocument().CaptureRecoverySnapshot(RenderGraphSource::Draft);
    for (const QJsonValueConstRef value : mAttachment.Ports)
    {
        QJsonObject port = value.toObject();
        if (port.value(QStringLiteral("id")).toString() != mRebindPort)
        {
            continue;
        }
        port.insert(QStringLiteral("producer"), candidateOrNull->Producer);
        port.insert(QStringLiteral("port"), candidateOrNull->Port);
        port.insert(QStringLiteral("version"), static_cast<int32>(candidateOrNull->Version));
        if (candidateOrNull->Kind != QStringLiteral("Input"))
        {
            port.insert(QStringLiteral("resource"), candidateOrNull->Resource);
        }
        if (candidateOrNull->Kind == QStringLiteral("Export"))
        {
            port.insert(QStringLiteral("layout"), candidateOrNull->Layout);
        }
        return RebindRenderScriptEndpoint(candidate,
                                          mActions.GetDocument().GetRootGraph(),
                                          mAttachment,
                                          port,
                                          outError) == true &&
               mActions.Commit(candidate, "Rebind Render Script", mAttachment.Id, outError) == true;
    }
    outError = QStringLiteral("The script has no endpoint %1 any more. Close this and try again.").arg(mRebindPort);
    return false;
}

void RenderScriptDialog::accept()
{
    QString error;
    const bool isAccepted = mPurpose == Purpose::Add    ? commitAdd(error)
                            : mPurpose == Purpose::Edit ? commitEdit(error)
                                                        : commitRebind(error);
    if (isAccepted == false)
    {
        showError(error);
        return;
    }
    QDialog::accept();
}
} // namespace ludus::editor
