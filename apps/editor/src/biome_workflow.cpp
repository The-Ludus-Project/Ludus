#include "internal/biome_workflow.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/array.hpp>

#include <QAbstractButton>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QTextCursor>
#include <QVBoxLayout>

#include <string_view>

namespace ludus::editor
{
namespace
{
namespace procedural = content::procedural;
using foundation::Array;
using foundation::int32;
using foundation::uint8;
using foundation::usize;

constexpr int32 DIALOG_WIDTH = 1040;
constexpr int32 DIALOG_HEIGHT = 720;
/// Relative stretch of the source list beside the text editor.
constexpr int32 SOURCE_LIST_STRETCH = 1;
/// Relative stretch of the text editor beside the source list.
constexpr int32 EDITOR_STRETCH = 3;
/// Most palettes one project scan loads; a project normally has one.
constexpr qsizetype MAX_PALETTE_SOURCES = 64;
/// Hexadecimal digits of the library digest shown in the status line.
constexpr qsizetype SHOWN_DIGEST_DIGITS = 16;
/// The project's asset catalog, relative to its root.
constexpr std::string_view CATALOG_PATH = "assets/catalog.json";

[[nodiscard]] QString ToQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

[[nodiscard]] QByteArray ToByteArray(const Array<uint8>& bytes)
{
    return QByteArray(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
}

[[nodiscard]] std::string_view ToView(const QByteArray& bytes)
{
    return std::string_view(bytes.constData(), static_cast<usize>(bytes.size()));
}

[[nodiscard]] bool TryReadFileBytes(const QString& path, qint64 cap, QByteArray& outBytes)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false || file.size() > cap)
    {
        return false;
    }
    outBytes = file.readAll();
    return true;
}

/// Hidden folders and build output never hold authored biome sources.
[[nodiscard]] bool IsScannedPath(const QString& relativePath)
{
    const QStringList parts = relativePath.split(QLatin1Char('/'));
    for (qsizetype i = 0; i + 1 < parts.size(); ++i)
    {
        if (parts[i].startsWith(QLatin1Char('.')) == true ||
            (i == 0 && (parts[i] == QStringLiteral("out") || parts[i] == QStringLiteral("build"))))
        {
            return false;
        }
    }
    return true;
}

/// Read every definition source in order. Unreadable ones become read-failure findings when outFailuresOrNull is set.
[[nodiscard]] bool ReadDefinitions(const QList<BiomeWorkflow::Source>& sources,
                                   Array<procedural::BiomeDefinition>& outDefinitions,
                                   QList<qsizetype>& outSourceIndices,
                                   QList<BiomeWorkflow::Finding>* outFailuresOrNull)
{
    for (qsizetype i = 0; i < sources.size(); ++i)
    {
        if (sources[i].IsPalette == true)
        {
            continue;
        }
        const QByteArray text = sources[i].Text.toUtf8();
        procedural::BiomeDefinition definition;
        procedural::BiomeSourceReport report;
        if (procedural::TryReadBiomeDefinitionSource(ToView(text), definition, report) !=
            procedural::BiomeStatus::Success)
        {
            if (outFailuresOrNull != nullptr)
            {
                outFailuresOrNull->append({ .Diagnostic = report.Failure, .SourceIndex = i, .IsReadFailure = true });
            }
            continue;
        }
        if (outDefinitions.TryAdd(definition) == false)
        {
            return false;
        }
        outSourceIndices.append(i);
    }
    return true;
}

[[nodiscard]] QString DescribeDigest(const procedural::GenerationDigest& digest)
{
    const QByteArray bytes(reinterpret_cast<const char*>(digest.Data), static_cast<qsizetype>(sizeof(digest.Data)));
    return QString::fromLatin1(bytes.toHex().left(SHOWN_DIGEST_DIGITS));
}
} // namespace

BiomeWorkflow::BiomeWorkflow(QWidget* parentOrNull, const QString& projectRoot)
    : QDialog(parentOrNull), mProjectRoot(projectRoot), mSourceList(new QListWidget(this)),
      mEditor(new QPlainTextEdit(this)), mFindingList(new QListWidget(this)), mStatus(new QLabel(this))
{
    setWindowTitle(QStringLiteral("Biome Definitions"));
    setObjectName(QStringLiteral("biomeWorkflow"));
    resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    mSourceList->setObjectName(QStringLiteral("biomeSources"));
    mEditor->setObjectName(QStringLiteral("biomeSourceText"));
    mEditor->setLineWrapMode(QPlainTextEdit::NoWrap);
    mFindingList->setObjectName(QStringLiteral("biomeFindings"));
    mFindingList->setWordWrap(true);
    mStatus->setObjectName(QStringLiteral("biomeStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);

    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* sources = new QHBoxLayout();
    sources->addWidget(mSourceList, SOURCE_LIST_STRETCH);
    sources->addWidget(mEditor, EDITOR_STRETCH);
    layout->addLayout(sources, EDITOR_STRETCH);
    layout->addWidget(mFindingList, SOURCE_LIST_STRETCH);
    layout->addWidget(mStatus);
    QHBoxLayout* commands = new QHBoxLayout();
    QPushButton* addFolder = new QPushButton(QStringLiteral("Add library folder…"), this);
    QPushButton* check = new QPushButton(QStringLiteral("Check"), this);
    QPushButton* repair = new QPushButton(QStringLiteral("Apply repair"), this);
    QPushButton* save = new QPushButton(QStringLiteral("Save"), this);
    QPushButton* close = new QPushButton(QStringLiteral("Close"), this);
    addFolder->setObjectName(QStringLiteral("biomeAddLibraryFolder"));
    check->setObjectName(QStringLiteral("biomeCheck"));
    repair->setObjectName(QStringLiteral("biomeApplyRepair"));
    save->setObjectName(QStringLiteral("biomeSave"));
    commands->addWidget(addFolder);
    commands->addStretch();
    commands->addWidget(check);
    commands->addWidget(repair);
    commands->addWidget(save);
    commands->addWidget(close);
    layout->addLayout(commands);

    connect(addFolder, &QPushButton::clicked, this, [this]() {
        const QString folder =
            QFileDialog::getExistingDirectory(this, QStringLiteral("Add biome library folder"), mProjectRoot);
        if (folder.isEmpty() == false)
        {
            AddLibraryFolder(folder);
        }
    });
    connect(check, &QPushButton::clicked, this, [this]() { CheckSources(); });
    connect(repair, &QPushButton::clicked, this, &BiomeWorkflow::applySelectedRepair);
    connect(mFindingList, &QListWidget::itemActivated, this, &BiomeWorkflow::applySelectedRepair);
    connect(save, &QPushButton::clicked, this, [this]() { SaveSelectedSource(); });
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(mSourceList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < mSources.size())
        {
            static_cast<void>(SelectSource(mSources[row].Path));
        }
    });
    connect(mEditor, &QPlainTextEdit::textChanged, this, [this]() {
        storeEditorText();
        refreshSourceList();
    });

    scanProject(projectRoot);
    if (mSources.isEmpty() == true)
    {
        setStatus(QStringLiteral("This project has no *.biome.json or *.biomepalette.json sources. Add a library "
                                 "folder, or create a definition file in the project and reopen this dialog."));
    }
}

bool BiomeWorkflow::AddLibraryFolder(const QString& folder)
{
    QStringList paths;
    QDirIterator iterator(folder, {QStringLiteral("*") + ToQString(procedural::BIOME_DEFINITION_SUFFIX)}, QDir::Files);
    while (iterator.hasNext() == true)
    {
        paths.append(iterator.next());
    }
    paths.sort();
    bool hasAdded = false;
    for (const QString& path : paths)
    {
        hasAdded = addSource(path, false) == true || hasAdded == true;
    }
    refreshSourceList();
    setStatus(hasAdded == true
                  ? QStringLiteral("Added %1 definitions from %2. Check to validate them with the project.")
                        .arg(paths.size())
                        .arg(QDir::toNativeSeparators(folder))
                  : QStringLiteral("%1 holds no new *.biome.json definitions.").arg(QDir::toNativeSeparators(folder)));
    return hasAdded;
}

QStringList BiomeWorkflow::GetSourcePaths() const
{
    QStringList paths;
    for (const Source& source : mSources)
    {
        paths.append(source.Path);
    }
    return paths;
}

bool BiomeWorkflow::SelectSource(const QString& path)
{
    storeEditorText();
    for (qsizetype i = 0; i < mSources.size(); ++i)
    {
        if (mSources[i].Path == path)
        {
            if (mSelected != i)
            {
                mSelected = i;
                const QSignalBlocker blocker(mEditor);
                mEditor->setPlainText(mSources[i].Text);
                const QSignalBlocker listBlocker(mSourceList);
                mSourceList->setCurrentRow(static_cast<int>(i));
            }
            return true;
        }
    }
    return false;
}

QString BiomeWorkflow::GetSourceText() const
{
    return mEditor->toPlainText();
}

void BiomeWorkflow::ReplaceSourceText(const QString& text)
{
    QTextCursor cursor(mEditor->document());
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.insertText(text);
    cursor.endEditBlock();
    storeEditorText();
}

int BiomeWorkflow::CheckSources()
{
    storeEditorText();
    mFindings.clear();
    Array<procedural::BiomeDefinition> definitions;
    QList<qsizetype> definitionSources;
    procedural::BiomeDiagnostics library;
    if (ReadDefinitions(mSources, definitions, definitionSources, &mFindings) == false ||
        procedural::ValidateBiomeLibrary(definitions, library) != procedural::BiomeStatus::Success)
    {
        showFindings();
        setStatus(QStringLiteral("The library exceeds %1 definitions or memory is unavailable; remove definitions "
                                 "and check again.")
                      .arg(procedural::MAX_BIOME_LIBRARY_DEFINITIONS));
        return -1;
    }
    for (const procedural::BiomeDiagnostic& diagnostic : library.Items)
    {
        const qsizetype source = diagnostic.Element < static_cast<usize>(definitionSources.size())
                                     ? definitionSources[static_cast<qsizetype>(diagnostic.Element)]
                                     : -1;
        mFindings.append({ .Diagnostic = diagnostic, .SourceIndex = source, .IsReadFailure = false });
    }

    Array<procedural::BiomeAssetRecord> inventory;
    bool hasInventory = false;
    QString inventoryFailure;
    for (qsizetype i = 0; i < mSources.size(); ++i)
    {
        if (mSources[i].IsPalette == false)
        {
            continue;
        }
        const QByteArray text = mSources[i].Text.toUtf8();
        procedural::BiomePalette palette;
        procedural::BiomeSourceReport report;
        if (procedural::TryReadBiomePaletteSource(ToView(text), palette, report) != procedural::BiomeStatus::Success)
        {
            mFindings.append({ .Diagnostic = report.Failure, .SourceIndex = i, .IsReadFailure = true });
            continue;
        }
        if (hasInventory == false && inventoryFailure.isEmpty() == true)
        {
            const QString catalogPath = QDir(mProjectRoot).filePath(ToQString(CATALOG_PATH));
            QByteArray catalog;
            procedural::BiomeSourceReport catalogReport;
            if (TryReadFileBytes(catalogPath,
                                 static_cast<qint64>(procedural::MAX_BIOME_CATALOG_SOURCE_BYTES),
                                 catalog) == false)
            {
                inventoryFailure = QStringLiteral("The project has no readable %1; import a mesh or material into "
                                                  "the project's Content to create it, then check again.")
                                       .arg(ToQString(CATALOG_PATH));
            }
            else if (procedural::TryReadBiomeAssetInventory(ToView(catalog), inventory, catalogReport) !=
                     procedural::BiomeStatus::Success)
            {
                inventoryFailure = QStringLiteral("%1: %2 %3")
                                       .arg(ToQString(CATALOG_PATH),
                                            ToQString(catalogReport.Failure.Property.GetView()),
                                            ToQString(catalogReport.Failure.Message.View()));
            }
            else
            {
                hasInventory = true;
            }
        }
        if (hasInventory == false)
        {
            procedural::BiomeDiagnostic missing;
            missing.Code = procedural::BiomeDiagnosticCode::MissingAsset;
            const QByteArray message =
                inventoryFailure.toUtf8().left(static_cast<qsizetype>(content::MAX_MESSAGE_BYTES));
            static_cast<void>(missing.Message.Set(ToView(message)));
            mFindings.append({ .Diagnostic = missing, .SourceIndex = i, .IsReadFailure = true });
            continue;
        }
        procedural::BiomeDiagnostics findings;
        if (procedural::ValidateBiomePalette(definitions, palette, inventory, findings) !=
            procedural::BiomeStatus::Success)
        {
            setStatus(QStringLiteral("A palette exceeds its bounds or memory is unavailable."));
            return -1;
        }
        for (const procedural::BiomeDiagnostic& diagnostic : findings.Items)
        {
            mFindings.append({ .Diagnostic = diagnostic, .SourceIndex = i, .IsReadFailure = false });
        }
    }
    showFindings();
    if (mFindings.isEmpty() == true)
    {
        setStatus(QStringLiteral("No findings in %1 definitions and their palettes. Library digest %2.")
                      .arg(definitions.GetSize())
                      .arg(DescribeDigest(procedural::ComputeBiomeLibraryDigest(definitions))));
    }
    else
    {
        setStatus(QStringLiteral("%1 findings. Select one and choose Apply repair, or edit the source and check "
                                 "again.")
                      .arg(mFindings.size()));
    }
    return static_cast<int>(mFindings.size());
}

const QList<BiomeWorkflow::Finding>& BiomeWorkflow::GetFindings() const
{
    return mFindings;
}

bool BiomeWorkflow::ApplyBiomeRepair(qsizetype row, BiomeRepairConsent consent)
{
    if (row < 0 || row >= mFindings.size())
    {
        return false;
    }
    const Finding finding = mFindings[row];
    const procedural::BiomeRepair& repair = finding.Diagnostic.Repair;
    if (finding.IsReadFailure == true || repair.Kind == procedural::BiomeRepairKind::None || finding.SourceIndex < 0)
    {
        setStatus(QStringLiteral("No automatic repair: %1").arg(ToQString(finding.Diagnostic.Message.View())));
        return false;
    }
    const QString file = QFileInfo(mSources[finding.SourceIndex].Path).fileName();
    if (repair.IsConfirmationRequired == true && consent == BiomeRepairConsent::Ask)
    {
        QMessageBox confirmation(this);
        confirmation.setObjectName(QStringLiteral("biomeRepairConfirmation"));
        confirmation.setIcon(QMessageBox::Question);
        confirmation.setWindowTitle(QStringLiteral("Apply biome repair?"));
        confirmation.setText(QStringLiteral("%1: %2\n\n%3\n\n%4\n\nUndo in the source editor reverts the repair; Save "
                                            "writes it.")
                                 .arg(file,
                                      ToQString(finding.Diagnostic.Property.GetView()),
                                      ToQString(finding.Diagnostic.Message.View()),
                                      ToQString(repair.Description.View())));
        QPushButton* accept = confirmation.addButton(QStringLiteral("Apply repair"), QMessageBox::AcceptRole);
        confirmation.addButton(QMessageBox::Cancel);
        confirmation.setDefaultButton(QMessageBox::Cancel);
        confirmation.exec();
        if (confirmation.clickedButton() != accept)
        {
            setStatus(QStringLiteral("Repair cancelled; the source is unchanged."));
            return false;
        }
    }

    Array<uint8> bytes;
    bool isRepaired = false;
    if (mSources[finding.SourceIndex].IsPalette == true)
    {
        const QByteArray text = mSources[finding.SourceIndex].Text.toUtf8();
        procedural::BiomePalette palette;
        procedural::BiomeSourceReport report;
        isRepaired =
            procedural::TryReadBiomePaletteSource(ToView(text), palette, report) == procedural::BiomeStatus::Success &&
            procedural::TryApplyBiomePaletteRepair(finding.Diagnostic, palette) == procedural::BiomeStatus::Success &&
            procedural::TryWriteBiomePaletteSource(palette, bytes) == procedural::BiomeStatus::Success;
    }
    else
    {
        Array<procedural::BiomeDefinition> definitions;
        QList<qsizetype> definitionSources;
        isRepaired = ReadDefinitions(mSources, definitions, definitionSources, nullptr) == true &&
                     finding.Diagnostic.Element < definitions.GetSize() &&
                     procedural::TryApplyBiomeDefinitionRepair(finding.Diagnostic, definitions) ==
                         procedural::BiomeStatus::Success &&
                     procedural::TryWriteBiomeDefinitionSource(definitions[finding.Diagnostic.Element], bytes) ==
                         procedural::BiomeStatus::Success;
    }
    if (isRepaired == false)
    {
        setStatus(QStringLiteral("The sources changed since the check, so the repair no longer applies. Check again."));
        return false;
    }
    static_cast<void>(SelectSource(mSources[finding.SourceIndex].Path));
    ReplaceSourceText(QString::fromUtf8(ToByteArray(bytes)));
    CheckSources();
    setStatus(QStringLiteral("%1: %2 Save to write it; Undo reverts it. %3")
                  .arg(file, ToQString(repair.Description.View()), mStatus->text()));
    return true;
}

bool BiomeWorkflow::SaveSelectedSource()
{
    storeEditorText();
    if (mSelected < 0)
    {
        setStatus(QStringLiteral("Select a source to save."));
        return false;
    }
    Source& source = mSources[mSelected];
    const QString file = QFileInfo(source.Path).fileName();
    const QByteArray text = source.Text.toUtf8();
    Array<uint8> bytes;
    procedural::BiomeSourceReport report;
    procedural::BiomeStatus status = procedural::BiomeStatus::Success;
    if (source.IsPalette == true)
    {
        procedural::BiomePalette palette;
        status = procedural::TryReadBiomePaletteSource(ToView(text), palette, report);
        if (status == procedural::BiomeStatus::Success)
        {
            status = procedural::TryWriteBiomePaletteSource(palette, bytes);
        }
    }
    else
    {
        procedural::BiomeDefinition definition;
        status = procedural::TryReadBiomeDefinitionSource(ToView(text), definition, report);
        if (status == procedural::BiomeStatus::Success)
        {
            status = procedural::TryWriteBiomeDefinitionSource(definition, bytes);
        }
    }
    if (status != procedural::BiomeStatus::Success)
    {
        setStatus(
            QStringLiteral("%1 was not saved: %2 %3")
                .arg(file, ToQString(report.Failure.Property.GetView()), ToQString(report.Failure.Message.View())));
        return false;
    }
    QByteArray onDisk;
    if (TryReadFileBytes(source.Path, static_cast<qint64>(procedural::MAX_BIOME_SOURCE_BYTES), onDisk) == false ||
        onDisk != source.SavedBytes)
    {
        setStatus(QStringLiteral("%1 changed on disk since it was loaded and was not saved. Copy your edits, reopen "
                                 "this dialog to load the file, and apply them again.")
                      .arg(file));
        return false;
    }
    const QByteArray canonical = ToByteArray(bytes);
    QSaveFile output(source.Path);
    if (output.open(QIODevice::WriteOnly) == false || output.write(canonical) != canonical.size() ||
        output.commit() == false)
    {
        setStatus(QStringLiteral("%1 could not be written: %2").arg(file, output.errorString()));
        return false;
    }
    source.SavedBytes = canonical;
    if (source.Text != QString::fromUtf8(canonical))
    {
        ReplaceSourceText(QString::fromUtf8(canonical));
    }
    refreshSourceList();
    setStatus(report.WasUpgraded == true
                  ? QStringLiteral("Saved %1, upgraded from schema %2.").arg(file).arg(report.SourceSchemaVersion)
                  : QStringLiteral("Saved %1.").arg(file));
    return true;
}

QString BiomeWorkflow::GetStatusText() const
{
    return mStatus->text();
}

void BiomeWorkflow::scanProject(const QString& projectRoot)
{
    QStringList definitions;
    QStringList palettes;
    const QDir root(projectRoot);
    QDirIterator iterator(projectRoot,
                          {QStringLiteral("*") + ToQString(procedural::BIOME_DEFINITION_SUFFIX),
                           QStringLiteral("*") + ToQString(procedural::BIOME_PALETTE_SUFFIX)},
                          QDir::Files,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext() == true)
    {
        const QString path = iterator.next();
        if (IsScannedPath(root.relativeFilePath(path)) == false)
        {
            continue;
        }
        (path.endsWith(ToQString(procedural::BIOME_PALETTE_SUFFIX)) == true ? palettes : definitions).append(path);
    }
    definitions.sort();
    palettes.sort();
    for (const QString& path : definitions)
    {
        static_cast<void>(addSource(path, false));
    }
    for (qsizetype i = 0; i < palettes.size() && i < MAX_PALETTE_SOURCES; ++i)
    {
        static_cast<void>(addSource(palettes[i], true));
    }
    refreshSourceList();
    if (mSources.isEmpty() == false)
    {
        static_cast<void>(SelectSource(mSources.front().Path));
    }
}

bool BiomeWorkflow::addSource(const QString& path, bool isPalette)
{
    const QString absolute = QFileInfo(path).absoluteFilePath();
    qsizetype definitionCount = 0;
    for (const Source& source : mSources)
    {
        if (source.Path == absolute)
        {
            return false;
        }
        definitionCount += source.IsPalette == true ? 0 : 1;
    }
    if (isPalette == false && definitionCount >= static_cast<qsizetype>(procedural::MAX_BIOME_LIBRARY_DEFINITIONS))
    {
        return false;
    }
    QByteArray bytes;
    if (TryReadFileBytes(absolute, static_cast<qint64>(procedural::MAX_BIOME_SOURCE_BYTES), bytes) == false)
    {
        return false;
    }
    mSources.append(
    {
        .Path = absolute,
        .IsPalette = isPalette,
        .SavedBytes = bytes,
        .Text = QString::fromUtf8(bytes),
    });
    return true;
}

void BiomeWorkflow::refreshSourceList()
{
    const QSignalBlocker blocker(mSourceList);
    const QDir root(mProjectRoot);
    if (mSourceList->count() != mSources.size())
    {
        mSourceList->clear();
        for (qsizetype i = 0; i < mSources.size(); ++i)
        {
            mSourceList->addItem(QString());
        }
    }
    for (qsizetype i = 0; i < mSources.size(); ++i)
    {
        const Source& source = mSources[i];
        const QString relative = root.relativeFilePath(source.Path);
        const bool isEdited = source.Text != QString::fromUtf8(source.SavedBytes);
        mSourceList->item(static_cast<int>(i))
            ->setText(QDir::toNativeSeparators(relative) + (isEdited == true ? QStringLiteral(" *") : QString()));
    }
    mSourceList->setCurrentRow(static_cast<int>(mSelected));
}

void BiomeWorkflow::storeEditorText()
{
    if (mSelected >= 0 && mSelected < mSources.size())
    {
        mSources[mSelected].Text = mEditor->toPlainText();
    }
}

void BiomeWorkflow::showFindings()
{
    mFindingList->clear();
    for (const Finding& finding : mFindings)
    {
        const procedural::BiomeDiagnostic& diagnostic = finding.Diagnostic;
        const QString file = finding.SourceIndex >= 0 ? QFileInfo(mSources[finding.SourceIndex].Path).fileName()
                                                      : QStringLiteral("library");
        QString text =
            diagnostic.Property.GetView().empty() == true
                ? QStringLiteral("%1: %2").arg(file, ToQString(diagnostic.Message.View()))
                : QStringLiteral("%1: %2: %3")
                      .arg(file, ToQString(diagnostic.Property.GetView()), ToQString(diagnostic.Message.View()));
        if (diagnostic.Repair.Kind != procedural::BiomeRepairKind::None)
        {
            text +=
                QStringLiteral("\nRepair%1: %2")
                    .arg(diagnostic.Repair.IsConfirmationRequired == true ? QStringLiteral(" (asks first)") : QString(),
                         ToQString(diagnostic.Repair.Description.View()));
        }
        mFindingList->addItem(text);
    }
    if (mFindings.isEmpty() == false)
    {
        mFindingList->setCurrentRow(0);
    }
}

void BiomeWorkflow::setStatus(const QString& text)
{
    mStatus->setText(text);
}

void BiomeWorkflow::applySelectedRepair()
{
    static_cast<void>(ApplyBiomeRepair(mFindingList->currentRow()));
}

void OpenBiomeWorkflow(QWidget& inoutParent, const QString& projectRoot)
{
    BiomeWorkflow* workflow = new BiomeWorkflow(&inoutParent, projectRoot);
    workflow->setAttribute(Qt::WA_DeleteOnClose);
    workflow->show();
}
} // namespace ludus::editor
