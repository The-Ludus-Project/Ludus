#pragma once

// Tools > Environment Packs: select versioned environment packs for a project, check them with the engine's
// Ludus::EnvironmentPack resolver and install them (docs/architecture/open-world.md#environment-packs-la4-implemented).

#include <ludus/content/environment_pack/environment_install.h>

#include <QDialog>
#include <QString>
#include <QStringList>

class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;

namespace ludus::editor
{
/// Modeless dialog over one project's ludus.environment.json.
///
/// Checked packs are the project's direct selection; the packs they depend on follow from their manifests. Check
/// resolves the selection and compares it with the project without writing. Install repeats that and publishes the
/// selection, the assets and environment-packs/ as one change, so a rejected or failed installation changes nothing.
class EnvironmentPackWorkflow final : public QDialog
{
public:
    /// @param parentOrNull Owner window, or nullptr in tests.
    /// @param projectRoot Project directory; empty disables the dialog until a project is open.
    /// @param library Pack library folder to open first; empty when the engine ships none.
    EnvironmentPackWorkflow(QWidget* parentOrNull, const QString& projectRoot, const QString& library);

    /// Add a folder that holds environment.packs.json. Returns false and keeps the libraries when it is rejected.
    bool AddLibrary(const QString& folder);
    /// IDs of the packs the libraries offer, in display order.
    [[nodiscard]] QStringList GetAvailablePacks() const;
    /// Select or clear a pack. A new pack requires its newest version unless already pinned as a dependency.
    /// Returns false on an unknown pack or a rejected edit, leaving the selection unchanged.
    bool SetPackSelected(const QString& id, bool isSelected);
    /// Choose the target profile. Returns false when no library pack and no project source names it.
    bool SetProfile(const QString& profile);
    /// Resolve the selection and compare it with the project without writing. Returns whether it can be installed.
    bool CheckSelection();
    /// Install the selection. Returns whether the project was changed.
    bool InstallSelection();
    /// Findings of the last operation, one entry per finding: pack, binding, message and repair.
    [[nodiscard]] QStringList GetFindings() const;
    /// Text of the status line: the last outcome and its next step.
    [[nodiscard]] QString GetStatusText() const;

private:
    /// Read the project source again and drop unsaved changes.
    bool loadProject();
    void refreshPacks();
    void updatePackItem(QListWidgetItem& inoutItem);
    void refreshProfiles();
    void showDetails(int row);
    void showFindings(const content::environment_pack::PackFindings& findings);
    void updateActions();
    void setStatus(const QString& text);
    [[nodiscard]] bool resolve(content::environment_pack::EnvironmentResolution& outResolution,
                               content::environment_pack::EnvironmentInstallMode mode);
    [[nodiscard]] const content::environment_pack::EnvironmentPackEntry* findNewest(const QString& id) const;

    QString mProjectRoot;
    QStringList mLibraries;
    content::environment_pack::EnvironmentPackLibrary mPacks;
    content::environment_pack::EnvironmentProjectSource mSource;
    bool mIsProjectReadable = false;
    QListWidget* mPackList;
    QLabel* mDetails;
    QComboBox* mProfile;
    QListWidget* mFindingList;
    QLabel* mStatus;
    content::environment_pack::EnvironmentProject mPreviousSelection;
    QPushButton* mPresets;
    QPushButton* mUndo;
    QPushButton* mCheck;
    QPushButton* mInstall;
};

/// Pack library of the first folder that holds one: an installed SDK prefix or a Ludus source checkout.
/// @return Absolute library folder, or empty when none of them has a library.
[[nodiscard]] QString FindEnvironmentPackLibrary(const QStringList& engineFolders);

/// Open the Environment Packs dialog for a project; it deletes itself on close.
void OpenEnvironmentPackWorkflow(QWidget& inoutParent, const QString& projectRoot, const QStringList& engineFolders);
} // namespace ludus::editor
