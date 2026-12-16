#pragma once

// Tools > Biome Definitions: author, check, repair, upgrade and save EG1 biome definitions (*.biome.json) and project
// palettes (*.biomepalette.json) with the engine's Ludus::ProceduralBiome reader, validator and canonical writer
// (docs/architecture/environment-generation.md#biome-definitions-eg1-implemented).

#include <ludus/foundation/base/types.h>

#include <ludus/content/procedural/biome/biome_definition.h>

#include <QByteArray>
#include <QDialog>
#include <QList>
#include <QString>
#include <QStringList>

class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

namespace ludus::editor
{
/// How ApplyBiomeRepair treats a repair that changes or removes authored data.
enum class BiomeRepairConsent : foundation::uint8
{
    Ask,     ///< Show a confirmation naming the change, with Cancel as the default.
    Granted, ///< The author already agreed, for example in a test or a batch action.
};

/// Modeless dialog that edits a project's biome sources as text and checks them with the engine.
///
/// The project root is scanned recursively for definitions and palettes; AddLibraryFolder adds the definitions of a
/// shared folder, so several projects can bind one library with their own palettes. A palette is checked against the
/// project's assets/catalog.json. Repairs and saves replace the source through the text editor, so Undo reverts them.
class BiomeWorkflow final : public QDialog
{
public:
    /// One definition or palette source and its unsaved text.
    struct Source final
    {
        QString Path;           ///< Absolute file path.
        bool IsPalette = false; ///< Whether the source is a palette rather than a definition.
        QByteArray SavedBytes;  ///< Bytes last read from or written to the file.
        QString Text;           ///< Current text; differs from SavedBytes when edited.
    };

    /// One finding of the last check.
    struct Finding final
    {
        content::procedural::BiomeDiagnostic Diagnostic; ///< Engine diagnostic, including its repair.
        qsizetype SourceIndex = -1;                      ///< Source the finding belongs to.
        bool IsReadFailure = false;                      ///< Whether the source could not be read at all.
    };

    /// @param parentOrNull Owner window, or nullptr in tests.
    /// @param projectRoot Project directory scanned for sources; its assets/catalog.json backs palette checks.
    BiomeWorkflow(QWidget* parentOrNull, const QString& projectRoot);

    /// Add every *.biome.json directly inside folder to the library. Returns false when none is found.
    bool AddLibraryFolder(const QString& folder);
    /// Absolute paths of the loaded sources, in display order.
    [[nodiscard]] QStringList GetSourcePaths() const;
    /// Show a loaded source in the text editor. Returns false when path is not loaded.
    bool SelectSource(const QString& path);
    /// Text of the selected source, including unsaved edits.
    [[nodiscard]] QString GetSourceText() const;
    /// Replace the selected source's text as one undoable edit.
    void ReplaceSourceText(const QString& text);
    /// Check every source together. Returns the number of findings, or -1 when the check could not run.
    int CheckSources();
    /// Findings of the last check, in the engine's canonical order.
    [[nodiscard]] const QList<Finding>& GetFindings() const;
    /// Apply the repair of finding row, then check again. Returns false when it has none, the author cancels or the
    /// sources changed since the check.
    bool ApplyBiomeRepair(qsizetype row, BiomeRepairConsent consent = BiomeRepairConsent::Ask);
    /// Save the selected source in canonical form, upgrading an older schema. Returns false when it cannot be read or
    /// the file changed on disk since it was loaded.
    bool SaveSelectedSource();
    /// Text of the status line: the last outcome and its next step.
    [[nodiscard]] QString GetStatusText() const;

private:
    void scanProject(const QString& projectRoot);
    bool addSource(const QString& path, bool isPalette);
    void refreshSourceList();
    void storeEditorText();
    void showFindings();
    void setStatus(const QString& text);
    void applySelectedRepair();

    QString mProjectRoot;
    QList<Source> mSources;
    QList<Finding> mFindings;
    qsizetype mSelected = -1;
    QListWidget* mSourceList;
    QPlainTextEdit* mEditor;
    QListWidget* mFindingList;
    QLabel* mStatus;
};

/// Open the Biome Definitions dialog for a project; it deletes itself on close.
void OpenBiomeWorkflow(QWidget& inoutParent, const QString& projectRoot);
} // namespace ludus::editor
