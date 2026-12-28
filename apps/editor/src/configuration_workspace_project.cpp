#include "internal/configuration_workspace.h"

#if !defined(Q_OS_WASM)

#    include <ludus/foundation/base/core.h>
#    include <ludus/foundation/config/json.hpp>
#    include <ludus/runtime/configuration/host_options.hpp>
#    include <ludus/runtime/configuration/schema_catalog.hpp>

#    include <QComboBox>
#    include <QCoreApplication>
#    include <QDir>
#    include <QFile>
#    include <QFileDialog>
#    include <QFileInfo>
#    include <QFormLayout>
#    include <QJsonArray>
#    include <QJsonDocument>
#    include <QJsonObject>
#    include <QLabel>
#    include <QLayout>
#    include <QLineEdit>
#    include <QProcess>
#    include <QPushButton>
#    include <QStandardPaths>
#    include <QTimer>

#    include <new>

namespace ludus::editor
{
using namespace foundation::config;
namespace
{
constexpr int CONFIGURATION_TOOL_TIMEOUT_MILLISECONDS = 120'000;
constexpr qsizetype MAX_DIAGNOSTIC_BYTES = 4096;
constexpr int MAX_SELECTION_NAME_LENGTH = 64;
using runtime::configuration::HOST_SCHEMA;

class ConfigurationTool final : public QProcess
{
public:
    explicit ConfigurationTool(QObject* parent) : QProcess(parent) {}

    void ReadDiagnostic()
    {
        const QByteArray available = readAllStandardError();
        Diagnostic.append(available.first(qMin(available.size(), MAX_DIAGNOSTIC_BYTES - Diagnostic.size())));
    }

    QByteArray Diagnostic;
};

void SelectName(QComboBox* field, const QString& name)
{
    const int index = field->findText(name);
    field->setCurrentIndex(index);
    if (index < 0)
    {
        // Keep an undeclared draft visible so the author can correct it.
        field->setEditText(name);
    }
}

QString FindConfigurationValidator()
{
    const QString installedPath =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral(LUDUS_CONFIGURATION_VALIDATOR_NAME));
    if (QFileInfo(installedPath).isExecutable())
    {
        return installedPath;
    }
    const QString buildPath = QStringLiteral(LUDUS_CONFIGURATION_VALIDATOR);
    if (QFileInfo(buildPath).isExecutable())
    {
        return buildPath;
    }
    return QStandardPaths::findExecutable(QStringLiteral(LUDUS_CONFIGURATION_VALIDATOR_NAME));
}
} // namespace

void ConfigurationWorkspace::addProjectControls()
{
    mProjectControlsOrNull = new QWidget(this);
    QFormLayout* form = new QFormLayout(mProjectControlsOrNull);
    mManifestOrNull = new QPushButton(mProjectControlsOrNull);
    mManifestOrNull->setObjectName(QStringLiteral("configurationManifest"));
    form->addRow(mManifestOrNull);
    const auto addChoice = [this, form](const QString& name, const QString& label) {
        QComboBox* choice = new QComboBox(mProjectControlsOrNull);
        choice->setEditable(true);
        choice->setInsertPolicy(QComboBox::NoInsert);
        choice->lineEdit()->setMaxLength(MAX_SELECTION_NAME_LENGTH);
        choice->setObjectName(name);
        form->addRow(label, choice);
        return choice;
    };
    mProfileOrNull = addChoice(QStringLiteral("configurationProfile"), QStringLiteral("Profile"));
    mDeviceOrNull = addChoice(QStringLiteral("configurationDevice"), QStringLiteral("Device (optional)"));
    mQualityOrNull = addChoice(QStringLiteral("configurationQuality"), QStringLiteral("Quality (optional)"));
    mCookOrNull = new QPushButton(QStringLiteral("Cook Startup"), mProjectControlsOrNull);
    mCookOrNull->setObjectName(QStringLiteral("configurationCook"));
    mRefreshOrNull = new QPushButton(QStringLiteral("Reload Saved Inputs"), mProjectControlsOrNull);
    mRefreshOrNull->setObjectName(QStringLiteral("configurationRefresh"));
    form->addRow(mCookOrNull, mRefreshOrNull);
    mProjectStatusOrNull = new QLabel(mProjectControlsOrNull);
    mProjectStatusOrNull->setObjectName(QStringLiteral("configurationProjectStatus"));
    mProjectStatusOrNull->setWordWrap(true);
    mProjectStatusOrNull->setTextFormat(Qt::PlainText);
    form->addRow(mProjectStatusOrNull);
    layout()->addWidget(mProjectControlsOrNull);
    mProjectControlsOrNull->hide();

    connect(mManifestOrNull, &QPushButton::clicked, this, &ConfigurationWorkspace::openManifest);
    connect(mCookOrNull, &QPushButton::clicked, this, &ConfigurationWorkspace::cookStartup);
    connect(mRefreshOrNull, &QPushButton::clicked, this, [this]() {
        if (ConfirmDiscard() == true)
        {
            SetProject(QDir(mProjectPaths.Root).filePath(QStringLiteral("ludus.project.json")), mPython, mToolingRoot);
        }
    });
}

void ConfigurationWorkspace::SetProject(const QString& descriptor, const QString& python, const QString& toolingRoot)
{
    cancelProjectTool();
    const bool wasConfigured = mIsProjectConfigured;
    mProjectPaths.Root = descriptor.isEmpty() ? QString() : QFileInfo(descriptor).absolutePath();
    mPython = python;
    mToolingRoot = toolingRoot;
    mIsProjectConfigured = mProjectPaths.IsConfigured();
    updateProjectControls();
    if (mIsProjectConfigured == false && wasConfigured == false)
    {
        setProjectStatus(mProjectPaths.Root.isEmpty()
                             ? QString()
                             : QStringLiteral("Create a startup manifest to configure this project's GameHost."));
        return;
    }
    const runtime::configuration::SchemaEntry* schemaOrNull = runtime::configuration::FindSchemaOrNull(HOST_SCHEMA);
    if (schemaOrNull == nullptr || resetContext(*schemaOrNull) == false)
    {
        return;
    }
    if (mIsProjectConfigured == false)
    {
        setProjectStatus(mProjectPaths.Root.isEmpty()
                             ? QString()
                             : QStringLiteral("Create a startup manifest to configure this project's GameHost."));
        (void)Report(Status::Ok);
        return;
    }
    if (QFileInfo(mValidator).isExecutable() == false)
    {
        mValidator = FindConfigurationValidator();
    }
    Q_EMIT ConfigurationValidatorChanged(mValidator);
    updateChoices({});
    loadSavedProjectPreferences();
    readSelectionNames();
    startProjectTool({QStringLiteral("check")});
}

void ConfigurationWorkspace::updateProjectControls()
{
    const bool hasProject = mProjectPaths.Root.isEmpty() == false;
    const bool hasManifest = hasProject == true && QFileInfo::exists(mProjectPaths.Manifest()) == true;
    const bool isIdle = mProjectToolOrNull == nullptr;
    mProjectControlsOrNull->setVisible(hasProject);
    mSchemaSelectorOrNull->setVisible(mIsProjectConfigured == false);
    mLoadProjectOrNull->setVisible(mIsProjectConfigured == false);
    mLoadPreferencesOrNull->setVisible(mIsProjectConfigured == false);
    mSaveOrNull->setText(mIsProjectConfigured == true ? QStringLiteral("Save Project Preferences")
                                                      : QStringLiteral("Save sparse preferences…"));
    mDescriptionOrNull->setText(
        mIsProjectConfigured == true
            ? QStringLiteral("Preview the next GameHost launch. Cook Startup to publish the "
                             "selection and Save Project Preferences to publish the draft.")
            : QStringLiteral("Offline preview. Load a cooked configuration and edit preferences "
                             "for a future launch."));
    mManifestOrNull->setText(hasManifest == true ? QStringLiteral("Open Startup Manifest")
                                                 : QStringLiteral("Create Startup Manifest"));
    mManifestOrNull->setEnabled(isIdle);
    mCookOrNull->setEnabled(hasManifest == true && isIdle == true);
    mRefreshOrNull->setEnabled(hasProject == true && isIdle == true);
    mProfileOrNull->setEnabled(isIdle);
    mDeviceOrNull->setEnabled(isIdle);
    mQualityOrNull->setEnabled(isIdle);
}

void ConfigurationWorkspace::setProjectStatus(const QString& message)
{
    mProjectStatusOrNull->setText(message);
    Q_EMIT ProjectStatusChanged(message);
}

void ConfigurationWorkspace::openManifest()
{
    const QString path = mProjectPaths.Manifest();
    const QFileInfo manifest(path);
    const QFileInfo directory(manifest.absolutePath());
    if (manifest.isSymLink() || directory.isSymLink())
    {
        setProjectStatus(QStringLiteral("Replace the link at config/startup.toml or config with a "
                                        "project-owned path, then open the manifest again."));
        return;
    }
    if (manifest.exists() == false)
    {
        if (ConfirmDiscard() == false)
        {
            return;
        }
        // NewOnly atomically claims the name and cannot replace concurrently created authoring work.
        QFile file(path);
        const QByteArray initial = QByteArrayLiteral("version = 1\n# project = [\"game.toml\"]\n\n"
                                                     "[profiles.default]\nfiles = []\n");
        if (QDir(mProjectPaths.Root).mkpath(QStringLiteral("config")) == false ||
            file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == false)
        {
            setProjectStatus(QStringLiteral("Cannot create config/startup.toml. Make config writable "
                                            "or open the existing manifest."));
            return;
        }
        const bool hasWritten = file.write(initial) == initial.size() && file.flush();
        file.close();
        if (hasWritten == false)
        {
            (void)file.remove();
            setProjectStatus(QStringLiteral("Could not write the manifest. Free disk space, then retry."));
            return;
        }
        SetProject(QDir(mProjectPaths.Root).filePath(QStringLiteral("ludus.project.json")), mPython, mToolingRoot);
    }
    Q_EMIT OpenManifestRequested(path);
}

void ConfigurationWorkspace::RefreshAfterRecook()
{
    // Leave the pending preference layer in Context_. Only reload startup data.
    if (mIsProjectConfigured == true && mProjectToolOrNull == nullptr)
    {
        startProjectTool({QStringLiteral("check")});
    }
}

void ConfigurationWorkspace::updateChoices(const QByteArray& bytes)
{
    const QJsonObject choices = QJsonDocument::fromJson(bytes).object();
    const auto populate = [&choices](QComboBox* field, const QString& table, bool isOptional) {
        const QString draft = field->currentText();
        field->clear();
        if (isOptional == true)
        {
            field->addItem(QString());
        }
        const QJsonArray names = choices.value(table).toArray();
        for (const QJsonValue name : names)
        {
            field->addItem(name.toString());
        }
        SelectName(field, draft);
    };
    populate(mProfileOrNull, QStringLiteral("profiles"), false);
    populate(mDeviceOrNull, QStringLiteral("devices"), true);
    populate(mQualityOrNull, QStringLiteral("qualities"), true);
}

void ConfigurationWorkspace::readSelectionNames()
{
    QByteArray startup;
    QJsonObject selection;
    if (mProjectPaths.CanUseStateDirectory() == true &&
        ReadConfigurationBytes(mProjectPaths.Startup(), startup) == true)
    {
        selection = QJsonDocument::fromJson(startup).object().value(QStringLiteral("selection")).toObject();
    }
    const QString initial = mProfileOrNull->count() > 0 && mProfileOrNull->findText(QStringLiteral("default")) < 0
                                ? mProfileOrNull->itemText(0)
                                : QStringLiteral("default");
    SelectName(mProfileOrNull, selection.value(QStringLiteral("profile")).toString(initial));
    SelectName(mDeviceOrNull, selection.value(QStringLiteral("device")).toString());
    SelectName(mQualityOrNull, selection.value(QStringLiteral("quality")).toString());
}

void ConfigurationWorkspace::cookStartup()
{
    if (mProfileOrNull->currentText().trimmed().isEmpty())
    {
        setProjectStatus(QStringLiteral("Enter a Profile declared in config/startup.toml, then Cook Startup."));
        return;
    }
    if (QFileInfo(mValidator).isExecutable() == false)
    {
        mValidator = FindConfigurationValidator();
        if (mValidator.isEmpty())
        {
            mValidator =
                QFileDialog::getOpenFileName(this, QStringLiteral("Select ludus-config from the matching Ludus SDK"));
        }
        if (QFileInfo(mValidator).isExecutable() == false)
        {
            setProjectStatus(QStringLiteral("Build or install ludus-config, then select it when cooking."));
            return;
        }
    }
    Q_EMIT ConfigurationValidatorChanged(mValidator);
    QStringList arguments{QStringLiteral("cook"),
                          QStringLiteral("--validator"),
                          mValidator,
                          QStringLiteral("--profile=") + mProfileOrNull->currentText().trimmed()};
    if (mDeviceOrNull->currentText().trimmed().isEmpty() == false)
    {
        arguments.append(QStringLiteral("--device=") + mDeviceOrNull->currentText().trimmed());
    }
    if (mQualityOrNull->currentText().trimmed().isEmpty() == false)
    {
        arguments.append(QStringLiteral("--quality=") + mQualityOrNull->currentText().trimmed());
    }
    startProjectTool(arguments);
}

void ConfigurationWorkspace::startProjectTool(const QStringList& arguments)
{
    if (mProjectToolOrNull != nullptr)
    {
        return;
    }
    const QString source = QDir(mToolingRoot).filePath(QStringLiteral("scripts/python"));
    if (QFileInfo(mPython).isExecutable() == false ||
        QFileInfo::exists(QDir(source).filePath(QStringLiteral("ludus_tools/project_configuration.py"))) == false)
    {
        setProjectStatus(QStringLiteral("Project configuration tools are unavailable. Start the Editor "
                                        "with the Ludus tooling, then reload the saved inputs."));
        return;
    }
    ConfigurationTool* process = new ConfigurationTool(this);
    mProjectToolOrNull = process;
    process->setWorkingDirectory(source);
    updateProjectControls();
    const bool isCook = arguments.front() == QStringLiteral("cook");
    setProjectStatus(isCook == true ? QStringLiteral("Cooking startup configuration…")
                                    : QStringLiteral("Checking saved startup configuration…"));
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
        {
            mProjectToolOrNull = nullptr;
            process->deleteLater();
            updateProjectControls();
            setProjectStatus(QStringLiteral("Could not start the configuration tool. Check the Editor's "
                                            "Python installation, then retry."));
        }
    });
    connect(process, &QProcess::finished, this, [this, process, isCook](int code, QProcess::ExitStatus status) {
        mProjectToolOrNull = nullptr;
        process->deleteLater();
        updateProjectControls();
        updateChoices(process->readAllStandardOutput());
        if (status != QProcess::NormalExit || code != 0)
        {
            process->ReadDiagnostic();
            const QString detail = QString::fromUtf8(process->Diagnostic).trimmed();
            if (isCook == false)
            {
                readSelectionNames();
            }
            setProjectStatus(QStringLiteral("%1 %2").arg(
                detail,
                isCook == true ? QStringLiteral("Repair the input and retry Cook Startup.")
                               : QStringLiteral("Cook Startup to refresh the project's launch inputs.")));
            return;
        }
        readSelectionNames();
        loadCookedStartup();
    });
    connect(process, &QProcess::readyReadStandardError, process, &ConfigurationTool::ReadDiagnostic);
    QTimer::singleShot(CONFIGURATION_TOOL_TIMEOUT_MILLISECONDS, process, [process]() {
        if (process->state() != QProcess::NotRunning)
        {
            process->kill();
        }
    });
    QStringList invocation{QStringLiteral("-B"),
                           QStringLiteral("-m"),
                           QStringLiteral("ludus_tools.project_configuration"),
                           mProjectPaths.Root};
    invocation.append(QStringLiteral("--choices"));
    invocation.append(arguments);
    process->start(mPython, invocation);
}

void ConfigurationWorkspace::cancelProjectTool()
{
    if (mProjectToolOrNull == nullptr)
    {
        return;
    }
    QProcess* process = mProjectToolOrNull;
    mProjectToolOrNull = nullptr;
    disconnect(process, nullptr, this, nullptr);
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    if (process->state() == QProcess::NotRunning)
    {
        process->deleteLater();
    }
    else
    {
        process->kill();
    }
}

void ConfigurationWorkspace::loadSavedProjectPreferences()
{
    const QString path = mProjectPaths.Preferences();
    const QFileInfo entry(path);
    PreferencePath_ = path;
    if (mProjectPaths.CanUseStateDirectory() == false)
    {
        Status_->setText(QStringLiteral("Replace .ludus with a writable project directory and Reload Saved Inputs."));
        return;
    }
    if (entry.exists() == false && entry.isSymLink() == false)
    {
        Status_->setText(QStringLiteral("No saved preferences. Save to publish the next launch's overrides."));
        return;
    }
    if (Load(path, Layer::Preference) == false)
    {
        Status_->setText(QStringLiteral("Could not load %1. Repair the file, then Reload Saved Inputs.").arg(path));
    }
}

void ConfigurationWorkspace::loadCookedStartup()
{
    const QString path = mProjectPaths.Startup();
    QByteArray startup;
    if (mProjectPaths.CanUseStateDirectory() == false || ReadConfigurationBytes(path, startup) == false)
    {
        setProjectStatus(QStringLiteral("Could not read %1. Cook Startup and reload the saved inputs.").arg(path));
        return;
    }
    Context* candidateOrNull = new (std::nothrow) Context;
    Diagnostic diagnostic;
    const foundation::AllocationDomain& domain = foundation::GetSystemAllocationDomain();
    if (candidateOrNull == nullptr || candidateOrNull->Initialize(Context_->Schema(), domain, diagnostic) != Status::Ok)
    {
        delete candidateOrNull;
        setProjectStatus(QStringLiteral("Could not allocate a startup preview. Free memory and reload."));
        return;
    }
    StartupDiagnostic startupDiagnostic;
    Status status = LoadStartupJson(*candidateOrNull,
                                    {startup.constData(), static_cast<foundation::usize>(startup.size())},
                                    HOST_SCHEMA,
                                    domain,
                                    startupDiagnostic);
    foundation::uint8 sparse[MAX_BUNDLE_BYTES]{};
    std::span<const foundation::uint8> preferences;
    if (status == Status::Ok)
    {
        status = WriteLayer(*Context_, Layer::Preference, HOST_SCHEMA, sparse, preferences);
    }
    if (status == Status::Ok)
    {
        status = PrepareJson(*candidateOrNull,
                             {reinterpret_cast<const char*>(preferences.data()), preferences.size()},
                             Layer::Preference,
                             HOST_SCHEMA,
                             candidateOrNull->Revision(),
                             domain,
                             diagnostic);
    }
    if (status == Status::Ok)
    {
        status = candidateOrNull->Commit(candidateOrNull->Revision(), diagnostic);
    }
    if (status != Status::Ok)
    {
        delete candidateOrNull;
        setProjectStatus(
            QStringLiteral("Could not preview %1 (%2). Cook Startup with the matching SDK and reload saved inputs.")
                .arg(
                    path,
                    QString::fromLatin1(StatusName(status).data(), static_cast<qsizetype>(StatusName(status).size()))));
        return;
    }
    (void)candidateOrNull->SealStartup();
    delete Context_;
    Context_ = candidateOrNull;
    Render();
    setProjectStatus(
        QStringLiteral("Startup selection %1 is cooked. Launch uses this bundle and saved project preferences.")
            .arg(mProfileOrNull->currentText()));
}
} // namespace ludus::editor
#endif
