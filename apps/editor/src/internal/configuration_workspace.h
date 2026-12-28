#pragma once

#include "internal/project_configuration.h"

#include <ludus/foundation/config/config.hpp>

#include <QByteArray>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QTableWidget;
QT_END_NAMESPACE

namespace ludus::runtime::configuration
{
struct SchemaEntry;
}

namespace ludus::editor
{
// Private offline authoring workspace. It edits one explicitly selected engine
// schema (GameHost by default), never accesses a running game, and saves only
// explicit preference overrides.
class ConfigurationWorkspace final : public QWidget
{
    Q_OBJECT
public:
    explicit ConfigurationWorkspace(QWidget* parent = nullptr);
    ~ConfigurationWorkspace() override;
    [[nodiscard]] bool Load(const QString& path, foundation::config::Layer layer);
    [[nodiscard]] bool SavePreferences(const QString& path);
    // Save the applied preference draft; the separate Apply command owns the
    // value-entry buffer. Reuse the last path, or request one on the first save.
    void Save(bool choosePath = false);
    [[nodiscard]] bool Edit(std::string_view name, const QString& text, bool reset = false);
    [[nodiscard]] bool ConfirmDiscard();
    [[nodiscard]] bool ConfirmProjectSwitch(const QString& descriptor);
#if !defined(Q_OS_WASM)
    void RefreshAfterRecook();
    // Project binding is read-only. The caller confirms discard before switching projects.
    void SetProject(const QString& descriptor, const QString& python, const QString& toolingRoot);
    // Exercise the same saved-file transaction as the workspace Save action.
    void FailNextPreferenceCommitForTest() noexcept
    {
        mShouldFailPreferenceCommit = true;
    }
#endif
    // Replace the preview with an empty context for `identity`. Asks before
    // discarding unsaved preferences; returns false when cancelled or unknown.
    [[nodiscard]] bool SelectSchema(std::string_view identity);
    [[nodiscard]] std::string_view GetSchemaIdentity() const noexcept;
    [[nodiscard]] bool Dirty() const noexcept
    {
        return Dirty_;
    }
    [[nodiscard]] const foundation::config::Context* Preview() const noexcept
    {
        return Context_;
    }

Q_SIGNALS:
    void OpenManifestRequested(const QString& path);
    void ConfigurationValidatorChanged(const QString& path);
    void ProjectStatusChanged(const QString& message);

private:
    void Render();
#if !defined(Q_OS_WASM)
    void addProjectControls();
    void updateProjectControls();
    void setProjectStatus(const QString& message);
    void openManifest();
    void cookStartup();
    void startProjectTool(const QStringList& arguments);
    void loadCookedStartup();
    void readSelectionNames();
    void updateChoices(const QByteArray& bytes);
    void loadSavedProjectPreferences();
    void cancelProjectTool();
    ProjectConfigurationPaths mProjectPaths;
    QString mPython;
    QString mToolingRoot;
    QString mValidator;
    QProcess* mProjectToolOrNull = nullptr;
    QWidget* mProjectControlsOrNull = nullptr;
    QLabel* mProjectStatusOrNull = nullptr;
    QComboBox* mProfileOrNull = nullptr;
    QComboBox* mDeviceOrNull = nullptr;
    QComboBox* mQualityOrNull = nullptr;
    QPushButton* mCookOrNull = nullptr;
    QPushButton* mRefreshOrNull = nullptr;
    QPushButton* mManifestOrNull = nullptr;
    bool mIsProjectConfigured = false;
    bool mShouldFailPreferenceCommit = false;
#endif
    QLabel* mDescriptionOrNull = nullptr;
    QPushButton* mLoadProjectOrNull = nullptr;
    QPushButton* mLoadPreferencesOrNull = nullptr;
    QPushButton* mSaveOrNull = nullptr;
    [[nodiscard]] bool resetContext(const runtime::configuration::SchemaEntry& schema);
    bool Report(foundation::config::Status status, const foundation::config::Diagnostic& error = {});
    foundation::config::Context* Context_ = nullptr;
    const runtime::configuration::SchemaEntry* mSchemaOrNull = nullptr;
    QComboBox* mSchemaSelectorOrNull = nullptr;
    QTableWidget* Table_ = nullptr;
    QLineEdit* Value_ = nullptr;
    QLabel* Status_ = nullptr;
    QString PreferencePath_;
    QByteArray PreferenceStamp_;
    bool Dirty_ = false;
};
} // namespace ludus::editor
