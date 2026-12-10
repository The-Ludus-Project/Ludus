#include "internal/debug_inspection.h"

#include <QAccessible>
#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSettings>
#include <QSignalBlocker>
#include <QStringList>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
constexpr qsizetype MAX_INLINE_NAMES = 4;
constexpr int MAX_NAMES_LENGTH = 128;
constexpr int MAX_INLINE_LENGTH = 180;
const QString ANNOUNCE_STOPS_SETTING = QStringLiteral("codeEditor/announceDebuggerStops");
} // namespace

DebugInspection::DebugInspection(QWidget* parentOrNull)
    : QWidget(parentOrNull), mStack(new QTreeWidget(this)), mVariables(new QTreeWidget(this)), mStop(new QLabel(this)),
      mValueStatus(new QLabel(this)), mNames(new QLineEdit(this))
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    mStop->setObjectName(QStringLiteral("debugStop"));
    mStop->setTextFormat(Qt::PlainText);
    mStop->setWordWrap(true);
    mStop->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(mStop);
    QHBoxLayout* tables = new QHBoxLayout;
    layout->addLayout(tables);
    const QString stack = QStringLiteral("Call Stack");
    const QString variables = QStringLiteral("Variables");
    mStack->setObjectName(QStringLiteral("debugStack"));
    mStack->setAccessibleName(stack);
    mStack->setHeaderLabels({stack, QStringLiteral("Location")});
    mStack->setRootIsDecorated(false);
    mVariables->setObjectName(QStringLiteral("debugVariables"));
    mVariables->setAccessibleName(variables);
    mVariables->setHeaderLabels({variables, QStringLiteral("Value")});
    mVariables->setRootIsDecorated(false);
    tables->addWidget(mStack);
    tables->addWidget(mVariables);
    mValueStatus->setObjectName(QStringLiteral("debugValueStatus"));
    mValueStatus->setTextFormat(Qt::PlainText);
    mValueStatus->setWordWrap(true);
    layout->addWidget(mValueStatus);
    QLabel* label = new QLabel(QStringLiteral("&Inline watches"), this);
    label->setBuddy(mNames);
    mNames->setAccessibleName(QStringLiteral("Inline watches"));
    mNames->setPlaceholderText(QStringLiteral("Local names, separated by commas"));
    mNames->setMaxLength(MAX_NAMES_LENGTH);
    QHBoxLayout* watches = new QHBoxLayout;
    watches->addWidget(label);
    watches->addWidget(mNames, 1);
    QCheckBox* announcements = new QCheckBox(QStringLiteral("Announce stops"), this);
    announcements->setObjectName(QStringLiteral("debugAnnouncements"));
    announcements->setChecked(QSettings().value(ANNOUNCE_STOPS_SETTING, true).toBool());
    connect(announcements, &QCheckBox::toggled, this, [](bool isEnabled) {
        QSettings().setValue(ANNOUNCE_STOPS_SETTING, isEnabled);
    });
    watches->addWidget(announcements);
    layout->addLayout(watches);
    QAction* focusVariables = new QAction(QStringLiteral("Focus Variables"), mStack);
    focusVariables->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F9));
    focusVariables->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    mStack->setToolTip(QStringLiteral("Press Ctrl+Shift+F9 to focus Variables."));
    mStack->addAction(focusVariables);
    connect(focusVariables, &QAction::triggered, this, [this]() {
        if (mVariables->currentItem() == nullptr)
        {
            mVariables->setCurrentItem(mVariables->topLevelItem(0));
        }
        mVariables->setFocus(Qt::ShortcutFocusReason);
    });
    connect(mStack, &QTreeWidget::currentItemChanged, this, [this]() {
        SetValues({}, QStringLiteral("Reading selected frame…"));
        Q_EMIT FrameChanged(GetFrameIndex());
    });
    connect(mStack, &QTreeWidget::itemActivated, this, [this]() { Q_EMIT FrameChanged(GetFrameIndex()); });
    connect(mNames, &QLineEdit::textChanged, this, &DebugInspection::ValuesChanged);
}

void DebugInspection::BindStackShortcut(QWidget& inoutSource)
{
    QAction* focusStack = new QAction(QStringLiteral("Focus Call Stack"), &inoutSource);
    focusStack->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F9));
    focusStack->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    inoutSource.addAction(focusStack);
    connect(focusStack, &QAction::triggered, this, [this]() {
        if (mStack->isVisible() == true && mStack->currentItem() != nullptr)
        {
            mStack->setFocus(Qt::ShortcutFocusReason);
        }
    });
}

void DebugInspection::SetStop(const QString& identity,
                              const QString& summary,
                              const QList<DebugFrameLocation>& frames,
                              const QString& announcement)
{
    mStop->setText(summary);
    if (identity == mIdentity)
    {
        return;
    }
    mIdentity = identity;
    mStop->setAccessibleDescription({});
    {
        const QSignalBlocker blocker(mStack);
        mStack->clear();
        for (const DebugFrameLocation& frame : frames)
        {
            const QString location =
                frame.Path.isEmpty() == false && frame.Node.isEmpty() == false
                    ? QStringLiteral("%1 · node %2").arg(QDir::toNativeSeparators(frame.Path), frame.Node)
                : frame.Path.isEmpty() == false && frame.Line > 0
                    ? QStringLiteral("%1:%2").arg(QDir::toNativeSeparators(frame.Path)).arg(frame.Line)
                : frame.Detail.isEmpty() == false ? frame.Detail
                                                  : QStringLiteral("Source location unavailable");
            QTreeWidgetItem* item = new QTreeWidgetItem(mStack, {frame.Function, location});
            item->setToolTip(1, frame.Detail.isEmpty() == false ? frame.Detail : location);
        }
        mStack->setCurrentItem(mStack->topLevelItem(0));
    }
    SetValues({}, frames.isEmpty() == true ? QString() : QStringLiteral("Reading selected frame…"));
    if (mIdentity.isEmpty() == false && isVisible() == true && QAccessible::isActive() == true &&
        QSettings().value(ANNOUNCE_STOPS_SETTING, true).toBool() == true)
    {
        QString location = QStringLiteral("Source location unavailable");
        if (frames.isEmpty() == false)
        {
            const DebugFrameLocation& frame = frames.constFirst();
            const QString file = QFileInfo(frame.Path).fileName();
            if (file.isEmpty() == false && frame.Node.isEmpty() == false)
            {
                location = QStringLiteral("%1, node %2").arg(file, frame.Node);
            }
            else if (file.isEmpty() == false && frame.Line > 0)
            {
                location = QStringLiteral("%1, line %2").arg(file).arg(frame.Line);
            }
            else if (frame.Detail.isEmpty() == false)
            {
                location = frame.Detail;
            }
        }
        const QString text = announcement.isEmpty() == false ? announcement : summary;
        const QString announcementText = text + QStringLiteral(". ") + location;
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        QAccessibleAnnouncementEvent event(mStop, announcementText);
#else
        mStop->setAccessibleDescription(announcementText);
        QAccessibleEvent event(mStop, QAccessible::Alert);
#endif
        QAccessible::updateAccessibility(&event);
    }
}

void DebugInspection::SetValues(const QList<DebugValue>& values, const QString& message)
{
    mValues = values;
    mVariables->clear();
    for (const DebugValue& value : mValues)
    {
        QTreeWidgetItem* item = new QTreeWidgetItem(mVariables, {value.Name, value.Value});
        item->setToolTip(1, value.Value);
    }
    mValueStatus->setText(message);
    Q_EMIT ValuesChanged();
}

void DebugInspection::Clear(const QString& message)
{
    SetStop({}, message, {});
}

foundation::int32 DebugInspection::GetFrameIndex() const
{
    return mStack->indexOfTopLevelItem(mStack->currentItem());
}

QString DebugInspection::GetInlineValues() const
{
    if (mIdentity.isEmpty() == true || GetFrameIndex() < 0)
    {
        return {};
    }
    QStringList watched;
    for (const QString& input : mNames->text().split(QLatin1Char(','), Qt::SkipEmptyParts))
    {
        const QString name = input.trimmed();
        if (name.isEmpty() == false && watched.contains(name) == false && watched.size() < MAX_INLINE_NAMES)
        {
            watched.append(name);
        }
    }
    QStringList values;
    for (const DebugValue& value : mValues)
    {
        if (watched.isEmpty() == true && values.size() < MAX_INLINE_NAMES)
        {
            values.append(value.Name + QStringLiteral(" = ") + value.Value);
        }
    }
    for (const QString& name : watched)
    {
        QString text = QStringLiteral("unavailable");
        for (const DebugValue& value : mValues)
        {
            if (value.Name == name)
            {
                text = value.Value;
                break;
            }
        }
        values.append(name + QStringLiteral(" = ") + text);
    }
    const QString result = values.join(QStringLiteral("   "));
    return result.size() > MAX_INLINE_LENGTH ? result.left(MAX_INLINE_LENGTH) + QChar(u'…') : result;
}
} // namespace ludus::editor
