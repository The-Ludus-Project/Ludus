#pragma once

// Play on Device dialog (#3613): shows the frozen current viewport World, camera, graph, mode, parameters
// and revision, lets the author choose a paired physical iPad and local development signing profile, starts
// or cancels the shared preparation and deployment jobs, and offers Build & Preview or Reinstall Previous Demo
// without modifying ludus.start.json, authored files or undo history. Private editor header (not installed).

#include "internal/play_on_device.h"

#include <ludus/foundation/base/compiler.h>

#include <QDialog>
#include <QList>
#include <QString>

QT_BEGIN_NAMESPACE
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class WorldDocument;

/// Non-modal window for Play > Play on Device. Stores device and signing choices in local QSettings only.
/// GUI thread only.
class PlayOnDeviceDialog final : public QDialog
{
    Q_OBJECT
public:
    explicit PlayOnDeviceDialog(QWidget* parentOrNull = nullptr);
    ~PlayOnDeviceDialog() override;

    /// Replace the displayed World, camera, graph and tooling snapshot. Ignored while a job is actively deploying
    /// so the frozen revision shown during the run stays intact.
    void SetSnapshot(const PlayOnDeviceSnapshot& snapshot);
    /// Load local developer settings (device handle, profile, player app, bundle ID, output folder).
    void SetSettings(const PlayOnDeviceSettings& settings);
    /// Current local settings edited in the dialog.
    [[nodiscard]] PlayOnDeviceSettings GetSettings() const;
    /// Refresh the paired physical device list using `mobile_deploy.py --json devices`.
    void RefreshDevices();
    /// Start preparing and deploying the frozen current viewport view if preconditions pass.
    /// @return True when the job started; false with the blocking reason visible in the dialog.
    bool StartDeploy(const WorldDocument& appliedWorld);
    /// Reinstall the last verified signed package on the selected device.
    bool StartReinstall();
    /// Cancel any active preparation or deployment job.
    void CancelActiveJob();

    [[nodiscard]] LUDUS_INLINE bool IsJobActive() const noexcept
    {
        return mJob->IsActive();
    }
    [[nodiscard]] QString GetStatusHeading() const;
    [[nodiscard]] QString GetNoticeText() const;
    [[nodiscard]] QString GetWorldSummary() const;
    [[nodiscard]] QString GetCameraSummary() const;
    [[nodiscard]] QString GetGraphSummary() const;
    [[nodiscard]] QString GetRevisionSummary() const;
    [[nodiscard]] QString GetDeviceSummary() const;

Q_SIGNALS:
    /// The author edited local device/signing settings; persist them in QSettings.
    void SettingsChanged(const PlayOnDeviceSettings& settings);
    /// The author asked to refresh the frozen snapshot from the live World and Renderer workspaces.
    void RefreshSnapshotRequested();
    /// The author clicked Deploy to Device; the window captures a fresh frozen WorldDocument and calls StartDeploy.
    void DeployRequested();
    /// The author clicked Reinstall Previous Demo.
    void ReinstallRequested();
    /// The author clicked Build & Preview to repair a stale/failed viewport graph frame.
    void BuildAndPreviewRequested();
    /// The job finished with a terminal outcome (ReadyToUnplug, Failed, Blocked, InstallUnknown, Cancelled).
    void JobFinished(const PlayOnDeviceOutcome& outcome);

protected:
    void reject() override;

private:
    void buildInterface();
    void updateSummary();
    void updateNoticeAndButtons();
    void emitSettingsChanged();
    void handleDevicesListed(bool isSuccessful, const QList<PlayOnDeviceDevice>& devices, const QString& message);
    void handleStageChanged(PlayOnDeviceStage stage, const QString& title, const QString& detail);
    void handleJobFinished(const PlayOnDeviceOutcome& outcome);
    void browsePlayerApp();
    [[nodiscard]] bool isAndroidSelected() const;
    void showPlatformFields();
    void browseProfile();
    void browseOutputDirectory();
    void copyDiagnostics();
    [[nodiscard]] QString selectedDeviceHandle() const;
    void selectDeviceInCombo(const QString& handle);

    PlayOnDeviceSnapshot mSnapshot;
    PlayOnDeviceSettings mSettings;
    QList<PlayOnDeviceDevice> mDevices;
    PlayOnDeviceJob* mJob;
    bool mCanReinstall = false;
    bool mIsUpdatingControls = false;

    QLabel* mDeviceSummary;
    QLabel* mWorldSummary;
    QLabel* mCameraSummary;
    QLabel* mGraphSummary;
    QLabel* mRevisionSummary;
    QLabel* mLastVerifiedSummary;

    QComboBox* mDeviceCombo;
    QPushButton* mRefreshDevicesButton;
    QLineEdit* mPlayerAppEdit;
    QFormLayout* mSetupLayout;
    QLabel* mSigningNote;
    int mProfileRow = 0;
    int mBundleIdRow = 0;
    QPushButton* mBrowsePlayerButton;
    QLineEdit* mProfileEdit;
    QPushButton* mBrowseProfileButton;
    QLineEdit* mBundleIdEdit;
    QLineEdit* mOutputDirectoryEdit;
    QPushButton* mBrowseOutputButton;

    QLabel* mNoticeLabel;
    QPushButton* mBuildAndPreviewButton;

    QLabel* mStatusHeading;
    QLabel* mStatusDetail;
    QProgressBar* mProgressBar;
    QPlainTextEdit* mDiagnosticsView;
    QPushButton* mCopyDiagnosticsButton;

    QPushButton* mRefreshSummaryButton;
    QPushButton* mReinstallButton;
    QPushButton* mCancelButton;
    QPushButton* mDeployButton;
    QPushButton* mCloseButton;
};
} // namespace ludus::editor
