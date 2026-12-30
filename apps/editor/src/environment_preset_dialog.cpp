#include "internal/environment_preset_dialog.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/array.hpp>

#include <QByteArray>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QStringList>
#include <QTabWidget>
#include <QVBoxLayout>

#include <string_view>

namespace ludus::editor
{
namespace
{
namespace packs = content::environment_pack;
namespace procedural = content::procedural;
using foundation::Array;
using foundation::StringStatus;
using foundation::uint8;
using foundation::usize;

constexpr int DIALOG_WIDTH = 880;
constexpr int DIALOG_HEIGHT = 700;

QString ToQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

std::string_view ViewBytes(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}

QByteArray CopyBytes(const Array<uint8>& bytes)
{
    return QByteArray(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
}

QByteArray WriteSelection(const packs::EnvironmentProject& project)
{
    Array<uint8> bytes;
    return packs::TryWriteEnvironmentProject(project, bytes) == packs::PackStatus::Success ? CopyBytes(bytes)
                                                                                           : QByteArray{};
}

QString DescribeFindings(const packs::PackFindings& findings)
{
    QStringList lines;
    for (const packs::PackFinding& finding : findings.Items)
    {
        lines.append(QStringLiteral("%1 %2 — %3 %4")
                         .arg(ToQString(finding.Pack.GetView()),
                              ToQString(finding.Binding.GetView()),
                              ToQString(finding.Message.View()),
                              ToQString(finding.Repair.View())));
    }
    return lines.join(QLatin1Char('\n'));
}

QString DescribeVersion(const packs::PackIdentifier& id, const packs::PackVersion& version)
{
    const packs::PackVersionText text = packs::FormatPackVersion(version);
    return ToQString(id.GetView()) + QLatin1Char(' ') + ToQString(text.GetView());
}

QStringList ListAssets(const QJsonObject& lock)
{
    QStringList assets;
    for (const QJsonValue& binding : lock.value(QStringLiteral("bindings")).toArray())
    {
        const QJsonObject entry = binding.toObject();
        for (const QJsonValue& asset : entry.value(QStringLiteral("assets")).toArray())
        {
            assets.append(entry.value(QStringLiteral("binding")).toString() + QStringLiteral(" → ") +
                          asset.toObject().value(QStringLiteral("resource")).toString());
        }
    }
    return assets;
}

QJsonObject GetLock(const packs::EnvironmentResolution& resolution)
{
    for (const packs::EnvironmentOutputFile& file : resolution.Files)
    {
        if (file.Path.View() == packs::ENVIRONMENT_LOCK_FILE)
        {
            return QJsonDocument::fromJson(CopyBytes(file.Bytes)).object();
        }
    }
    return {};
}

template <typename Entry, typename Equal>
bool MergeLocalOverrides(const Array<Entry>& local, Array<Entry>& inoutImported, const Equal& hasSameKey)
{
    for (const Entry& replacement : local)
    {
        bool hasMatch = false;
        for (Entry& entry : inoutImported)
        {
            if (hasSameKey(entry, replacement) == true)
            {
                entry = replacement;
                hasMatch = true;
                break;
            }
        }
        if (hasMatch == false && inoutImported.TryAdd(replacement) == false)
        {
            return false;
        }
    }
    return true;
}

bool MergePalette(std::string_view local, foundation::String& inoutImported)
{
    if (local.empty() == true)
    {
        return true;
    }
    procedural::BiomePalette overlay{};
    procedural::BiomePalette palette{};
    procedural::BiomeSourceReport report{};
    if (procedural::TryReadBiomePaletteSource(local, overlay, report) != procedural::BiomeStatus::Success)
    {
        return false;
    }
    if (inoutImported.IsEmpty() == true)
    {
        palette = foundation::Move(overlay);
    }
    else
    {
        if (procedural::TryReadBiomePaletteSource(inoutImported.GetView(), palette, report) !=
                procedural::BiomeStatus::Success ||
            MergeLocalOverrides(
                overlay.Bindings,
                palette.Bindings,
                [](const procedural::BiomePaletteBinding& left, const procedural::BiomePaletteBinding& right) {
                    return left.Biome.GetView() == right.Biome.GetView() && left.Slot.GetView() == right.Slot.GetView();
                }) == false)
        {
            return false;
        }
    }
    Array<uint8> bytes;
    return procedural::TryWriteBiomePaletteSource(palette, bytes) == procedural::BiomeStatus::Success &&
           inoutImported.TryAssign(ViewBytes(CopyBytes(bytes))) == StringStatus::Ok;
}
} // namespace

EnvironmentPresetDialog::EnvironmentPresetDialog(QWidget* parentOrNull,
                                                 const QString& projectRoot,
                                                 const packs::EnvironmentPackLibrary& library,
                                                 const packs::EnvironmentProjectSource& source)
    : QDialog(parentOrNull), mRoot(QDir(projectRoot).absolutePath()), mPacks(library), mSource(source),
      mRecipes(new QComboBox(this)), mSeed(new QLineEdit(this)), mRecipe(new QPlainTextEdit(this)),
      mPalette(new QPlainTextEdit(this)), mReport(new QPlainTextEdit(this)),
      mApply(new QPushButton(QStringLiteral("Apply to selection"), this)),
      mSave(new QPushButton(QStringLiteral("Save preset…"), this))
{
    setWindowTitle(QStringLiteral("Environment preset"));
    resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    mRecipes->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mRecipes->setAccessibleName(QStringLiteral("Pack recipe"));
    mRecipe->setTabChangesFocus(true);
    mPalette->setTabChangesFocus(true);
    mReport->setTabChangesFocus(true);
    // Reserve room for the entire unsigned decimal seed plus the native line edit's frame.
    mSeed->setMinimumWidth(mSeed->fontMetrics().horizontalAdvance(QStringLiteral("  18446744073709551615  ")) +
                           mSeed->fontMetrics().height());
    mSeed->setObjectName(QStringLiteral("presetSeed"));
    mRecipe->setObjectName(QStringLiteral("presetRecipe"));
    mPalette->setObjectName(QStringLiteral("presetPalette"));
    mApply->setObjectName(QStringLiteral("presetApply"));
    mReport->setReadOnly(true);
    mPalette->setPlaceholderText(QStringLiteral("Optional biome palette JSON. Local project slots take precedence."));
    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* inputs = new QHBoxLayout();
    QPushButton* importPreset = new QPushButton(QStringLiteral("Import preset…"), this);
    QPushButton* upgrade = new QPushButton(QStringLiteral("Preview upgrade"), this);
    inputs->addWidget(importPreset);
    inputs->addWidget(upgrade);
    inputs->addWidget(mRecipes, 1);
    QLabel* seedLabel = new QLabel(QStringLiteral("&Seed"), this);
    seedLabel->setBuddy(mSeed);
    inputs->addWidget(seedLabel);
    inputs->addWidget(mSeed);
    layout->addLayout(inputs);
    QTabWidget* sources = new QTabWidget(this);
    sources->addTab(mRecipe, QStringLiteral("Recipe"));
    sources->addTab(mPalette, QStringLiteral("Palette overrides"));
    layout->addWidget(sources);
    QHBoxLayout* mapping = new QHBoxLayout();
    QLineEdit* previous = new QLineEdit(this);
    QLineEdit* replacement = new QLineEdit(this);
    previous->setPlaceholderText(QStringLiteral("Removed resource ID"));
    replacement->setPlaceholderText(QStringLiteral("Replacement resource ID"));
    QPushButton* remap = new QPushButton(QStringLiteral("Remap overrides"), this);
    mapping->addWidget(previous);
    mapping->addWidget(replacement);
    mapping->addWidget(remap);
    layout->addLayout(mapping);
    layout->addWidget(new QLabel(QStringLiteral("Resolution and changes"), this));
    layout->addWidget(mReport);
    layout->addWidget(new QLabel(
        QStringLiteral("Apply updates the selection. Choose Install in Environment Packs to write the project."),
        this));
    QHBoxLayout* commands = new QHBoxLayout();
    QPushButton* preview = new QPushButton(QStringLiteral("Check preset"), this);
    QPushButton* cancel = new QPushButton(QStringLiteral("Cancel"), this);
    commands->addWidget(preview);
    commands->addStretch();
    commands->addWidget(mSave);
    commands->addWidget(mApply);
    commands->addWidget(cancel);
    cancel->setDefault(true);
    layout->addLayout(commands);

    connect(importPreset, &QPushButton::clicked, this, [this]() {
        const QString path =
            QFileDialog::getOpenFileName(this,
                                         QStringLiteral("Import environment preset"),
                                         mRoot,
                                         QStringLiteral("Environment presets (*.environmentpreset.json)"));
        if (path.isEmpty() == false)
        {
            ImportPreset(path);
        }
    });
    connect(mSave, &QPushButton::clicked, this, [this]() {
        const QString path =
            QFileDialog::getSaveFileName(this,
                                         QStringLiteral("Save environment preset"),
                                         QDir(mRoot).filePath(QStringLiteral("landscape.environmentpreset.json")),
                                         QStringLiteral("Environment presets (*.environmentpreset.json)"));
        if (path.isEmpty() == false)
        {
            SavePreset(path);
        }
    });
    connect(upgrade, &QPushButton::clicked, this, [this]() { PreviewUpgrade(); });
    connect(remap, &QPushButton::clicked, this, [this, previous, replacement]() {
        RemapAsset(previous->text(), replacement->text());
    });
    connect(preview, &QPushButton::clicked, this, [this]() { Preview(); });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(mApply, &QPushButton::clicked, this, [this]() {
        if (Preview() == true)
        {
            accept();
        }
    });
    connect(mRecipes, &QComboBox::activated, this, [this](int row) {
        mRecipe->setPlainText(mRecipes->itemData(row).toString());
    });
    connect(mRecipe, &QPlainTextEdit::textChanged, this, &EnvironmentPresetDialog::invalidate);
    connect(mPalette, &QPlainTextEdit::textChanged, this, &EnvironmentPresetDialog::invalidate);
    connect(mSeed, &QLineEdit::textChanged, this, &EnvironmentPresetDialog::invalidate);
    invalidate();
    Project draft{};
    if (readSelection(WriteSelection(source.Project), draft) == true)
    {
        setDraft(foundation::Move(draft));
    }
}

void EnvironmentPresetDialog::invalidate()
{
    mApply->setEnabled(false);
    mSave->setEnabled(false);
    mReport->setPlainText(mChanges + QStringLiteral("Choose Check preset to review the changes."));
}

bool EnvironmentPresetDialog::showFailure(const QString& message)
{
    invalidate();
    mReport->setPlainText(message + (mChanges.isEmpty() == true ? QString() : QStringLiteral("\n\n") + mChanges));
    return false;
}

bool EnvironmentPresetDialog::reportFindings(const packs::PackFindings& findings)
{
    return showFailure(findings.Items.IsEmpty() == true
                           ? QStringLiteral("Cannot prepare the preset. Free memory and retry.")
                           : DescribeFindings(findings));
}

QString EnvironmentPresetDialog::GetReport() const
{
    return mReport->toPlainText();
}

bool EnvironmentPresetDialog::readSelection(const QByteArray& bytes, Project& outProject)
{
    packs::PackFindings findings{};
    if (bytes.isEmpty() == true || static_cast<usize>(bytes.size()) > packs::MAX_ENVIRONMENT_SOURCE_BYTES)
    {
        return showFailure(QStringLiteral("The preset is empty or too large. Choose a nonempty source up to %1 bytes.")
                               .arg(packs::MAX_ENVIRONMENT_SOURCE_BYTES));
    }
    if (packs::TryReadEnvironmentProject(ViewBytes(bytes), outProject, findings) != packs::PackStatus::Success)
    {
        return reportFindings(findings);
    }
    return true;
}

bool EnvironmentPresetDialog::resolve(const Project& project, Resolution& outResolution)
{
    packs::PackFindings findings{};
    if (packs::ResolveEnvironment(ViewBytes(mRoot.toUtf8()), project, mPacks, outResolution, findings) !=
        packs::PackStatus::Success)
    {
        return reportFindings(findings);
    }
    mWarnings = DescribeFindings(findings);
    return true;
}

bool EnvironmentPresetDialog::setDraft(Project project)
{
    adoptDraft(foundation::Move(project));
    Resolution resolution{};
    if (resolve(mDraft, resolution) == false)
    {
        return false;
    }
    populateRecipes(resolution);
    return Preview();
}

void EnvironmentPresetDialog::adoptDraft(Project project)
{
    mDraft = foundation::Move(project);
    mHasDraft = true;
    mSeed->setText(QString::number(mDraft.Seed));
    mPalette->setPlainText(ToQString(mDraft.PaletteSource.GetView()));
    mRecipe->setPlainText(ToQString(mDraft.RecipeSource.GetView()));
    mRecipes->clear();
}

void EnvironmentPresetDialog::populateRecipes(const Resolution& resolution)
{
    for (const packs::EnvironmentOutputFile& file : resolution.Files)
    {
        if (file.Path.View().ends_with(procedural::BIOME_RECIPE_SUFFIX) == true)
        {
            mRecipes->addItem(ToQString(file.Path.View()), QString::fromUtf8(CopyBytes(file.Bytes)));
        }
    }
    if (mRecipe->toPlainText().isEmpty() == true && mRecipes->count() == 1)
    {
        mRecipe->setPlainText(mRecipes->itemData(0).toString());
    }
    else
    {
        mRecipes->setCurrentIndex(-1);
        mRecipes->setPlaceholderText(QStringLiteral("Choose pack recipe…"));
    }
}

bool EnvironmentPresetDialog::ImportPreset(const QString& path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false ||
        file.size() > static_cast<qint64>(packs::MAX_ENVIRONMENT_SOURCE_BYTES))
    {
        return showFailure(
            QStringLiteral("Cannot read the preset. Choose a readable preset within the project source limit."));
    }
    Project imported{};
    const QByteArray bytes = file.read(static_cast<qint64>(packs::MAX_ENVIRONMENT_SOURCE_BYTES) + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() != file.size())
    {
        return showFailure(QStringLiteral("Could not read the full preset. Restore it and import again."));
    }
    if (readSelection(bytes, imported) == false)
    {
        return false;
    }
    if (imported.Pins.IsEmpty() == true || imported.RecipeSource.IsEmpty() == true || imported.Palette.Length != 0)
    {
        return showFailure(
            QStringLiteral("Choose a saved preset with exact pack pins, an embedded recipe and no external palette."));
    }
    const Project& local = mSource.Project;
    const auto hasSameId = [](const auto& left, const auto& right) { return left.Id.GetView() == right.Id.GetView(); };
    const auto hasSamePath = // ludus-style: inferred-type: closure
        [](const content::ResourcePath& left, const content::ResourcePath& right) {
            return left.View() == right.View();
        };
    imported.Palette = local.Palette;
    if (MergePalette(local.PaletteSource.GetView(), imported.PaletteSource) == false ||
        MergeLocalOverrides(local.Materials,
                            imported.Materials,
                            [](const packs::PackMeshMaterial& left, const packs::PackMeshMaterial& right) {
                                return left.Mesh.View() == right.Mesh.View();
                            }) == false ||
        MergeLocalOverrides(local.Audio, imported.Audio, hasSameId) == false ||
        MergeLocalOverrides(local.Climates, imported.Climates, hasSameId) == false ||
        MergeLocalOverrides(local.Kits, imported.Kits, hasSamePath) == false ||
        MergeLocalOverrides(local.Assemblies, imported.Assemblies, hasSamePath) == false)
    {
        return showFailure(QStringLiteral("Cannot merge overrides. Check both palettes and available memory."));
    }
    // Preflight the entire candidate before touching the editors, their undo history or an upgrade in progress.
    Resolution resolution{};
    QString summary;
    if (resolve(imported, resolution) == false || checkPreset(imported, resolution, {}, summary) == false)
    {
        return false;
    }
    mPreviousPackAssets.clear();
    mChanges = QStringLiteral(
                   "Import %1. Replace the recipe and pack selection, keeping local overrides by slot, mesh and cue.\n")
                   .arg(QFileInfo(path).fileName());
    adoptDraft(foundation::Move(imported));
    populateRecipes(resolution);
    showPreview(summary);
    return true;
}

bool EnvironmentPresetDialog::updateSources()
{
    if (mHasDraft == false || mRecipe->toPlainText().trimmed().isEmpty() == true)
    {
        return showFailure(QStringLiteral("Select a pack with a recipe, choose its recipe or import a saved preset."));
    }
    const QByteArray seed = mSeed->text().toUtf8();
    if (foundation::ParseUint64(seed.constData(), static_cast<usize>(seed.size()), mDraft.Seed) !=
        foundation::NumberParseStatus::Success)
    {
        return showFailure(QStringLiteral("Enter a whole seed between 0 and 18446744073709551615."));
    }
    if (mDraft.RecipeSource.TryAssign(ViewBytes(mRecipe->toPlainText().toUtf8())) != StringStatus::Ok ||
        mDraft.PaletteSource.TryAssign(ViewBytes(mPalette->toPlainText().toUtf8())) != StringStatus::Ok)
    {
        return showFailure(QStringLiteral("Free memory and check the preset again."));
    }
    return true;
}

bool EnvironmentPresetDialog::Preview()
{
    Resolution resolution{};
    if (updateSources() == false || resolve(mDraft, resolution) == false)
    {
        return false;
    }
    QString summary;
    if (checkPreset(mDraft, resolution, mPreviousPackAssets, summary) == false)
    {
        return false;
    }
    showPreview(summary);
    return true;
}

bool EnvironmentPresetDialog::checkPreset(Project& inoutProject,
                                          const Resolution& resolution,
                                          const QSet<QString>& previousPackAssets,
                                          QString& outSummary)
{
    QStringList summary;
    if (mWarnings.isEmpty() == false)
    {
        summary.append(mWarnings);
    }
    summary.append(QStringLiteral("Profile %1").arg(ToQString(inoutProject.Profile.GetView())));
    Array<packs::EnvironmentPackPin> pins;
    for (const packs::ResolvedEnvironmentPack& pack : resolution.Packs)
    {
        summary.append(DescribeVersion(pack.Id, pack.Version));
        if (pins.TryAdd({ .Id = pack.Id, .Version = pack.Version, .PackDigest = pack.PackDigest }) == false)
        {
            return showFailure(QStringLiteral("Free memory and check the preset again."));
        }
    }
    inoutProject.Pins.Swap(pins);
    packs::EnvironmentProjectSource candidate{};
    candidate.HasFile = mSource.HasFile;
    candidate.SourceDigest = mSource.SourceDigest;
    if (readSelection(WriteSelection(inoutProject), candidate.Project) == false)
    {
        return false;
    }
    packs::PackFindings findings{};
    if (packs::InstallEnvironment(ViewBytes(mRoot.toUtf8()),
                                  resolution,
                                  &candidate,
                                  packs::EnvironmentInstallMode::Check,
                                  findings) != packs::PackStatus::Success)
    {
        return reportFindings(findings);
    }
    const QJsonObject lock = GetLock(resolution);
    // A pack mesh may remain in the local catalog for existing Worlds. Do not turn a removed pack
    // asset into a project override merely because that stale copy still resolves on this machine.
    if (previousPackAssets.isEmpty() == false)
    {
        for (const QJsonValue& binding : lock.value(QStringLiteral("bindings")).toArray())
        {
            for (const QJsonValue& asset : binding.toObject().value(QStringLiteral("assets")).toArray())
            {
                const QJsonObject record = asset.toObject();
                const QString id = record.value(QStringLiteral("resource")).toString();
                if (record.value(QStringLiteral("source")).toString() == QStringLiteral("project") &&
                    previousPackAssets.contains(id) == true)
                {
                    return showFailure(QStringLiteral("%1 was supplied by the previous pack. Remap this override to a "
                                                      "current resource or cancel.")
                                           .arg(id));
                }
            }
        }
    }
    summary.append(QStringLiteral("\nResolved bindings"));
    summary.append(ListAssets(lock));
    summary.append(QStringLiteral("\nCredits"));
    for (const QJsonValue& credit : lock.value(QStringLiteral("credits")).toArray())
    {
        const QJsonObject record = credit.toObject();
        summary.append(QStringLiteral("%1 — %2 (%3, %4)")
                           .arg(record.value(QStringLiteral("title")).toString(),
                                record.value(QStringLiteral("attribution")).toString(),
                                record.value(QStringLiteral("license")).toString(),
                                record.value(QStringLiteral("redistribution")).toString()));
    }
    outSummary = summary.join(QLatin1Char('\n'));
    return true;
}

void EnvironmentPresetDialog::showPreview(const QString& summary)
{
    mReport->setPlainText(mChanges + summary);
    mApply->setEnabled(true);
    mSave->setEnabled(true);
}

bool EnvironmentPresetDialog::makePortable(Project& outProject)
{
    if (readSelection(WriteSelection(mDraft), outProject) == false)
    {
        return false;
    }
    if (outProject.Palette.Length > 0)
    {
        content::Bytes bytes;
        if (content::ReadFile(ViewBytes(mRoot.toUtf8()),
                              outProject.Palette.View(),
                              procedural::MAX_BIOME_SOURCE_BYTES,
                              bytes) != content::Status::Ok ||
            MergePalette(bytes.String(), outProject.PaletteSource) == false)
        {
            return showFailure(QStringLiteral("Restore the local palette before saving the preset."));
        }
        outProject.Palette = {};
    }
    return true;
}

bool EnvironmentPresetDialog::SavePreset(const QString& path)
{
    Project project{};
    Resolution resolution{};
    if (Preview() == false || makePortable(project) == false || resolve(project, resolution) == false)
    {
        return false;
    }
    const QByteArray bytes = WriteSelection(project);
    QSaveFile file(path);
    if (path.endsWith(QStringLiteral(".environmentpreset.json")) == false || bytes.isEmpty() == true ||
        file.open(QIODevice::WriteOnly) == false || file.write(bytes) != bytes.size() || file.commit() == false)
    {
        return showFailure(
            QStringLiteral("Choose a writable *.environmentpreset.json file and check the preset size."));
    }
    mReport->setPlainText(
        QStringLiteral("Saved %1. Share its libraries and any project-only assets and kit files with it.\n")
            .arg(QFileInfo(path).fileName()) +
        mReport->toPlainText());
    return true;
}

packs::EnvironmentProject EnvironmentPresetDialog::TakeSelection()
{
    return foundation::Move(mDraft);
}

bool EnvironmentPresetDialog::PreviewUpgrade()
{
    if (updateSources() == false)
    {
        return false;
    }
    Project selection{};
    selection.Profile = mDraft.Profile;
    if (selection.Packs.TryAddRange(mDraft.Packs.AsView()) == false)
    {
        return showFailure(QStringLiteral("Free memory and preview the upgrade again."));
    }
    // Compare against the installed lock even when the previous library is no longer available.
    QJsonObject before;
    content::Bytes installed;
    const QString lockPath =
        ToQString(packs::ENVIRONMENT_DIRECTORY) + QLatin1Char('/') + ToQString(packs::ENVIRONMENT_LOCK_FILE);
    if (content::ReadFile(ViewBytes(mRoot.toUtf8()),
                          ViewBytes(lockPath.toUtf8()),
                          packs::MAX_ENVIRONMENT_SOURCE_BYTES,
                          installed) == content::Status::Ok)
    {
        before = QJsonDocument::fromJson(QByteArray::fromRawData(installed.String().data(),
                                                                 static_cast<qsizetype>(installed.String().size())))
                     .object();
    }
    else
    {
        Resolution original{};
        if (resolve(mDraft, original) == true)
        {
            before = GetLock(original);
        }
    }
    for (packs::PackRequirement& requirement : selection.Packs)
    {
        for (const packs::EnvironmentPackEntry& available : mPacks.Packs)
        {
            if (available.Manifest.Id.GetView() == requirement.Id.GetView() &&
                packs::IsPackVersionLess(requirement.Minimum, available.Manifest.Version) == true)
            {
                requirement.Minimum = available.Manifest.Version;
            }
        }
    }
    // Resolve defaults first. A material override that still names an old mesh must not hide its replacement.
    Resolution upgraded{};
    packs::PackFindings findings{};
    if (packs::ResolveEnvironment(ViewBytes(mRoot.toUtf8()),
                                  selection,
                                  mPacks,
                                  upgraded,
                                  findings,
                                  packs::EnvironmentVersionPreference::Newest) != packs::PackStatus::Success)
    {
        return reportFindings(findings);
    }
    for (const packs::ResolvedEnvironmentPack& pack : upgraded.Packs)
    {
        for (const packs::EnvironmentPackPin& pin : mDraft.Pins)
        {
            if (pack.Id.GetView() == pin.Id.GetView() &&
                (packs::IsPackVersionLess(pack.Version, pin.Version) == true ||
                 (pin.Version == pack.Version && (pin.PackDigest == pack.PackDigest) == false)))
            {
                return showFailure(QStringLiteral("Restore %1 or add a newer release. An upgrade cannot replace a pin "
                                                  "with older or modified content.")
                                       .arg(DescribeVersion(pin.Id, pin.Version)));
            }
        }
        if (selection.Pins.TryAdd({ .Id = pack.Id, .Version = pack.Version, .PackDigest = pack.PackDigest }) == false)
        {
            return showFailure(QStringLiteral("Free memory and preview the upgrade again."));
        }
    }
    QStringList changes;
    for (const QJsonValue& item : before.value(QStringLiteral("packs")).toArray())
    {
        const QJsonObject pack = item.toObject();
        changes.append(
            QStringLiteral("Previous %1 %2")
                .arg(pack.value(QStringLiteral("id")).toString(), pack.value(QStringLiteral("version")).toString()));
    }
    for (const packs::ResolvedEnvironmentPack& pack : upgraded.Packs)
    {
        changes.append(QStringLiteral("Proposed %1").arg(DescribeVersion(pack.Id, pack.Version)));
    }
    mPreviousPackAssets.clear();
    for (const QString& catalog : {QStringLiteral("resources"), QStringLiteral("audio")})
    {
        for (const QJsonValue& record : before.value(catalog).toArray())
        {
            mPreviousPackAssets.insert(record.toObject().value(QStringLiteral("id")).toString());
        }
    }
    const QStringList previous = ListAssets(before);
    const QStringList proposed = ListAssets(GetLock(upgraded));
    for (const QString& binding : previous)
    {
        if (proposed.contains(binding) == false)
        {
            changes.append(QStringLiteral("Absent from new defaults — %1").arg(binding));
        }
    }
    for (const QString& binding : proposed)
    {
        if (previous.contains(binding) == false)
        {
            changes.append(QStringLiteral("New default — %1").arg(binding));
        }
    }
    mChanges = changes.join(QLatin1Char('\n')) + QLatin1Char('\n');
    mDraft.Packs.Swap(selection.Packs);
    mDraft.Pins.Swap(selection.Pins);
    return Preview();
}

bool EnvironmentPresetDialog::RemapAsset(const QString& previous, const QString& replacement)
{
    if (previous == replacement || content::ValidId(ViewBytes(previous.toUtf8())) == false ||
        content::ValidId(ViewBytes(replacement.toUtf8())) == false)
    {
        return showFailure(QStringLiteral("Enter two distinct resource IDs from the preview."));
    }
    Project project{};
    if (updateSources() == false || makePortable(project) == false)
    {
        return false;
    }
    bool hasChanged = false;
    content::ResourceId resource{};
    if (resource.Set(ViewBytes(replacement.toUtf8())) == false)
    {
        return showFailure(QStringLiteral("Choose a shorter resource ID from the new release."));
    }
    const auto replace = [&](content::ResourceId& inoutResource) {
        if (ToQString(inoutResource.View()) == previous)
        {
            inoutResource = resource;
            hasChanged = true;
        }
    };
    for (packs::PackMeshMaterial& entry : project.Materials)
    {
        replace(entry.Mesh);
        replace(entry.Material);
    }
    for (packs::PackAudio& cue : project.Audio)
    {
        replace(cue.Resource);
    }
    if (project.PaletteSource.IsEmpty() == false)
    {
        procedural::BiomePalette palette{};
        procedural::BiomeSourceReport report{};
        if (procedural::TryReadBiomePaletteSource(project.PaletteSource.GetView(), palette, report) !=
            procedural::BiomeStatus::Success)
        {
            return showFailure(QStringLiteral("Correct the palette JSON before remapping."));
        }
        for (procedural::BiomePaletteBinding& binding : palette.Bindings)
        {
            for (procedural::BiomePaletteAsset& asset : binding.Assets)
            {
                replace(asset.Resource);
            }
        }
        Array<uint8> bytes;
        if (procedural::TryWriteBiomePaletteSource(palette, bytes) != procedural::BiomeStatus::Success ||
            project.PaletteSource.TryAssign(ViewBytes(CopyBytes(bytes))) != StringStatus::Ok)
        {
            return showFailure(QStringLiteral("Check the palette size and free memory before remapping."));
        }
    }
    if (hasChanged == false)
    {
        return showFailure(
            QStringLiteral("No override uses that ID. Pack defaults follow the new release automatically."));
    }
    mChanges += QStringLiteral("Remap %1 → %2 in the draft overrides.\n").arg(previous, replacement);
    if (mDraft.Palette.Length > 0)
    {
        mChanges += QStringLiteral("The draft embeds the local palette. The original file stays unchanged.\n");
    }
    return setDraft(foundation::Move(project));
}
} // namespace ludus::editor
