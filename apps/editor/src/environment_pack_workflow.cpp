#include "internal/environment_pack_workflow.h"
#include "internal/environment_preset_dialog.h"

#include <ludus/foundation/containers/array.hpp>

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <string_view>
#include <utility>

namespace ludus::editor
{
namespace
{
namespace environment_pack = content::environment_pack;
using environment_pack::PackStatus;
using foundation::Array;
using foundation::int32;
using foundation::usize;

constexpr int32 DIALOG_WIDTH = 920;
constexpr int32 DIALOG_HEIGHT = 640;
/// Relative stretch of the pack list, its details and the findings.
constexpr int32 LIST_STRETCH = 1;
constexpr int32 DETAILS_STRETCH = 2;
/// Hexadecimal digits of the lock digest shown in the status line.
constexpr qsizetype SHOWN_DIGEST_DIGITS = 16;

[[nodiscard]] QString ToQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

[[nodiscard]] QString ToQString(const environment_pack::PackVersion& version)
{
    const environment_pack::PackVersionText text = environment_pack::FormatPackVersion(version);
    return ToQString(text.GetView());
}

/// UTF-8 bytes of a path; keep the array alive while viewing it.
[[nodiscard]] std::string_view ToView(const QByteArray& bytes)
{
    return std::string_view(bytes.constData(), static_cast<usize>(bytes.size()));
}

[[nodiscard]] qsizetype FindRequirement(const environment_pack::EnvironmentProject& project, std::string_view id)
{
    for (usize i = 0; i < project.Packs.GetSize(); ++i)
    {
        if (project.Packs[i].Id.GetView() == id)
        {
            return static_cast<qsizetype>(i);
        }
    }
    return -1;
}

[[nodiscard]] QString DescribePack(const environment_pack::EnvironmentPackManifest& manifest)
{
    QStringList profiles;
    QStringList dependencies;
    QStringList credits;
    for (const environment_pack::PackIdentifier& profile : manifest.Profiles)
    {
        profiles.append(ToQString(profile.GetView()));
    }
    for (const environment_pack::PackRequirement& requirement : manifest.Dependencies)
    {
        dependencies.append(QStringLiteral("%1 %2 or a later compatible version")
                                .arg(ToQString(requirement.Id.GetView()), ToQString(requirement.Minimum)));
    }
    for (const environment_pack::PackCredit& credit : manifest.Credits)
    {
        const bool isRestricted = credit.Redistribution == environment_pack::PackRedistribution::Restricted;
        credits.append(QStringLiteral("%1 — %2, %3%4")
                           .arg(ToQString(credit.Title.View()),
                                ToQString(credit.Attribution.View()),
                                ToQString(credit.License.View()),
                                isRestricted == true ? QStringLiteral(" (may not be redistributed)") : QString()));
    }
    const QString assemblies =
        manifest.Assemblies.IsEmpty() == true
            ? QString()
            : QStringLiteral("\nConstruction kit with %1 assemblies. After installing, add one to a World with Add "
                             "World Preset > Kit Assembly.\n")
                  .arg(manifest.Assemblies.GetSize());
    return QStringLiteral("%1 %2\n\nProfiles: %3\nRequires: %4\n%6\nCredits:\n%5")
        .arg(ToQString(manifest.Name.View()),
             ToQString(manifest.Version),
             profiles.join(QStringLiteral(", ")),
             dependencies.isEmpty() == true ? QStringLiteral("no other pack") : dependencies.join(QStringLiteral(", ")),
             credits.join(QLatin1Char('\n')),
             assemblies);
}
} // namespace

EnvironmentPackWorkflow::EnvironmentPackWorkflow(QWidget* parentOrNull,
                                                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): project first.
                                                 const QString& projectRoot,
                                                 const QString& library)
    : QDialog(parentOrNull), mProjectRoot(projectRoot), mPackList(new QListWidget(this)), mDetails(new QLabel(this)),
      mProfile(new QComboBox(this)), mFindingList(new QListWidget(this)), mStatus(new QLabel(this)),
      mPresets(new QPushButton(QStringLiteral("Presets…"), this)),
      mUndo(new QPushButton(QStringLiteral("Undo preset"), this)),
      mCheck(new QPushButton(QStringLiteral("Check"), this)), mInstall(new QPushButton(QStringLiteral("Install"), this))
{
    setWindowTitle(QStringLiteral("Environment Packs"));
    setObjectName(QStringLiteral("environmentPackWorkflow"));
    resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    mPackList->setObjectName(QStringLiteral("environmentPacks"));
    mDetails->setObjectName(QStringLiteral("environmentPackDetails"));
    mDetails->setTextFormat(Qt::PlainText);
    mDetails->setWordWrap(true);
    mDetails->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    mDetails->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mProfile->setObjectName(QStringLiteral("environmentProfile"));
    mFindingList->setObjectName(QStringLiteral("environmentFindings"));
    mFindingList->setWordWrap(true);
    mStatus->setObjectName(QStringLiteral("environmentStatus"));
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mCheck->setObjectName(QStringLiteral("environmentCheck"));
    mInstall->setObjectName(QStringLiteral("environmentInstall"));

    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* profileRow = new QHBoxLayout();
    QLabel* profileLabel = new QLabel(QStringLiteral("Target &profile:"), this);
    profileLabel->setBuddy(mProfile);
    profileRow->addWidget(profileLabel);
    profileRow->addWidget(mProfile);
    profileRow->addStretch();
    layout->addLayout(profileRow);
    QHBoxLayout* packs = new QHBoxLayout();
    packs->addWidget(mPackList, LIST_STRETCH);
    packs->addWidget(mDetails, DETAILS_STRETCH);
    layout->addLayout(packs, DETAILS_STRETCH);
    layout->addWidget(mFindingList, LIST_STRETCH);
    layout->addWidget(mStatus);
    QHBoxLayout* commands = new QHBoxLayout();
    QPushButton* addLibrary = new QPushButton(QStringLiteral("Add library folder…"), this);
    QPushButton* close = new QPushButton(QStringLiteral("Close"), this);
    addLibrary->setObjectName(QStringLiteral("environmentAddLibrary"));
    commands->addWidget(addLibrary);
    mPresets->setObjectName(QStringLiteral("environmentPresets"));
    mUndo->setObjectName(QStringLiteral("environmentUndoPreset"));
    mUndo->setEnabled(false);
    commands->addWidget(mPresets);
    commands->addWidget(mUndo);
    commands->addStretch();
    commands->addWidget(mCheck);
    commands->addWidget(mInstall);
    commands->addWidget(close);
    layout->addLayout(commands);

    connect(addLibrary, &QPushButton::clicked, this, [this]() {
        const QString folder =
            QFileDialog::getExistingDirectory(this, QStringLiteral("Add environment pack library"), mProjectRoot);
        if (folder.isEmpty() == false)
        {
            AddLibrary(folder);
        }
    });
    connect(mPresets, &QPushButton::clicked, this, [this]() {
        EnvironmentPresetDialog dialog(this, mProjectRoot, mPacks, mSource);
        if (dialog.exec() == QDialog::Accepted)
        {
            mPreviousSelection = foundation::Move(mSource.Project);
            mSource.Project = dialog.TakeSelection();
            mUndo->setEnabled(true);
            refreshPacks();
            refreshProfiles();
            mFindingList->clear();
            setStatus(QStringLiteral(
                "Preset applied to the selection. Install to save or Undo preset to restore the previous selection."));
        }
    });
    connect(mUndo, &QPushButton::clicked, this, [this]() {
        mSource.Project = foundation::Move(mPreviousSelection);
        mUndo->setEnabled(false);
        refreshPacks();
        refreshProfiles();
        mFindingList->clear();
        setStatus(QStringLiteral("Previous selection restored. Install to save it to the project."));
    });
    connect(mCheck, &QPushButton::clicked, this, [this]() { CheckSelection(); });
    connect(mInstall, &QPushButton::clicked, this, [this]() { InstallSelection(); });
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(mPackList, &QListWidget::currentRowChanged, this, &EnvironmentPackWorkflow::showDetails);
    connect(mPackList, &QListWidget::itemChanged, this, [this](const QListWidgetItem* item) {
        // The handler updates the item in place: rebuilding the list here would delete the item that is signalling.
        SetPackSelected(item->data(Qt::UserRole).toString(), item->checkState() == Qt::Checked);
    });
    connect(mProfile, &QComboBox::currentTextChanged, this, [this](const QString& text) { SetProfile(text); });

    const bool isLoaded = loadProject();
    if (isLoaded == true && library.isEmpty() == false && AddLibrary(library) == true)
    {
        setStatus(QStringLiteral("Select packs, then choose Check to see what they need or Install to add them."));
    }
    else if (isLoaded == true && library.isEmpty() == true)
    {
        setStatus(QStringLiteral("The project's engine has no pack library. Add a folder that holds %1.")
                      .arg(ToQString(environment_pack::ENVIRONMENT_LIBRARY_FILE)));
    }
    updateActions();
}

bool EnvironmentPackWorkflow::loadProject()
{
    if (mProjectRoot.isEmpty() == true)
    {
        setStatus(QStringLiteral("Open a project, then choose Tools > Environment Packs again."));
        return false;
    }
    const QByteArray root = QDir(mProjectRoot).absolutePath().toUtf8();
    environment_pack::PackFindings findings{};
    mIsProjectReadable =
        environment_pack::ReadEnvironmentProjectSource(ToView(root), mSource, findings) == PackStatus::Success;
    if (mIsProjectReadable == false)
    {
        showFindings(findings);
        setStatus(QStringLiteral("%1 cannot be read. Correct it in a text editor, then reopen this dialog.")
                      .arg(ToQString(environment_pack::ENVIRONMENT_PROJECT_FILE)));
    }
    refreshPacks();
    refreshProfiles();
    updateActions();
    return mIsProjectReadable;
}

bool EnvironmentPackWorkflow::AddLibrary(const QString& folder)
{
    const QString path = QDir(folder).absolutePath();
    QStringList candidates = mLibraries;
    if (candidates.contains(path) == false)
    {
        candidates.append(path);
    }
    QList<QByteArray> storage;
    for (const QString& candidate : candidates)
    {
        storage.append(candidate.toUtf8());
    }
    Array<std::string_view> roots;
    for (const QByteArray& root : storage)
    {
        if (roots.TryAdd(ToView(root)) == false)
        {
            setStatus(QStringLiteral("Memory is unavailable; close other documents and try again."));
            return false;
        }
    }
    environment_pack::EnvironmentPackLibrary packs{};
    environment_pack::PackFindings findings{};
    const PackStatus status = environment_pack::LoadEnvironmentPackLibrary(roots.AsView(), packs, findings);
    if (status != PackStatus::Success)
    {
        showFindings(findings);
        setStatus(
            status == PackStatus::InvalidArgument
                ? QStringLiteral("At most %1 pack libraries can be open.")
                      .arg(environment_pack::MAX_ENVIRONMENT_LIBRARIES)
                : QStringLiteral("%1 was not added; the packs are unchanged.").arg(QDir::toNativeSeparators(path)));
        return false;
    }
    mLibraries = candidates;
    mPacks.Packs.Swap(packs.Packs);
    refreshPacks();
    refreshProfiles();
    updateActions();
    setStatus(QStringLiteral("Added the packs in %1.").arg(QDir::toNativeSeparators(path)));
    return true;
}

QStringList EnvironmentPackWorkflow::GetAvailablePacks() const
{
    QStringList ids;
    for (const environment_pack::EnvironmentPackEntry& entry : mPacks.Packs)
    {
        const QString id = ToQString(entry.Manifest.Id.GetView());
        if (ids.contains(id) == false)
        {
            ids.append(id);
        }
    }
    return ids;
}

const environment_pack::EnvironmentPackEntry* EnvironmentPackWorkflow::findNewest(const QString& id) const
{
    // The library is ordered by ID and version.
    const environment_pack::EnvironmentPackEntry* newestOrNull = nullptr;
    for (const environment_pack::EnvironmentPackEntry& entry : mPacks.Packs)
    {
        newestOrNull = ToQString(entry.Manifest.Id.GetView()) == id ? &entry : newestOrNull;
    }
    return newestOrNull;
}

bool EnvironmentPackWorkflow::SetPackSelected(const QString& id, bool isSelected)
{
    const QByteArray bytes = id.toUtf8();
    const qsizetype index = FindRequirement(mSource.Project, ToView(bytes));
    const environment_pack::EnvironmentPackEntry* newestOrNull = findNewest(id);
    if (index < 0 && newestOrNull == nullptr)
    {
        return false;
    }
    if (isSelected == (index >= 0))
    {
        return true;
    }
    environment_pack::EnvironmentProject& project = mSource.Project;
    environment_pack::EnvironmentProject edited{};
    edited.Profile = project.Profile;
    environment_pack::PackFindings findings{};
    PackStatus status = PackStatus::AllocationFailed;
    bool hasEdit = edited.Packs.TryAddRange(project.Packs.AsView());
    if (hasEdit == true && isSelected == false)
    {
        edited.Packs.RemoveAt(static_cast<usize>(index));
    }
    else if (hasEdit == true && newestOrNull != nullptr)
    {
        environment_pack::PackRequirement requirement
        {
            .Id = newestOrNull->Manifest.Id,
            .Minimum = newestOrNull->Manifest.Version,
        };
        // Promoting a dependency to a direct requirement keeps the preset's exact release.
        for (const environment_pack::EnvironmentPackPin& pin : project.Pins)
        {
            if (pin.Id.GetView() == requirement.Id.GetView())
            {
                requirement.Minimum = pin.Version;
                break;
            }
        }
        hasEdit = edited.Packs.TryAdd(requirement);
    }
    if (hasEdit == true)
    {
        edited.Pins.Swap(project.Pins);
        status = environment_pack::ReconcileEnvironmentPins(mPacks, edited, findings);
        edited.Pins.Swap(project.Pins);
        if (status == PackStatus::Success)
        {
            project.Packs.Swap(edited.Packs);
        }
    }
    if (status != PackStatus::Success)
    {
        showFindings(findings);
        setStatus(status == PackStatus::AllocationFailed
                      ? QStringLiteral("Memory is unavailable. The selection is unchanged.")
                      : QStringLiteral("Cannot change the pinned selection. Resolve the findings and retry."));
    }
    for (int row = 0; row < mPackList->count(); ++row)
    {
        updatePackItem(*mPackList->item(row));
    }
    return status == PackStatus::Success;
}

void EnvironmentPackWorkflow::updatePackItem(QListWidgetItem& inoutItem)
{
    const QSignalBlocker blocker(mPackList);
    const QString id = inoutItem.data(Qt::UserRole).toString();
    const QByteArray bytes = id.toUtf8();
    const qsizetype index = FindRequirement(mSource.Project, ToView(bytes));
    const environment_pack::EnvironmentPackEntry* newestOrNull = findNewest(id);
    QString text = id;
    if (newestOrNull == nullptr)
    {
        text += QStringLiteral(" (in no open library)");
    }
    else
    {
        text += QLatin1Char(' ') + ToQString(newestOrNull->Manifest.Version);
    }
    if (index >= 0)
    {
        text +=
            QStringLiteral(" — requires %1").arg(ToQString(mSource.Project.Packs[static_cast<usize>(index)].Minimum));
    }
    inoutItem.setText(text);
    inoutItem.setCheckState(index >= 0 ? Qt::Checked : Qt::Unchecked);
}

bool EnvironmentPackWorkflow::SetProfile(const QString& profile)
{
    const int row = mProfile->findText(profile);
    const QByteArray bytes = profile.toUtf8();
    if (row < 0 || mSource.Project.Profile.TryAssign(ToView(bytes)) != foundation::StringStatus::Ok)
    {
        return false;
    }
    const QSignalBlocker blocker(mProfile);
    mProfile->setCurrentIndex(row);
    return true;
}

bool EnvironmentPackWorkflow::resolve(environment_pack::EnvironmentResolution& outResolution,
                                      environment_pack::EnvironmentInstallMode mode)
{
    const QByteArray root = QDir(mProjectRoot).absolutePath().toUtf8();
    environment_pack::PackFindings resolved{};
    environment_pack::PackFindings installed{};
    // Verifying artifacts reads every bound file before the dialog responds again.
    QGuiApplication::setOverrideCursor(Qt::WaitCursor);
    PackStatus status =
        environment_pack::ResolveEnvironment(ToView(root), mSource.Project, mPacks, outResolution, resolved);
    if (status == PackStatus::Success)
    {
        status = environment_pack::InstallEnvironment(ToView(root), outResolution, &mSource, mode, installed);
    }
    QGuiApplication::restoreOverrideCursor();
    // Keep the resolution's warnings beside the project conflicts.
    showFindings(installed.HasBlocking() == true ? installed : resolved);
    if (status == PackStatus::AllocationFailed)
    {
        setStatus(QStringLiteral("Memory is unavailable; the project is unchanged."));
    }
    else if (status != PackStatus::Success)
    {
        setStatus(QStringLiteral("%1 findings block the installation; the project is unchanged. Each one names the "
                                 "binding and its repair.")
                      .arg(mFindingList->count()));
    }
    return status == PackStatus::Success;
}

bool EnvironmentPackWorkflow::CheckSelection()
{
    environment_pack::EnvironmentResolution resolution{};
    if (mIsProjectReadable == false || resolve(resolution, environment_pack::EnvironmentInstallMode::Check) == false)
    {
        return false;
    }
    QStringList names;
    usize resourceCount = 0;
    for (const environment_pack::ResolvedEnvironmentPack& pack : resolution.Packs)
    {
        names.append(QStringLiteral("%1 %2").arg(ToQString(pack.Id.GetView()), ToQString(pack.Version)));
        resourceCount += pack.Resources.GetSize();
    }
    setStatus(QStringLiteral("Ready to install %1 with %2 assets. Nothing has been written.")
                  .arg(names.isEmpty() == true ? QStringLiteral("no packs") : names.join(QStringLiteral(", ")))
                  .arg(resourceCount));
    return true;
}

bool EnvironmentPackWorkflow::InstallSelection()
{
    environment_pack::EnvironmentResolution resolution{};
    if (mIsProjectReadable == false || resolve(resolution, environment_pack::EnvironmentInstallMode::Publish) == false)
    {
        return false;
    }
    const QByteArray digest(reinterpret_cast<const char*>(resolution.LockDigest.Data),
                            static_cast<qsizetype>(sizeof(resolution.LockDigest.Data)));
    const QStringList warnings = GetFindings();
    // Adopt the installed source, so a second installation expects the file this one wrote.
    if (loadProject() == true)
    {
        mFindingList->addItems(warnings);
        setStatus(QStringLiteral("Installed %1 packs into %2/ (lock %3). Commit that folder, %4 and assets/ with the "
                                 "project.")
                      .arg(resolution.Packs.GetSize())
                      .arg(ToQString(environment_pack::ENVIRONMENT_DIRECTORY),
                           QString::fromLatin1(digest.toHex().left(SHOWN_DIGEST_DIGITS)),
                           ToQString(environment_pack::ENVIRONMENT_PROJECT_FILE)));
    }
    return true;
}

QStringList EnvironmentPackWorkflow::GetFindings() const
{
    QStringList findings;
    for (int row = 0; row < mFindingList->count(); ++row)
    {
        findings.append(mFindingList->item(row)->text());
    }
    return findings;
}

QString EnvironmentPackWorkflow::GetStatusText() const
{
    return mStatus->text();
}

void EnvironmentPackWorkflow::refreshPacks()
{
    const QSignalBlocker blocker(mPackList);
    const int current = mPackList->currentRow();
    QStringList ids = GetAvailablePacks();
    for (const environment_pack::PackRequirement& requirement : mSource.Project.Packs)
    {
        const QString id = ToQString(requirement.Id.GetView());
        if (ids.contains(id) == false)
        {
            ids.append(id);
        }
    }
    mPackList->clear();
    for (const QString& id : ids)
    {
        QListWidgetItem* item = new QListWidgetItem(mPackList);
        item->setData(Qt::UserRole, id);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        updatePackItem(*item);
    }
    const int row = current >= 0 && current < mPackList->count() ? current : 0;
    mPackList->setCurrentRow(row);
    showDetails(mPackList->currentRow());
}

void EnvironmentPackWorkflow::refreshProfiles()
{
    QStringList profiles;
    const QString selected = ToQString(mSource.Project.Profile.GetView());
    profiles.append(selected);
    for (const environment_pack::EnvironmentPackEntry& entry : mPacks.Packs)
    {
        for (const environment_pack::PackIdentifier& profile : entry.Manifest.Profiles)
        {
            const QString name = ToQString(profile.GetView());
            if (profiles.contains(name) == false)
            {
                profiles.append(name);
            }
        }
    }
    profiles.sort();
    const QSignalBlocker blocker(mProfile);
    mProfile->clear();
    mProfile->addItems(profiles);
    mProfile->setCurrentText(selected);
}

void EnvironmentPackWorkflow::showDetails(int row)
{
    const QListWidgetItem* itemOrNull = mPackList->item(row);
    const environment_pack::EnvironmentPackEntry* entryOrNull =
        itemOrNull != nullptr ? findNewest(itemOrNull->data(Qt::UserRole).toString()) : nullptr;
    if (entryOrNull != nullptr)
    {
        mDetails->setText(DescribePack(entryOrNull->Manifest));
    }
    else
    {
        mDetails->setText(itemOrNull != nullptr
                              ? QStringLiteral("Add the library that holds this pack, or clear its selection.")
                              : QString());
    }
}

void EnvironmentPackWorkflow::showFindings(const environment_pack::PackFindings& findings)
{
    mFindingList->clear();
    for (const environment_pack::PackFinding& finding : findings.Items)
    {
        const QString owner =
            finding.Pack.IsEmpty() == true ? QStringLiteral("project") : ToQString(finding.Pack.GetView());
        mFindingList->addItem(QStringLiteral("%1%2: %3\n%4\nRepair: %5")
                                  .arg(finding.IsBlocking == true ? QString() : QStringLiteral("Warning — "),
                                       owner,
                                       ToQString(finding.Binding.GetView()),
                                       ToQString(finding.Message.View()),
                                       ToQString(finding.Repair.View())));
    }
    if (findings.OmittedCount > 0)
    {
        mFindingList->addItem(QStringLiteral("%1 more findings are not shown.").arg(findings.OmittedCount));
    }
}

void EnvironmentPackWorkflow::updateActions()
{
    mPackList->setEnabled(mIsProjectReadable);
    mProfile->setEnabled(mIsProjectReadable);
    mPresets->setEnabled(mIsProjectReadable);
    mCheck->setEnabled(mIsProjectReadable);
    mInstall->setEnabled(mIsProjectReadable);
}

void EnvironmentPackWorkflow::setStatus(const QString& text)
{
    mStatus->setText(text);
}

QString FindEnvironmentPackLibrary(const QStringList& engineFolders)
{
    const QString index = ToQString(environment_pack::ENVIRONMENT_LIBRARY_FILE);
    for (const QString& folder : engineFolders)
    {
        if (folder.isEmpty() == true)
        {
            continue;
        }
        for (const QString& relative : {QStringLiteral("share/Ludus/environment_packs"),
                                        QStringLiteral("modules/content/environment_pack/packs")})
        {
            const QDir library(QDir(folder).filePath(relative));
            if (QFileInfo(library.filePath(index)).isFile() == true)
            {
                return library.absolutePath();
            }
        }
    }
    return {};
}

void OpenEnvironmentPackWorkflow(QWidget& inoutParent, const QString& projectRoot, const QStringList& engineFolders)
{
    EnvironmentPackWorkflow* dialog =
        new EnvironmentPackWorkflow(&inoutParent, projectRoot, FindEnvironmentPackLibrary(engineFolders));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}
} // namespace ludus::editor
