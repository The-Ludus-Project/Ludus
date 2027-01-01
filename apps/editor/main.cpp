// Ludus Editor application entry point (milestone E0).
//
// Launches the Qt Widgets workspace. It expects an already-configured/built
// editor; it does not build or install packages. The trusted tooling root,
// managed Python interpreter and optional project path are supplied explicitly
// by scripts/editor (never read from a project descriptor). See design.md
// sections 2, 7.

#include "internal/application_icon.h"
#include "internal/controller.h"
#include "internal/device_world_capture.h"
#include "internal/display_colour_space.h"
#include "internal/editor_files.h"
#include "internal/main_window.h"
#if defined(LUDUS_EDITOR_MOBILE_PREVIEW)
#    include "internal/mobile_preview.h"
#endif
#include "internal/playable_world.h"
#include "internal/world_cells.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
#    include "internal/crash_reporting.h"
#endif
#if defined(LUDUS_EDITOR_WORLD_DEMO)
#    include "internal/world_demo_editor.h"
#endif
#include "internal/qt_accessibility.h"
#include "internal/startup_sound.h"
#include "internal/theme_fonts.h"
#include "internal/window_size.h"

#if !defined(Q_OS_WASM)
#    include "internal/startup_profile.h"

#    include <ludus/foundation/profiling/profiling.hpp>
#endif

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <QApplication>
#include <QByteArray>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QIcon>
#include <QScreen>
#include <QString>
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
#    include <QMessageBox>
#    include <QProcess>
#    include <QStringList>
#    include <QTimer>
#endif

#include <string_view>

namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_EDITOR_MAIN, "Editor");
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
constexpr ludus::foundation::uint64 MAX_EDITOR_LOG_FILE_BYTES = 4ull * 1024ull * 1024ull;
constexpr ludus::foundation::uint64 MAX_EDITOR_LOG_TOTAL_BYTES = 32ull * 1024ull * 1024ull;
constexpr ludus::foundation::uint32 MAX_EDITOR_LOG_AGE_DAYS = 14;
#endif

// Bounded Qt message handler: forward Qt's own diagnostics to FoundationLogging
// without recursion and without touching widgets. No global logger redesign.
void ForwardQtMessage(QtMsgType type, const QMessageLogContext& /*context*/, const QString& message)
{
    const QByteArray utf8 = message.toUtf8();
    const std::string_view view(utf8.constData(), static_cast<ludus::foundation::usize>(utf8.size()));
    switch (type)
    {
        case QtDebugMsg:
        case QtInfoMsg:
            LUDUS_LOG_TEXT(LOG_EDITOR_MAIN, Info, view);
            break;
        case QtWarningMsg:
            LUDUS_LOG_TEXT(LOG_EDITOR_MAIN, Warning, view);
            break;
        case QtCriticalMsg:
        case QtFatalMsg:
            LUDUS_LOG_TEXT(LOG_EDITOR_MAIN, Error, view);
            break;
    }
}
} // namespace

int main(int argc, char** argv)
{
    // Before any window, including the mobile preview's.
    ludus::editor::DeclareWindowColourSpace();
#if defined(LUDUS_EDITOR_WORLD_DEMO)
    // The optional World Demo sample library: its Worlds open, preview and save only when it is registered.
    ludus::editor::RegisterWorldDemoSupport();
#endif
#if defined(LUDUS_EDITOR_MOBILE_PREVIEW)
    if (argc > 1 && std::string_view(argv[1]) == "--preview-mobile-route")
    {
        QApplication application(argc, argv);
        return ludus::editor::RunMobilePreview(application.arguments().mid(2));
    }
#endif
    if (argc > 1 && std::string_view(argv[1]) == "--capture-device-world")
    {
        QCoreApplication application(argc, argv);
        return ludus::editor::RunDeviceWorldCapture(application.arguments());
    }
    if (argc > 1 && std::string_view(argv[1]) == "--prepare-world")
    {
        QCoreApplication application(argc, argv);
        QStringList arguments = application.arguments();
        QString draftPath;
        const qsizetype draftOptionIndex = arguments.indexOf(QStringLiteral("--draft"));
        if (draftOptionIndex >= 0)
        {
            if (draftOptionIndex + 1 >= arguments.size() || arguments[draftOptionIndex + 1].isEmpty() == true)
            {
                QTextStream(stderr) << QStringLiteral(
                    "Usage: --prepare-world PROJECT_ROOT RELATIVE_WORLD raster OUTPUT.luplay [COOKED_BEHAVIOR.lupack] "
                    "[--draft DRAFT.world.json]\n");
                return 2;
            }
            draftPath = arguments[draftOptionIndex + 1];
            arguments.removeAt(draftOptionIndex);
            arguments.removeAt(draftOptionIndex);
        }
        constexpr qsizetype COMMAND_ARGUMENTS = 6;
        constexpr qsizetype WORLD_ARGUMENT = 3;
        constexpr qsizetype RENDERER_ARGUMENT = 4;
        constexpr qsizetype DESTINATION_ARGUMENT = 5;
        if (arguments.size() != COMMAND_ARGUMENTS && arguments.size() != COMMAND_ARGUMENTS + 1)
        {
            QTextStream(stderr) << QStringLiteral(
                "Usage: --prepare-world PROJECT_ROOT RELATIVE_WORLD raster OUTPUT.luplay [COOKED_BEHAVIOR.lupack] "
                "[--draft DRAFT.world.json]\n");
            return 2;
        }
        QByteArray behaviorPackage;
        if (arguments.size() == COMMAND_ARGUMENTS + 1)
        {
            QFile file(arguments[COMMAND_ARGUMENTS]);
            constexpr qint64 MAX_PACKAGE_BYTES =
                static_cast<qint64>(ludus::content::scene_format::MAX_PLAYABLE_MANIFEST_BYTES / 2);
            const bool isOpen = file.open(QIODevice::ReadOnly) == true;
            if (isOpen == true)
            {
                behaviorPackage = file.read(MAX_PACKAGE_BYTES + 1);
            }
            if (isOpen == false || behaviorPackage.isEmpty() == true || behaviorPackage.size() > MAX_PACKAGE_BYTES ||
                file.error() != QFileDevice::NoError || file.atEnd() == false)
            {
                QTextStream(stderr) << QStringLiteral(
                    "Cook the project scripts again and pass the resulting Behavior package.\n");
                return 1;
            }
        }
        QString error;
        QStringList warnings;
        const bool isPrepared =
            draftPath.isEmpty() == true
                ? ludus::editor::PrepareSavedPlayableWorld(QFileInfo(arguments[2]).canonicalFilePath(),
                                                           arguments[WORLD_ARGUMENT],
                                                           arguments[RENDERER_ARGUMENT],
                                                           arguments[DESTINATION_ARGUMENT],
                                                           error,
                                                           &warnings,
                                                           behaviorPackage)
                : ludus::editor::PrepareDraftPlayableWorld(QFileInfo(arguments[2]).canonicalFilePath(),
                                                           arguments[WORLD_ARGUMENT],
                                                           draftPath,
                                                           arguments[RENDERER_ARGUMENT],
                                                           arguments[DESTINATION_ARGUMENT],
                                                           error,
                                                           &warnings,
                                                           behaviorPackage);
        if (isPrepared == false)
        {
            QTextStream(stderr) << arguments[WORLD_ARGUMENT] << QStringLiteral(": ") << error << Qt::endl;
            return 1;
        }
        for (const QString& warning : warnings)
        {
            QTextStream(stderr) << arguments[WORLD_ARGUMENT] << QStringLiteral(": ") << warning << Qt::endl;
        }
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--cook-world-cells")
    {
        QCoreApplication application(argc, argv);
        return ludus::editor::RunWorldCellsCook(application.arguments().mid(2));
    }
#if !defined(Q_OS_WASM)
    ludus::editor::StartupProfile startupProfile;
    if (startupProfile.Prepare(argc, argv) == false)
    {
        return 2;
    }
    const bool isStartupProfile = startupProfile.IsEnabled();
#endif
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
    // Register before Cocoa/Qt platform initialization, including Finder/IDE launches.
    if (isStartupProfile == false)
    {
        ludus::editor::InitializeEditorCrashReporting();
    }
#endif
#if !defined(Q_OS_WASM)
    if (isStartupProfile == true)
    {
        LUDUS_PROFILE_MARK(EditorStartupBeforeQt);
    }
#else
    // Qt 6.11 routes QFileDialog to host file handles. Project paths (including New World) must
    // stay in the mounted file system. The browser import and folder bridges own host access.
    // Thanks to The Qt Company, QWasmFileDialogHelper::showFileDialog and QFileDialog::DontUseNativeDialog.
    // https://code.qt.io/cgit/qt/qtbase.git/tree/src/plugins/platforms/wasm/qwasmfiledialoghelper.cpp?h=v6.11.3
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
#endif
    QApplication app(argc, argv);
#if !defined(Q_OS_WASM)
    if (isStartupProfile == true)
    {
        LUDUS_PROFILE_MARK(EditorStartupQtReady);
    }
#endif
    QApplication::setApplicationName(QStringLiteral("Ludus Editor"));
    QApplication::setWindowIcon(ludus::editor::MakeApplicationIcon());
    ludus::editor::ApplyThemeFonts();

    namespace logging = ludus::foundation::logging;
    logging::LogConfig logConfig;
    // Keep Info operation records (ToolProcess) as breadcrumbs for crash reports, not only warnings.
    logConfig.BreadcrumbLevel = logging::LogLevel::Info;
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
    const QByteArray logDirectory =
        (isStartupProfile == true ? startupProfile.GetLogDirectory() : ludus::editor::GetEditorLogDirectory()).toUtf8();
    logConfig.Directory =
        std::string_view(logDirectory.constData(), static_cast<ludus::foundation::usize>(logDirectory.size()));
    logConfig.MaxFileSizeBytes = MAX_EDITOR_LOG_FILE_BYTES;
    logConfig.MaxTotalBytes = MAX_EDITOR_LOG_TOTAL_BYTES;
    logConfig.MaxSessionAgeDays = MAX_EDITOR_LOG_AGE_DAYS;
#else
    logConfig.EnableFile = false;
#endif
    logging::LogSystem::Initialize(logConfig);
    qInstallMessageHandler(ForwardQtMessage);
#if defined(Q_OS_MACOS)
    if (ludus::editor::InstallQtAccessibilityOwnershipFix() == false)
    {
        LUDUS_LOG_TEXT(LOG_EDITOR_MAIN, Error, "Cannot install the Qt Cocoa accessibility ownership correction.");
        logging::LogSystem::Shutdown();
        return 1;
    }
#endif

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Ludus Editor workspace"));
    const QCommandLineOption helpOption = parser.addHelpOption();
    QCommandLineOption toolingRootOption(QStringLiteral("tooling-root"),
                                         QStringLiteral("Absolute trusted Ludus tooling checkout"),
                                         QStringLiteral("path"));
    QCommandLineOption pythonOption(QStringLiteral("python"),
                                    QStringLiteral("Absolute managed Python interpreter"),
                                    QStringLiteral("path"));
    QCommandLineOption projectOption(QStringLiteral("project"),
                                     QStringLiteral("Absolute project descriptor to open"),
                                     QStringLiteral("path"));
    QCommandLineOption adapterOption(QStringLiteral("adapter"),
                                     QStringLiteral("Absolute editor_tool.py adapter path"),
                                     QStringLiteral("path"));
    parser.addOption(toolingRootOption);
    parser.addOption(pythonOption);
    parser.addOption(projectOption);
    parser.addOption(adapterOption);
    // parse(), not process(): process() calls exit() for an invalid command line
    // or --help, which skips the logging shutdown and destroys running loggers.
    if (parser.parse(app.arguments()) == false)
    {
        QTextStream(stderr) << QCoreApplication::applicationName() << QStringLiteral(": ") << parser.errorText()
                            << QStringLiteral("\nRun with --help to list the supported options.\n");
        logging::LogSystem::Shutdown();
        return 1;
    }
    if (parser.isSet(helpOption) == true || parser.isSet(QStringLiteral("help-all")) == true)
    {
        QTextStream(stdout) << parser.helpText();
        logging::LogSystem::Shutdown();
        return 0;
    }

    ludus::editor::ToolingPaths tooling;
    tooling.ToolingRoot = parser.value(toolingRootOption);
    tooling.PythonPath = parser.value(pythonOption);
    tooling.AdapterPath = parser.value(adapterOption);

#if !defined(Q_OS_WASM)
    if (isStartupProfile == true)
    {
        if (startupProfile.PreparePreferences() == false)
        {
            logging::LogSystem::Shutdown();
            return 1;
        }
        LUDUS_PROFILE_MARK(EditorStartupBeforeController);
    }
#endif
    ludus::editor::EditorController controller(tooling);
#if !defined(Q_OS_WASM)
    if (isStartupProfile == true)
    {
        LUDUS_PROFILE_MARK(EditorStartupBeforeWindow);
    }
#endif
#if defined(Q_OS_WASM)
    ludus::editor::MainWindow window(&controller);
#else
    ludus::editor::MainWindow window(&controller,
                                     nullptr,
                                     isStartupProfile == true ? startupProfile.GetWorkspaceSettingsFile() : QString{});
    if (isStartupProfile == true)
    {
        LUDUS_PROFILE_MARK(EditorStartupWindowConstructed);
        startupProfile.Observe(window);
    }
#endif
    const QScreen* const screenOrNull = QApplication::primaryScreen();
    window.resize(screenOrNull == nullptr ? ludus::editor::FALLBACK_WINDOW_SIZE
                                          : ludus::editor::ComputeDefaultWindowSize(screenOrNull->availableSize()));
#if defined(Q_OS_WASM)
    window.showMaximized();
    QString sample;
    if (ludus::editor::CopyEditorSample(QStringLiteral("cornell-box"), sample))
    {
        controller.OpenProject(sample);
    }
#else
    if (isStartupProfile == true)
    {
        LUDUS_PROFILE_MARK(EditorStartupBeforeShow);
    }
    window.show();
    // Plays once on its own worker; joined (after a short fade if still playing) when main returns.
    ludus::editor::StartupSoundPlayer startupSound;
    ludus::editor::PlayStartupSoundIfEnabled(startupSound);
#    if defined(LUDUS_EDITOR_CRASH_CAPTURE)
    if (isStartupProfile == false)
    {
        QTimer::singleShot(0, &window, [&window]() { ludus::editor::PresentEditorCrashReportingNotice(&window); });
    }
#    endif
#endif

    if (parser.isSet(projectOption))
    {
        controller.OpenProject(parser.value(projectOption));
    }

#if !defined(Q_OS_WASM)
    if (isStartupProfile == true)
    {
        LUDUS_PROFILE_MARK(EditorStartupEventLoop);
    }
#endif
    const int code = app.exec();
    logging::LogSystem::Shutdown();
#if !defined(Q_OS_WASM)
    if (isStartupProfile == true && code == 0 && QFileInfo(startupProfile.GetWorkspaceSettingsFile()).isFile() == false)
    {
        QTextStream(stderr) << QStringLiteral("The Editor did not save its startup workspace layout. Check that the "
                                              "isolated state directory is writable.\n");
        return 1;
    }
#endif
#if defined(LUDUS_EDITOR_CRASH_CAPTURE)
    if (window.ShouldRestart() == true)
    {
        QStringList arguments{
            QStringLiteral("--tooling-root"),
            tooling.ToolingRoot,
            QStringLiteral("--python"),
            tooling.PythonPath,
            QStringLiteral("--adapter"),
            tooling.AdapterPath,
        };
        const QString projectPath = controller.State().DescriptorPath;
        if (projectPath.isEmpty() == false)
        {
            arguments.append({QStringLiteral("--project"), projectPath});
        }
        if (QProcess::startDetached(QCoreApplication::applicationFilePath(), arguments) == false)
        {
            QMessageBox::warning(nullptr,
                                 QStringLiteral("Editor could not restart"),
                                 QStringLiteral("Open the Editor again to use the saved crash reporting destination."));
            return 1;
        }
    }
#endif
    return code;
}
