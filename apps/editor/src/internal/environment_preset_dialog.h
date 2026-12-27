#pragma once

#include <ludus/content/environment_pack/environment_install.h>

#include <QDialog>
#include <QSet>
#include <QString>

class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace ludus::editor
{
/// An isolated draft. Only TakeSelection after acceptance can change the parent dialog's selection.
class EnvironmentPresetDialog final : public QDialog
{
public:
    EnvironmentPresetDialog(QWidget* parentOrNull,
                            const QString& projectRoot,
                            const content::environment_pack::EnvironmentPackLibrary& library,
                            const content::environment_pack::EnvironmentProjectSource& source);

    bool ImportPreset(const QString& path);
    bool SavePreset(const QString& path);
    bool PreviewUpgrade();
    bool RemapAsset(const QString& previous, const QString& replacement);
    bool Preview();
    [[nodiscard]] content::environment_pack::EnvironmentProject TakeSelection();
    [[nodiscard]] QString GetReport() const;

private:
    using Project = content::environment_pack::EnvironmentProject;
    using Resolution = content::environment_pack::EnvironmentResolution;
    bool setDraft(Project project);
    void adoptDraft(Project project);
    void populateRecipes(const Resolution& resolution);
    bool checkPreset(Project& inoutProject,
                     const Resolution& resolution,
                     const QSet<QString>& previousPackAssets,
                     QString& outSummary);
    void showPreview(const QString& summary);
    bool updateSources();
    bool readSelection(const QByteArray& bytes, Project& outProject);
    bool makePortable(Project& outProject);
    bool resolve(const Project& project, Resolution& outResolution);
    bool showFailure(const QString& message);
    bool reportFindings(const content::environment_pack::PackFindings& findings);
    void invalidate();

    QString mRoot;
    const content::environment_pack::EnvironmentPackLibrary& mPacks;
    const content::environment_pack::EnvironmentProjectSource& mSource;
    Project mDraft;
    QString mChanges;
    QString mWarnings;
    QSet<QString> mPreviousPackAssets;
    QComboBox* mRecipes;
    QLineEdit* mSeed;
    QPlainTextEdit* mRecipe;
    QPlainTextEdit* mPalette;
    QPlainTextEdit* mReport;
    QPushButton* mApply;
    QPushButton* mSave;
    bool mHasDraft = false;
};
} // namespace ludus::editor
