#include "panel.hpp"

#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QSettings>
#include <QStyleHints>
#include <QTemporaryFile>
#include <QTimer>
#include <QVBoxLayout>

#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#    include <QAccessibilityHints>
#endif

namespace ludus::settings
{
namespace
{
constexpr int32 RELOAD_MILLISECONDS = 300;
constexpr int32 STATUS_HEIGHT = 72;
constexpr int32 MINIMUM_WIDTH = 240;
constexpr int32 MINIMUM_HEIGHT = 390;
constexpr int32 PROFILE_ARGUMENT = 2;
constexpr int32 PROBE_ARGUMENT = 3;
constexpr int32 LOCALE_ARGUMENT = 4;
constexpr qint64 READ_LIMIT = ui::MAX_DOCUMENT_BYTES + 1;
const QString PREFERENCE = QStringLiteral("display/contrast");

// Whether the system asks for more contrast. Qt reports it from 6.10; an older Qt starts with the authored default.
bool HasSystemHighContrast()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    return QGuiApplication::styleHints()->accessibility()->contrastPreference() == Qt::ContrastPreference::HighContrast;
#else
    return false;
#endif
}

class Player final : public QWidget
{
public:
    // The system request only decides for a player who has not chosen yet. A saved choice wins either way.
    // Thanks to Colin Eagan and Jeffrey MacIntyre, "Personalization Pyramid: A Framework for Designing with User
    // Data", A List Apart, December 8, 2022, "User Segments",
    // https://alistapart.com/article/personalization-pyramid/. Adapted: plan what a person sees while nothing is
    // known about them. The article covers marketing sites. Following the system contrast is our own choice, and
    // its segments, campaigns and behavior data are not used.
    Player(const QString& path, const QString& profile, bool isExpanded, bool isSystemHigh)
        : mPath(path), mProfile(profile, QSettings::IniFormat)
    {
        mSelection = { .IsHigh = mProfile.value(PREFERENCE, isSystemHigh).toBool(), .IsExpanded = isExpanded };
        setWindowTitle(QStringLiteral("Ludus Sandbox · Display settings"));
        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(&mPanel, 1);
        mStatus.setMinimumHeight(STATUS_HEIGHT);
        mStatus.setWordWrap(true);
        mStatus.setTextFormat(Qt::PlainText);
        layout->addWidget(&mStatus);
        mPanel.installEventFilter(this);
        mStatus.setMaximumHeight(STATUS_HEIGHT);
        setMinimumSize(MINIMUM_WIDTH, MINIMUM_HEIGHT);
        resize(DEFAULT_WIDTH, DEFAULT_HEIGHT + STATUS_HEIGHT);
        connect(&mTimer, &QTimer::timeout, this, [this]() { reload(); });
        mTimer.start(RELOAD_MILLISECONDS);
    }

    // Process-level checks use the same key events, reload and settings file as a player.
    bool CheckJourney(const QString& step)
    {
        reload();
        if (mPanel.GetContext().GetFocused() != HIGH)
        {
            return false;
        }
        if (step == QStringLiteral("fresh"))
        {
            return mSelection.IsHigh == false && mPanel.GetDocument().Variant.GetView() == "harbor";
        }
        if (step == QStringLiteral("system-kept"))
        {
            return mSelection.IsHigh == false && mPanel.GetDocument().Variant.GetView() == "harbor";
        }
        if (step == QStringLiteral("system") && mProfile.contains(PREFERENCE) == true)
        {
            return false;
        }
        if (step == QStringLiteral("reset") || step == QStringLiteral("system"))
        {
            if (mSelection.IsHigh == false || mPanel.GetDocument().Variant.GetView() != "contrast")
            {
                return false;
            }
            sendKey(Qt::Key_Tab);
            sendKey(Qt::Key_Return);
            return mLastAction == RESET && mPanel.GetContext().GetFocused() == RESET &&
                   mPanel.GetDocument().Variant.GetView() == "harbor";
        }
        if (step != QStringLiteral("enable") || mSelection.IsHigh == true ||
            mPanel.GetDocument().Variant.GetView() != "harbor")
        {
            return false;
        }
        sendKey(Qt::Key_Return);
        QJsonObject root = QJsonDocument::fromJson(mLive).object();
        QJsonObject messages = root.value(QStringLiteral("source")).toObject();
        messages.insert(QStringLiteral("apply"), QStringLiteral("Select"));
        root.insert(QStringLiteral("source"), messages);
        const QByteArray revision = QJsonDocument(root).toJson();
        QTemporaryFile file;
        if (file.open() == false || file.write(revision) != revision.size() || file.flush() == false)
        {
            return false;
        }
        mPath = file.fileName();
        file.close();
        reload();
        return mLastAction == HIGH && mLive == revision &&
               mPanel.GetDocument().Nodes[FIRST_BUTTON].Label.GetView() == "Select" &&
               mPanel.GetDocument().Variant.GetView() == "contrast" && mPanel.GetContext().GetFocused() == HIGH;
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == &mPanel)
        {
            if (event->type() == QEvent::Resize)
            {
                reload(true);
            }
            if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)
            {
                const QMouseEvent& mouse = *static_cast<QMouseEvent*>(event);
                if (mouse.button() == Qt::LeftButton)
                {
                    const ui::EventKind kind = event->type() == QEvent::MouseButtonPress ? ui::EventKind::PointerDown
                                                                                         : ui::EventKind::PointerUp;
                    return route({kind,
                                  static_cast<float32>(mouse.position().x()),
                                  static_cast<float32>(mouse.position().y()),
                                  1});
                }
            }
        }
        return QWidget::eventFilter(watched, event);
    }

    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::WindowDeactivate)
        {
            (void)mPanel.Route({ui::EventKind::FocusLost});
        }
        if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)
        {
            const QKeyEvent& key = *static_cast<QKeyEvent*>(event);
            ui::Event input;
            switch (key.key())
            {
                case Qt::Key_Tab:
                case Qt::Key_Right:
                    input.Kind = ui::EventKind::FocusNext;
                    break;
                case Qt::Key_Backtab:
                case Qt::Key_Left:
                    input.Kind = ui::EventKind::FocusPrevious;
                    break;
                case Qt::Key_Return:
                case Qt::Key_Space:
                    input.Kind = ui::EventKind::Activate;
                    break;
                default:
                    return QWidget::event(event);
            }
            input.Control = static_cast<ui::uint64>(key.key());
            input.Phase = key.isAutoRepeat() == true ? ui::ControlPhase::Repeat
                                                     : (event->type() == QEvent::KeyPress ? ui::ControlPhase::Press
                                                                                          : ui::ControlPhase::Release);
            return route(input);
        }
        return QWidget::event(event);
    }

private:
    void sendKey(Qt::Key key)
    {
        for (const QEvent::Type phase : {QEvent::KeyPress, QEvent::KeyRelease})
        {
            QKeyEvent event(phase, key, Qt::NoModifier);
            QApplication::sendEvent(this, &event);
        }
    }

    bool publish(const QByteArray& bytes, Selection selection)
    {
        const ui::Viewport viewport{
            {0, 0, static_cast<float32>(mPanel.width()), static_cast<float32>(mPanel.height())}};
        if (mPanel.Reload(bytes, selection, viewport) == false)
        {
            mStatus.setText(QStringLiteral("Rejected candidate · %1").arg(mPanel.GetError()));
            return false;
        }
        mLive = bytes;
        mSelection = selection;
        mStatus.setText(QStringLiteral("Theme %1    Last action %2    Tab to move · Return to apply")
                            .arg(QString::fromUtf8(mPanel.GetDocument().Variant.GetData()))
                            .arg(mLastAction));
        return true;
    }

    void reload(bool hasResized = false)
    {
        QFile file(mPath);
        if (file.open(QIODevice::ReadOnly) == false)
        {
            mStatus.setText(QStringLiteral("Restore %1 to resume reloading.").arg(mPath));
            mLastRead.clear();
            return;
        }
        const QByteArray bytes = file.read(READ_LIMIT);
        if (hasResized == true || bytes != mLastRead || bytes.isEmpty() == true)
        {
            mLastRead = bytes;
            (void)publish(bytes, mSelection);
        }
    }

    bool route(ui::Event event)
    {
        const ui::InputResult result = mPanel.Route(event);
        if (result.Activated != 0)
        {
            mLastAction = result.Activated;
            Selection next = mSelection;
            next.IsHigh = result.Activated == HIGH;
            if (publish(mLive, next) == true)
            {
                mProfile.setValue(PREFERENCE, next.IsHigh);
                mProfile.sync();
                if (mProfile.status() != QSettings::NoError)
                {
                    mStatus.setText(
                        QStringLiteral("Theme applied for this session. Choose a writable player profile to save it."));
                }
            }
        }
        return result.Consumed;
    }

    QString mPath;
    QSettings mProfile;
    Selection mSelection;
    Panel mPanel;
    QLabel mStatus;
    QTimer mTimer;
    QByteArray mLive;
    QByteArray mLastRead;
    ui::WidgetId mLastAction = 0;
};
} // namespace
} // namespace ludus::settings

int main(int argumentCount, char** arguments)
{
    QApplication application(argumentCount, arguments);
    using namespace ludus::settings;
    const QStringList options = QApplication::arguments();
    const QString path = options.value(1, QStringLiteral("settings.ui.json"));
    const QString profile = options.value(
        PROFILE_ARGUMENT,
        QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("Ludus"), QStringLiteral("Sandbox"))
            .fileName());
    if (QFileInfo(path) == QFileInfo(profile))
    {
        return 1;
    }
    const QString step = options.value(PROBE_ARGUMENT);
    const bool isProbe = step.isEmpty() == false && step != QStringLiteral("play");
    // Checks state the system request, so they do not depend on the settings of the host that runs them.
    const bool isSystemHigh = isProbe == true ? step.startsWith(QStringLiteral("system")) : HasSystemHighContrast();
    Player player(path, profile, options.value(LOCALE_ARGUMENT) == QStringLiteral("de"), isSystemHigh);
    player.show();
    if (isProbe == true)
    {
        return player.CheckJourney(step) == true ? 0 : 1;
    }
    return application.exec();
}
