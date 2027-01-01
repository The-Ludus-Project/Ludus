#include "internal/play_on_device_dialog.h"

#include "internal/world_document.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
constexpr int DIALOG_MINIMUM_WIDTH = 680;
constexpr int DIAGNOSTICS_MAXIMUM_HEIGHT = 110;
constexpr int SHORT_IDENTITY_LENGTH = 12;

QString ShortIdentity(const QString& identity)
{
    return identity.size() > SHORT_IDENTITY_LENGTH ? identity.left(SHORT_IDENTITY_LENGTH) : identity;
}
} // namespace

PlayOnDeviceDialog::PlayOnDeviceDialog(QWidget* parentOrNull) : QDialog(parentOrNull), mJob(new PlayOnDeviceJob(this))
{
    setObjectName(QStringLiteral("playOnDeviceDialog"));
    setWindowTitle(QStringLiteral("Play on Device"));
    setMinimumWidth(DIALOG_MINIMUM_WIDTH);
    setModal(false);

    buildInterface();

    connect(mJob, &PlayOnDeviceJob::DevicesListed, this, &PlayOnDeviceDialog::handleDevicesListed);
    connect(mJob, &PlayOnDeviceJob::StageChanged, this, &PlayOnDeviceDialog::handleStageChanged);
    connect(mJob, &PlayOnDeviceJob::Finished, this, &PlayOnDeviceDialog::handleJobFinished);

    showPlatformFields();
    updateSummary();
    updateNoticeAndButtons();
}

PlayOnDeviceDialog::~PlayOnDeviceDialog() = default;

void PlayOnDeviceDialog::buildInterface()
{
    QVBoxLayout* root = new QVBoxLayout(this);

    QGroupBox* summaryGroup = new QGroupBox(QStringLiteral("Demo Summary (Current Viewport)"), this);
    QFormLayout* summaryLayout = new QFormLayout(summaryGroup);
    mDeviceSummary = new QLabel(summaryGroup);
    mDeviceSummary->setObjectName(QStringLiteral("playOnDevice.summary.device"));
    mDeviceSummary->setWordWrap(true);
    mDeviceSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mWorldSummary = new QLabel(summaryGroup);
    mWorldSummary->setObjectName(QStringLiteral("playOnDevice.summary.world"));
    mWorldSummary->setWordWrap(true);
    mWorldSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mCameraSummary = new QLabel(summaryGroup);
    mCameraSummary->setObjectName(QStringLiteral("playOnDevice.summary.camera"));
    mCameraSummary->setWordWrap(true);
    mCameraSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mGraphSummary = new QLabel(summaryGroup);
    mGraphSummary->setObjectName(QStringLiteral("playOnDevice.summary.graph"));
    mGraphSummary->setWordWrap(true);
    mGraphSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mRevisionSummary = new QLabel(summaryGroup);
    mRevisionSummary->setObjectName(QStringLiteral("playOnDevice.summary.revision"));
    mRevisionSummary->setWordWrap(true);
    mRevisionSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mLastVerifiedSummary = new QLabel(summaryGroup);
    mLastVerifiedSummary->setObjectName(QStringLiteral("playOnDevice.summary.lastVerified"));
    mLastVerifiedSummary->setWordWrap(true);
    mLastVerifiedSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);

    summaryLayout->addRow(QStringLiteral("Device:"), mDeviceSummary);
    summaryLayout->addRow(QStringLiteral("World:"), mWorldSummary);
    summaryLayout->addRow(QStringLiteral("Camera:"), mCameraSummary);
    summaryLayout->addRow(QStringLiteral("Graph / Mode:"), mGraphSummary);
    summaryLayout->addRow(QStringLiteral("Revision:"), mRevisionSummary);
    summaryLayout->addRow(QStringLiteral("Last verified:"), mLastVerifiedSummary);
    root->addWidget(summaryGroup);

    QGroupBox* setupGroup = new QGroupBox(QStringLiteral("Local Device Setup (stored only on this computer)"), this);
    QFormLayout* setupLayout = new QFormLayout(setupGroup);
    mSetupLayout = setupLayout;

    QHBoxLayout* deviceRow = new QHBoxLayout();
    mDeviceCombo = new QComboBox(setupGroup);
    mDeviceCombo->setObjectName(QStringLiteral("playOnDevice.device"));
    mDeviceCombo->setAccessibleName(QStringLiteral("Target device"));
    mDeviceCombo->setEditable(true);
    mDeviceCombo->lineEdit()->setPlaceholderText(QStringLiteral("Select a connected iPad or Android device…"));
    mRefreshDevicesButton = new QPushButton(QStringLiteral("Refresh Devices"), setupGroup);
    mRefreshDevicesButton->setObjectName(QStringLiteral("playOnDevice.refreshDevices"));
    deviceRow->addWidget(mDeviceCombo, 1);
    deviceRow->addWidget(mRefreshDevicesButton);
    setupLayout->addRow(QStringLiteral("Target:"), deviceRow);

    QHBoxLayout* playerRow = new QHBoxLayout();
    mPlayerAppEdit = new QLineEdit(setupGroup);
    mPlayerAppEdit->setObjectName(QStringLiteral("playOnDevice.playerApp"));
    mPlayerAppEdit->setAccessibleName(QStringLiteral("Device player app"));
    mPlayerAppEdit->setPlaceholderText(QStringLiteral("ludus_device_player.app"));
    mBrowsePlayerButton = new QPushButton(QStringLiteral("Browse…"), setupGroup);
    mBrowsePlayerButton->setObjectName(QStringLiteral("playOnDevice.browsePlayer"));
    playerRow->addWidget(mPlayerAppEdit, 1);
    playerRow->addWidget(mBrowsePlayerButton);
    setupLayout->addRow(QStringLiteral("Player app:"), playerRow);

    QHBoxLayout* profileRow = new QHBoxLayout();
    mProfileEdit = new QLineEdit(setupGroup);
    mProfileEdit->setObjectName(QStringLiteral("playOnDevice.profile"));
    mProfileEdit->setAccessibleName(QStringLiteral("Development provisioning profile"));
    mProfileEdit->setPlaceholderText(QStringLiteral("Local iOS development .mobileprovision"));
    mBrowseProfileButton = new QPushButton(QStringLiteral("Browse…"), setupGroup);
    mBrowseProfileButton->setObjectName(QStringLiteral("playOnDevice.browseProfile"));
    profileRow->addWidget(mProfileEdit, 1);
    profileRow->addWidget(mBrowseProfileButton);
    mProfileRow = setupLayout->rowCount();
    setupLayout->addRow(QStringLiteral("Profile:"), profileRow);

    mBundleIdEdit = new QLineEdit(setupGroup);
    mBundleIdEdit->setObjectName(QStringLiteral("playOnDevice.bundleId"));
    mBundleIdEdit->setAccessibleName(QStringLiteral("Optional bundle identifier override"));
    mBundleIdEdit->setPlaceholderText(QStringLiteral("Optional (defaults to profile's exact bundle ID)"));
    mBundleIdRow = setupLayout->rowCount();
    setupLayout->addRow(QStringLiteral("Bundle ID:"), mBundleIdEdit);

    QHBoxLayout* outputRow = new QHBoxLayout();
    mOutputDirectoryEdit = new QLineEdit(setupGroup);
    mOutputDirectoryEdit->setObjectName(QStringLiteral("playOnDevice.outputDirectory"));
    mOutputDirectoryEdit->setAccessibleName(QStringLiteral("Demo output folder"));
    mOutputDirectoryEdit->setPlaceholderText(QStringLiteral("<project>/out/play-on-device"));
    mBrowseOutputButton = new QPushButton(QStringLiteral("Browse…"), setupGroup);
    mBrowseOutputButton->setObjectName(QStringLiteral("playOnDevice.browseOutput"));
    outputRow->addWidget(mOutputDirectoryEdit, 1);
    outputRow->addWidget(mBrowseOutputButton);
    setupLayout->addRow(QStringLiteral("Output folder:"), outputRow);

    mSigningNote = new QLabel(setupGroup);
    mSigningNote->setObjectName(QStringLiteral("playOnDevice.signingNote"));
    mSigningNote->setWordWrap(true);
    setupLayout->addRow(mSigningNote);
    root->addWidget(setupGroup);

    QHBoxLayout* noticeRow = new QHBoxLayout();
    mNoticeLabel = new QLabel(this);
    mNoticeLabel->setObjectName(QStringLiteral("playOnDevice.notice"));
    mNoticeLabel->setWordWrap(true);
    mNoticeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mBuildAndPreviewButton = new QPushButton(QStringLiteral("Build & Preview"), this);
    mBuildAndPreviewButton->setObjectName(QStringLiteral("playOnDevice.buildAndPreview"));
    mBuildAndPreviewButton->hide();
    noticeRow->addWidget(mNoticeLabel, 1);
    noticeRow->addWidget(mBuildAndPreviewButton);
    root->addLayout(noticeRow);

    QGroupBox* statusGroup = new QGroupBox(QStringLiteral("Status"), this);
    QVBoxLayout* statusLayout = new QVBoxLayout(statusGroup);
    mStatusHeading = new QLabel(QStringLiteral("Ready to prepare and deploy"), statusGroup);
    mStatusHeading->setObjectName(QStringLiteral("playOnDevice.statusHeading"));
    mStatusHeading->setWordWrap(true);
    mStatusDetail =
        new QLabel(QStringLiteral("Choose a connected device and deploy the current viewport view."), statusGroup);
    mStatusDetail->setObjectName(QStringLiteral("playOnDevice.statusDetail"));
    mStatusDetail->setWordWrap(true);
    mStatusDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mProgressBar = new QProgressBar(statusGroup);
    mProgressBar->setObjectName(QStringLiteral("playOnDevice.progress"));
    mProgressBar->setRange(0, 0);
    mProgressBar->hide();
    mDiagnosticsView = new QPlainTextEdit(statusGroup);
    mDiagnosticsView->setObjectName(QStringLiteral("playOnDevice.diagnostics"));
    mDiagnosticsView->setReadOnly(true);
    mDiagnosticsView->setMaximumHeight(DIAGNOSTICS_MAXIMUM_HEIGHT);
    mDiagnosticsView->setPlaceholderText(QStringLiteral("Stage results and diagnostics appear here."));
    mCopyDiagnosticsButton = new QPushButton(QStringLiteral("Copy Diagnostics"), statusGroup);
    mCopyDiagnosticsButton->setObjectName(QStringLiteral("playOnDevice.copyDiagnostics"));
    QHBoxLayout* copyRow = new QHBoxLayout();
    copyRow->addStretch(1);
    copyRow->addWidget(mCopyDiagnosticsButton);
    statusLayout->addWidget(mStatusHeading);
    statusLayout->addWidget(mStatusDetail);
    statusLayout->addWidget(mProgressBar);
    statusLayout->addWidget(mDiagnosticsView);
    statusLayout->addLayout(copyRow);
    root->addWidget(statusGroup);

    QHBoxLayout* buttonsRow = new QHBoxLayout();
    mRefreshSummaryButton = new QPushButton(QStringLiteral("Refresh Summary"), this);
    mRefreshSummaryButton->setObjectName(QStringLiteral("playOnDevice.refreshSummary"));
    mReinstallButton = new QPushButton(QStringLiteral("Reinstall Previous Demo"), this);
    mReinstallButton->setObjectName(QStringLiteral("playOnDevice.reinstall"));
    mCancelButton = new QPushButton(QStringLiteral("Cancel"), this);
    mCancelButton->setObjectName(QStringLiteral("playOnDevice.cancel"));
    mDeployButton = new QPushButton(QStringLiteral("Deploy to Device"), this);
    mDeployButton->setObjectName(QStringLiteral("playOnDevice.deploy"));
    mDeployButton->setDefault(true);
    mCloseButton = new QPushButton(QStringLiteral("Close"), this);
    mCloseButton->setObjectName(QStringLiteral("playOnDevice.close"));

    buttonsRow->addWidget(mRefreshSummaryButton);
    buttonsRow->addWidget(mReinstallButton);
    buttonsRow->addStretch(1);
    buttonsRow->addWidget(mCancelButton);
    buttonsRow->addWidget(mDeployButton);
    buttonsRow->addWidget(mCloseButton);
    root->addLayout(buttonsRow);

    setTabOrder(mDeviceCombo, mRefreshDevicesButton);
    setTabOrder(mRefreshDevicesButton, mPlayerAppEdit);
    setTabOrder(mPlayerAppEdit, mBrowsePlayerButton);
    setTabOrder(mBrowsePlayerButton, mProfileEdit);
    setTabOrder(mProfileEdit, mBrowseProfileButton);
    setTabOrder(mBrowseProfileButton, mBundleIdEdit);
    setTabOrder(mBundleIdEdit, mOutputDirectoryEdit);
    setTabOrder(mOutputDirectoryEdit, mBrowseOutputButton);
    setTabOrder(mBrowseOutputButton, mBuildAndPreviewButton);
    setTabOrder(mBuildAndPreviewButton, mRefreshSummaryButton);
    setTabOrder(mRefreshSummaryButton, mReinstallButton);
    setTabOrder(mReinstallButton, mCancelButton);
    setTabOrder(mCancelButton, mDeployButton);
    setTabOrder(mDeployButton, mCloseButton);

    connect(mRefreshDevicesButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::RefreshDevices);
    connect(mBrowsePlayerButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::browsePlayerApp);
    connect(mBrowseProfileButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::browseProfile);
    connect(mBrowseOutputButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::browseOutputDirectory);
    connect(mCopyDiagnosticsButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::copyDiagnostics);
    connect(mBuildAndPreviewButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::BuildAndPreviewRequested);
    connect(mRefreshSummaryButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::RefreshSnapshotRequested);
    connect(mReinstallButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::ReinstallRequested);
    connect(mCancelButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::CancelActiveJob);
    connect(mDeployButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::DeployRequested);
    connect(mCloseButton, &QPushButton::clicked, this, &PlayOnDeviceDialog::reject);

    connect(mDeviceCombo, &QComboBox::currentTextChanged, this, [this](const QString&) {
        if (mIsUpdatingControls == false)
        {
            mSettings.DeviceHandle = selectedDeviceHandle();
            showPlatformFields();
            emitSettingsChanged();
            updateSummary();
            updateNoticeAndButtons();
        }
    });
    connect(mPlayerAppEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (mIsUpdatingControls == false)
        {
            (isAndroidSelected() == true ? mSettings.AndroidPlayerPath : mSettings.PlayerAppPath) = text.trimmed();
            emitSettingsChanged();
            updateNoticeAndButtons();
        }
    });
    connect(mProfileEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (mIsUpdatingControls == false)
        {
            mSettings.ProfilePath = text.trimmed();
            emitSettingsChanged();
            updateNoticeAndButtons();
        }
    });
    connect(mBundleIdEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (mIsUpdatingControls == false)
        {
            mSettings.BundleId = text.trimmed();
            emitSettingsChanged();
        }
    });
    connect(mOutputDirectoryEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (mIsUpdatingControls == false)
        {
            mSettings.OutputDirectory = text.trimmed();
            emitSettingsChanged();
            updateNoticeAndButtons();
        }
    });
}

void PlayOnDeviceDialog::SetSnapshot(const PlayOnDeviceSnapshot& snapshot)
{
    if (mJob->IsActive() == true)
    {
        return;
    }
    mSnapshot = snapshot;
    const QString outputDirectory = mSettings.OutputDirectory.isEmpty() == false
                                        ? mSettings.OutputDirectory
                                        : (mSnapshot.OutputDirectory.isEmpty() == false
                                               ? mSnapshot.OutputDirectory
                                               : GetDefaultPlayOnDeviceOutputDirectory(mSnapshot.ProjectRoot));
    if (outputDirectory.isEmpty() == false &&
        QFileInfo::exists(QDir(outputDirectory).filePath(QStringLiteral("current.json"))) == true)
    {
        mCanReinstall = true;
    }
    updateSummary();
    updateNoticeAndButtons();
}

void PlayOnDeviceDialog::SetSettings(const PlayOnDeviceSettings& settings)
{
    mIsUpdatingControls = true;
    mSettings = settings;
    selectDeviceInCombo(mSettings.DeviceHandle);
    showPlatformFields();
    mProfileEdit->setText(mSettings.ProfilePath);
    mBundleIdEdit->setText(mSettings.BundleId);
    mOutputDirectoryEdit->setText(mSettings.OutputDirectory);
    mIsUpdatingControls = false;
    if (mSettings.LastDemoIdentity.isEmpty() == false)
    {
        mCanReinstall = true;
    }
    updateSummary();
    updateNoticeAndButtons();
}

bool PlayOnDeviceDialog::isAndroidSelected() const
{
    return mSettings.GetPlatform() == PlayOnDevicePlatform::Android;
}

/// Show the selected platform's player and signing inputs. Both platforms' choices stay stored.
void PlayOnDeviceDialog::showPlatformFields()
{
    const bool isAndroid = isAndroidSelected();
    const QSignalBlocker blocker(mPlayerAppEdit);
    mPlayerAppEdit->setText(mSettings.GetPlayerPath());
    mPlayerAppEdit->setPlaceholderText(isAndroid == true ? QStringLiteral("ludus-device-player-debug.apk")
                                                         : QStringLiteral("ludus_device_player.app"));
    mSetupLayout->setRowVisible(mProfileRow, isAndroid == false);
    mSetupLayout->setRowVisible(mBundleIdRow, isAndroid == false);
    const QString signing =
        isAndroid == true
            ? QStringLiteral(
                  "Your Android debug key signs the demo. An app signed with another key is never replaced or "
                  "removed.")
            : QStringLiteral(
                  "Development signing expires on Apple's schedule; reconnect the iPad to re-sign and update.");
    mSigningNote->setText(
        signing + QStringLiteral(" These choices never modify ludus.start.json, authored files or undo history."));
}

PlayOnDeviceSettings PlayOnDeviceDialog::GetSettings() const
{
    return mSettings;
}

void PlayOnDeviceDialog::RefreshDevices()
{
    if (mJob->IsActive() == true)
    {
        return;
    }
    const bool isStarted = mJob->StartListDevices(mSnapshot.PythonPath,
                                                  mSnapshot.ToolingRoot,
                                                  mSnapshot.DeployScriptPath,
                                                  mSnapshot.DeployStateDirectory);
    if (isStarted == true)
    {
        mProgressBar->show();
        updateNoticeAndButtons();
    }
}

bool PlayOnDeviceDialog::StartDeploy(const WorldDocument& appliedWorld)
{
    if (mJob->IsActive() == true)
    {
        return false;
    }
    QString problem;
    if (mSnapshot.CanStartDeploy(mSettings, problem) == false)
    {
        mStatusHeading->setText(QStringLiteral("Cannot deploy yet"));
        mStatusDetail->setText(problem);
        updateNoticeAndButtons();
        return false;
    }
    mDiagnosticsView->clear();
    const bool isStarted = mJob->StartDeploy(mSnapshot, appliedWorld, mSettings);
    if (isStarted == true)
    {
        mProgressBar->show();
    }
    updateNoticeAndButtons();
    return isStarted;
}

bool PlayOnDeviceDialog::StartReinstall()
{
    if (mJob->IsActive() == true)
    {
        return false;
    }
    mDiagnosticsView->clear();
    const bool isStarted = mJob->StartReinstall(mSnapshot, mSettings);
    if (isStarted == true)
    {
        mProgressBar->show();
    }
    updateNoticeAndButtons();
    return isStarted;
}

void PlayOnDeviceDialog::CancelActiveJob()
{
    if (mJob->IsActive() == true)
    {
        mJob->Cancel();
        mCancelButton->setEnabled(false);
    }
}

QString PlayOnDeviceDialog::GetStatusHeading() const
{
    return mStatusHeading->text();
}

QString PlayOnDeviceDialog::GetNoticeText() const
{
    return mNoticeLabel->text();
}

QString PlayOnDeviceDialog::GetWorldSummary() const
{
    return mWorldSummary->text();
}

QString PlayOnDeviceDialog::GetCameraSummary() const
{
    return mCameraSummary->text();
}

QString PlayOnDeviceDialog::GetGraphSummary() const
{
    return mGraphSummary->text();
}

QString PlayOnDeviceDialog::GetRevisionSummary() const
{
    return mRevisionSummary->text();
}

QString PlayOnDeviceDialog::GetDeviceSummary() const
{
    return mDeviceSummary->text();
}

void PlayOnDeviceDialog::reject()
{
    if (mJob->IsActive() == true)
    {
        CancelActiveJob();
        return;
    }
    QDialog::reject();
}

void PlayOnDeviceDialog::updateSummary()
{
    QString deviceText;
    const QString handle = mSettings.DeviceHandle.trimmed();
    if (handle.isEmpty() == true)
    {
        deviceText = QStringLiteral("None selected (choose a connected iPad or Android device)");
    }
    else
    {
        deviceText = handle;
        for (const PlayOnDeviceDevice& device : mDevices)
        {
            if (device.Handle == handle)
            {
                deviceText = device.DescribeDisplay();
                break;
            }
        }
    }
    mDeviceSummary->setText(deviceText);

    QString worldText =
        mSnapshot.RelativeWorld.isEmpty() == false ? mSnapshot.RelativeWorld : QStringLiteral("No saved World open");
    QStringList worldFlags;
    if (mSnapshot.HasWorldDiffersFromStart() == true)
    {
        worldFlags.append(QStringLiteral("differs from Starting World (%1)").arg(mSnapshot.StartingWorld));
    }
    if (mSnapshot.HasUnsavedAppliedEdits == true)
    {
        worldFlags.append(QStringLiteral("unsaved applied edits included"));
    }
    if (mSnapshot.HasUnappliedEdits == true)
    {
        worldFlags.append(QStringLiteral("%1 unapplied edit(s)").arg(mSnapshot.UnappliedEditCount));
    }
    if (worldFlags.isEmpty() == false)
    {
        worldText += QStringLiteral(" · ") + worldFlags.join(QStringLiteral(" · "));
    }
    mWorldSummary->setText(worldText);

    mCameraSummary->setText(mSnapshot.DescribeCamera());

    QString graphText;
    if (mSnapshot.Graph.IsLoaded == false)
    {
        graphText = QStringLiteral("No render graph open");
    }
    else if (mSnapshot.Graph.IsBuiltIn == true)
    {
        graphText = QStringLiteral("Engine Raster (built-in — select a project-owned raster graph)");
    }
    else
    {
        graphText = mSnapshot.Graph.GraphManifestPath.isEmpty() == false ? mSnapshot.Graph.GraphManifestPath
                                                                         : mSnapshot.Graph.RootGraphPath;
        if (mSnapshot.Graph.Configuration.isEmpty() == false)
        {
            graphText += QStringLiteral("#%1").arg(mSnapshot.Graph.Configuration);
        }
        if (mSnapshot.Graph.SettingsSummary.isEmpty() == false)
        {
            graphText += QStringLiteral(" · ") + mSnapshot.Graph.SettingsSummary;
        }
    }
    mGraphSummary->setText(graphText);
    mRevisionSummary->setText(mSnapshot.DescribeRevision());

    if (mSettings.LastDemoIdentity.isEmpty() == false)
    {
        mLastVerifiedSummary->setText(QStringLiteral("%1 · %2 · %3#%4 · %5")
                                          .arg(ShortIdentity(mSettings.LastDemoIdentity),
                                               mSettings.LastDemoWorld,
                                               mSettings.LastDemoGraph,
                                               mSettings.LastDemoConfiguration,
                                               mSettings.LastVerifiedAt));
    }
    else
    {
        mLastVerifiedSummary->setText(QStringLiteral("None yet"));
    }
}

void PlayOnDeviceDialog::updateNoticeAndButtons()
{
    const bool isActive = mJob->IsActive();
    QString problem;
    const bool canDeploy = mSnapshot.CanStartDeploy(mSettings, problem);
    mNoticeLabel->setText(problem);
    mNoticeLabel->setVisible(problem.isEmpty() == false);
    mBuildAndPreviewButton->setVisible(isActive == false && mSnapshot.CanOfferBuildAndPreview() == true);

    mDeviceCombo->setEnabled(isActive == false);
    mRefreshDevicesButton->setEnabled(isActive == false);
    mPlayerAppEdit->setEnabled(isActive == false);
    mBrowsePlayerButton->setEnabled(isActive == false);
    mProfileEdit->setEnabled(isActive == false);
    mBrowseProfileButton->setEnabled(isActive == false);
    mBundleIdEdit->setEnabled(isActive == false);
    mOutputDirectoryEdit->setEnabled(isActive == false);
    mBrowseOutputButton->setEnabled(isActive == false);
    mRefreshSummaryButton->setEnabled(isActive == false);
    mDeployButton->setEnabled(isActive == false && canDeploy == true);
    mReinstallButton->setEnabled(isActive == false && mCanReinstall == true &&
                                 mSettings.DeviceHandle.trimmed().isEmpty() == false);
    mCancelButton->setEnabled(isActive == true);
    mCloseButton->setEnabled(isActive == false);
    if (isActive == false)
    {
        mProgressBar->hide();
    }
}

void PlayOnDeviceDialog::emitSettingsChanged()
{
    Q_EMIT SettingsChanged(mSettings);
}

void PlayOnDeviceDialog::handleDevicesListed(bool isSuccessful,
                                             const QList<PlayOnDeviceDevice>& devices,
                                             const QString& message)
{
    mDevices = devices;
    mIsUpdatingControls = true;
    const QString previous = mSettings.DeviceHandle.trimmed();
    mDeviceCombo->clear();
    mDeviceCombo->addItem(QString(), QString());
    for (const PlayOnDeviceDevice& device : mDevices)
    {
        mDeviceCombo->addItem(device.DescribeDisplay(), device.Handle);
    }
    selectDeviceInCombo(previous);
    mIsUpdatingControls = false;
    mStatusHeading->setText(isSuccessful == true ? QStringLiteral("Device list updated")
                                                 : QStringLiteral("Could not list devices"));
    mStatusDetail->setText(message);
    updateSummary();
    updateNoticeAndButtons();
}

void PlayOnDeviceDialog::handleStageChanged(PlayOnDeviceStage stage, const QString& title, const QString& detail)
{
    Q_UNUSED(stage);
    mStatusHeading->setText(title);
    mStatusDetail->setText(detail);
    if (detail.isEmpty() == false)
    {
        mDiagnosticsView->appendPlainText(detail);
    }
    updateNoticeAndButtons();
}

void PlayOnDeviceDialog::handleJobFinished(const PlayOnDeviceOutcome& outcome)
{
    mCanReinstall = mCanReinstall == true || outcome.CanReinstallPrevious == true;
    switch (outcome.Status)
    {
        case PlayOnDeviceStatus::ReadyToUnplug:
            mStatusHeading->setText(QStringLiteral("Ready to unplug"));
            if (outcome.DemoIdentity.isEmpty() == false)
            {
                mSettings.LastDemoIdentity = outcome.DemoIdentity;
                mSettings.LastDemoWorld = outcome.WorldPath;
                mSettings.LastDemoGraph = outcome.GraphManifest;
                mSettings.LastDemoConfiguration = outcome.Configuration;
                mSettings.LastDemoRevision = outcome.Revision;
                mSettings.LastVerifiedAt = outcome.VerifiedAt;
                emitSettingsChanged();
            }
            break;
        case PlayOnDeviceStatus::InstallUnknown:
            mStatusHeading->setText(QStringLiteral("Installed revision unknown"));
            break;
        case PlayOnDeviceStatus::Cancelled:
            mStatusHeading->setText(QStringLiteral("Cancelled"));
            break;
        case PlayOnDeviceStatus::ToolMissing:
            mStatusHeading->setText(QStringLiteral("Required tool missing"));
            break;
        case PlayOnDeviceStatus::Blocked:
            mStatusHeading->setText(QStringLiteral("Action needed before deploy"));
            break;
        case PlayOnDeviceStatus::Failed:
            mStatusHeading->setText(QStringLiteral("Play on Device failed"));
            break;
    }
    const QString detail = outcome.Repair.isEmpty() == false
                               ? QStringLiteral("%1\nRepair: %2").arg(outcome.Summary, outcome.Repair)
                               : outcome.Summary;
    mStatusDetail->setText(detail);
    if (outcome.Details.isEmpty() == false)
    {
        mDiagnosticsView->setPlainText(outcome.Details);
    }
    if (outcome.Repair.isEmpty() == false || outcome.Summary.isEmpty() == false)
    {
        mDiagnosticsView->appendPlainText(detail);
    }
    updateSummary();
    updateNoticeAndButtons();
    Q_EMIT JobFinished(outcome);
}

void PlayOnDeviceDialog::browsePlayerApp()
{
    const QString selected =
        isAndroidSelected() == true
            ? QFileDialog::getOpenFileName(this,
                                           QStringLiteral("Select the Android Device Player"),
                                           mPlayerAppEdit->text(),
                                           QStringLiteral("Android Packages (*.apk);;All Files (*)"))
            : QFileDialog::getExistingDirectory(this,
                                                QStringLiteral("Select ludus_device_player.app"),
                                                mPlayerAppEdit->text());
    if (selected.isEmpty() == false)
    {
        mPlayerAppEdit->setText(selected);
    }
}

void PlayOnDeviceDialog::browseProfile()
{
    const QString selected =
        QFileDialog::getOpenFileName(this,
                                     QStringLiteral("Select iOS Development Provisioning Profile"),
                                     mProfileEdit->text(),
                                     QStringLiteral("Provisioning Profiles (*.mobileprovision);;All Files (*)"));
    if (selected.isEmpty() == false)
    {
        mProfileEdit->setText(selected);
    }
}

void PlayOnDeviceDialog::browseOutputDirectory()
{
    const QString selected = QFileDialog::getExistingDirectory(this,
                                                               QStringLiteral("Select Demo Output Folder"),
                                                               mOutputDirectoryEdit->text());
    if (selected.isEmpty() == false)
    {
        mOutputDirectoryEdit->setText(selected);
    }
}

void PlayOnDeviceDialog::copyDiagnostics()
{
    QStringList lines;
    lines.append(QStringLiteral("Status: %1").arg(mStatusHeading->text()));
    lines.append(QStringLiteral("Detail: %1").arg(mStatusDetail->text()));
    lines.append(QStringLiteral("Device: %1").arg(mDeviceSummary->text()));
    lines.append(QStringLiteral("World: %1").arg(mWorldSummary->text()));
    lines.append(QStringLiteral("Camera: %1").arg(mCameraSummary->text()));
    lines.append(QStringLiteral("Graph: %1").arg(mGraphSummary->text()));
    lines.append(QStringLiteral("Revision: %1").arg(mRevisionSummary->text()));
    const QString log = mDiagnosticsView->toPlainText().trimmed();
    if (log.isEmpty() == false)
    {
        lines.append(log);
    }
    if (QClipboard* clipboard = QApplication::clipboard(); clipboard != nullptr)
    {
        clipboard->setText(lines.join(QLatin1Char('\n')));
    }
}

QString PlayOnDeviceDialog::selectedDeviceHandle() const
{
    const int index = mDeviceCombo->currentIndex();
    if (index >= 0 && mDeviceCombo->itemText(index) == mDeviceCombo->currentText())
    {
        const QString handle = mDeviceCombo->itemData(index).toString();
        if (handle.isEmpty() == false)
        {
            return handle;
        }
    }
    return mDeviceCombo->currentText().trimmed();
}

void PlayOnDeviceDialog::selectDeviceInCombo(const QString& handle)
{
    const QString trimmed = handle.trimmed();
    for (int index = 0; index < mDeviceCombo->count(); ++index)
    {
        if (mDeviceCombo->itemData(index).toString() == trimmed && trimmed.isEmpty() == false)
        {
            mDeviceCombo->setCurrentIndex(index);
            return;
        }
    }
    mDeviceCombo->setEditText(trimmed);
}
} // namespace ludus::editor
