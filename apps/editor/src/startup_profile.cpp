#include "internal/startup_profile.h"

#include "internal/code_keymap.h"
#include "internal/editor_commands.h"
#include "internal/main_window.h"
#include "internal/startup_sound.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/profiling/perfetto_export.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/profiling/trace_system.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QByteArrayView>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLineEdit>
#include <QObject>
#include <QSettings>
#include <QTextStream>
#include <QTimer>
#include <QWidget>
#include <QWindow>

namespace ludus::editor
{
namespace
{
namespace profile = foundation::profiling;
constexpr foundation::int32 STARTUP_DEADLINE_MILLISECONDS = 10000;
constexpr foundation::int32 STARTUP_FAILURE_EXIT_CODE = 3;

bool IsExposed(const QWidget& widget)
{
    const QWindow* windowOrNull = widget.windowHandle();
    return widget.isVisible() == true && windowOrNull != nullptr && windowOrNull->isExposed() == true;
}

class StartupReadinessProbe final : public QObject
{
public:
    StartupReadinessProbe(StartupProfile& inoutProfile, MainWindow& inoutWindow);

private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void checkReadiness();
    void finish(const QString& error);

    enum class Stage
    {
        Workspace,
        Palette,
        SearchInput,
    };

    StartupProfile& mProfile;
    MainWindow& mWindow;
    QWidget* mStartPageOrNull;
    QTimer mPoll;
    QTimer mDeadline;
    Stage mStage = Stage::Workspace;
    bool mHasPaintedStartPage = false;
};
} // namespace

StartupProfile::~StartupProfile()
{
    if (mIsCapturing == true)
    {
        profile::EndCapture();
    }
}

bool StartupProfile::Prepare(int& inoutArgumentCount, char** arguments)
{
    if (inoutArgumentCount < 2 || QByteArrayView(arguments[1]) != "--profile-startup")
    {
        return true;
    }
    constexpr foundation::int32 EXPECTED_ARGUMENT_COUNT = 5;
    constexpr foundation::int32 STATE_ARGUMENT = 2;
    constexpr foundation::int32 TRACE_OPTION_ARGUMENT = 3;
    constexpr foundation::int32 TRACE_PATH_ARGUMENT = 4;
    if (inoutArgumentCount != EXPECTED_ARGUMENT_COUNT ||
        QByteArrayView(arguments[TRACE_OPTION_ARGUMENT]) != "--trace-output")
    {
        QTextStream(stderr) << QStringLiteral("Use --profile-startup STATE_DIRECTORY --trace-output TRACE_FILE.\n");
        return false;
    }
    mStateDirectory = QFile::decodeName(arguments[STATE_ARGUMENT]);
    mTracePath = QFile::decodeName(arguments[TRACE_PATH_ARGUMENT]);
    if (QFileInfo(mStateDirectory).isDir() == false || QDir::isAbsolutePath(mStateDirectory) == false ||
        QDir::isAbsolutePath(mTracePath) == false)
    {
        QTextStream(stderr) << QStringLiteral(
            "Pass an existing absolute isolated state directory and an absolute trace path.\n");
        return false;
    }
    profile::RegisterThreadForTrace("Editor startup");
    if (profile::BeginCapture() == false)
    {
        QTextStream(stderr) << QStringLiteral("Build the Editor with profiling enabled to capture startup.\n");
        return false;
    }
    mIsCapturing = true;
    LUDUS_PROFILE_MARK(EditorStartupCaptureBegan);
    {
        LUDUS_PROFILE_SCOPE(EditorStartupIsolateState);
        const QDir state(mStateDirectory);
        const QString settings = state.filePath(QStringLiteral("config"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings);
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settings);
        qputenv("XDG_CONFIG_HOME", settings.toUtf8());
        qputenv("XDG_DATA_HOME", state.filePath(QStringLiteral("data")).toUtf8());
        qputenv("XDG_CACHE_HOME", state.filePath(QStringLiteral("cache")).toUtf8());
        qputenv("XDG_STATE_HOME", state.filePath(QStringLiteral("state")).toUtf8());
        qputenv("LUDUS_EDITOR_RECOVERY_DIRECTORY", state.filePath(QStringLiteral("recovery")).toUtf8());
        qputenv(STARTUP_SOUND_VARIABLE, "0");
    }
    // QApplication and the production option parser receive the ordinary no-project launch.
    inoutArgumentCount = 1;
    arguments[1] = nullptr;
    return true;
}

bool StartupProfile::IsEnabled() const noexcept
{
    return mTracePath.isEmpty() == false;
}

QString StartupProfile::GetLogDirectory() const
{
    return QDir(mStateDirectory).filePath(QStringLiteral("logs"));
}

QString StartupProfile::GetWorkspaceSettingsFile() const
{
    return QDir(mStateDirectory).filePath(QStringLiteral("workspace.json"));
}

bool StartupProfile::PreparePreferences() const
{
    const QString platform = QApplication::platformName();
    if (platform != QStringLiteral("cocoa") && platform != QStringLiteral("xcb") &&
        platform.startsWith(QStringLiteral("wayland")) == false)
    {
        QTextStream(stderr)
            << QStringLiteral("Startup profiling requires a native desktop Qt platform (cocoa, xcb or wayland). Got ")
            << platform << Qt::endl;
        return false;
    }
    LUDUS_PROFILE_SCOPE(EditorStartupPreparePreferences);
    CodeKeymap keymap;
    if (keymap.HasStoredProfile() == false)
    {
        // Use the default keymap while measuring ordinary launches after onboarding.
        keymap.SetActiveProfile(CodeKeymapProfile::Ludus);
    }
    return true;
}

void StartupProfile::Observe(MainWindow& inoutWindow)
{
    new StartupReadinessProbe(*this, inoutWindow);
}

bool StartupProfile::WriteTrace()
{
    profile::EndCapture();
    mIsCapturing = false;
    const profile::TraceHealth health = profile::GetTraceHealth();
    if (health.EventsDropped != 0 || health.EventsEvicted != 0)
    {
        QTextStream(stderr) << QStringLiteral(
            "The startup trace lost events. Check the trace recorder capacity before using this sample.\n");
        return false;
    }
    foundation::Array<foundation::uint8> bytes;
    QFile file(mTracePath);
    return profile::SerializePerfettoTrace(bytes) == true &&
           file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true &&
           file.write(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qint64>(bytes.GetSize())) ==
               static_cast<qint64>(bytes.GetSize()) &&
           file.flush() == true;
}

StartupReadinessProbe::StartupReadinessProbe(StartupProfile& inoutProfile, MainWindow& inoutWindow)
    : QObject(&inoutWindow), mProfile(inoutProfile), mWindow(inoutWindow),
      mStartPageOrNull(inoutWindow.findChild<QWidget*>(QStringLiteral("projectWelcome")))
{
    if (mStartPageOrNull != nullptr)
    {
        mStartPageOrNull->installEventFilter(this);
    }
    connect(&mDeadline, &QTimer::timeout, this, [this]() {
        switch (mStage)
        {
            case Stage::Workspace:
                finish(QStringLiteral("Start Page did not paint in an exposed, active window. Run in an unlocked "
                                      "native desktop session."));
                break;
            case Stage::Palette:
                finish(QStringLiteral(
                    "The Command Palette did not open with its search field focused. Check the Editor startup log."));
                break;
            case Stage::SearchInput:
                finish(QStringLiteral(
                    "The Command Palette search did not accept the posted text. Check the Editor startup log."));
                break;
        }
    });
    mDeadline.setSingleShot(true);
    mDeadline.start(STARTUP_DEADLINE_MILLISECONDS);
    connect(&mPoll, &QTimer::timeout, this, &StartupReadinessProbe::checkReadiness);
    mPoll.setTimerType(Qt::PreciseTimer);
    mPoll.start(1);
}

bool StartupReadinessProbe::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == mStartPageOrNull && event->type() == QEvent::Paint && mHasPaintedStartPage == false)
    {
        mHasPaintedStartPage = true;
        LUDUS_PROFILE_MARK(EditorStartupStartPagePaint);
    }
    return QObject::eventFilter(watched, event);
}

void StartupReadinessProbe::checkReadiness()
{
    if (mStartPageOrNull == nullptr)
    {
        finish(QStringLiteral(
            "The Editor did not build the expected Start Page. Check the startup log and workspace setup."));
        return;
    }
    if (mStage == Stage::Workspace)
    {
        if (mHasPaintedStartPage == false || mStartPageOrNull->isVisibleTo(&mWindow) == false ||
            IsExposed(mWindow) == false || mWindow.isActiveWindow() == false ||
            QApplication::activeModalWidget() != nullptr)
        {
            return;
        }
        LUDUS_PROFILE_MARK(EditorStartupWorkspaceVisible);
        QAction* commandOrNull = mWindow.findChild<QAction*>(QString::fromLatin1(TOOLS_COMMAND_PALETTE_COMMAND.Id));
        if (commandOrNull == nullptr || commandOrNull->isEnabled() == false)
        {
            finish(QStringLiteral(
                "The Start Page did not enable the Command Palette action. Check the Editor startup log."));
            return;
        }
        mStage = Stage::Palette;
        QTimer::singleShot(0, commandOrNull, &QAction::trigger);
        return;
    }
    QWidget* paletteOrNull = mWindow.findChild<QWidget*>(QStringLiteral("commandPalette"));
    if (paletteOrNull == nullptr || IsExposed(*paletteOrNull) == false)
    {
        return;
    }
    QLineEdit* searchOrNull = paletteOrNull->findChild<QLineEdit*>(QStringLiteral("commandPaletteSearch"));
    if (searchOrNull == nullptr || searchOrNull->hasFocus() == false)
    {
        return;
    }
    const QString query = QStringLiteral("s");
    if (mStage == Stage::Palette)
    {
        if (searchOrNull->text().isEmpty() == false)
        {
            finish(QStringLiteral("The Command Palette search must start empty. Retry with fresh isolated state."));
            return;
        }
        LUDUS_PROFILE_MARK(EditorStartupPaletteVisible);
        mStage = Stage::SearchInput;
        QCoreApplication::postEvent(searchOrNull, new QKeyEvent(QEvent::KeyPress, Qt::Key_S, Qt::NoModifier, query));
        QCoreApplication::postEvent(searchOrNull, new QKeyEvent(QEvent::KeyRelease, Qt::Key_S, Qt::NoModifier));
        return;
    }
    if (searchOrNull->text() != query)
    {
        return;
    }
    LUDUS_PROFILE_MARK(EditorStartupInputAccepted);
    QTextStream(stdout) << QStringLiteral("EDSTART,StartPage,CommandPaletteSearch,") << QApplication::platformName()
                        << ',' << QString::fromLatin1(qVersion()) << Qt::endl;
    finish({});
    paletteOrNull->close();
    mWindow.close();
}

void StartupReadinessProbe::finish(const QString& error)
{
    mPoll.stop();
    mDeadline.stop();
    if (mProfile.WriteTrace() == false)
    {
        QTextStream(stderr) << QStringLiteral("Could not save startup trace. Provide a writable, unused trace path.\n");
        QCoreApplication::exit(STARTUP_FAILURE_EXIT_CODE);
    }
    if (error.isEmpty() == false)
    {
        QTextStream(stderr) << error << Qt::endl;
        QCoreApplication::exit(STARTUP_FAILURE_EXIT_CODE);
    }
}
} // namespace ludus::editor
