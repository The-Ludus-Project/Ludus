#pragma once

#include <ludus/foundation/base/types.h>

#include <QList>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QLineEdit;
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
struct DebugFrameLocation
{
    QString Function;
    QString Path;
    foundation::int32 Line = 0;
    QString Detail;
    QString Node;
};

struct DebugValue
{
    QString Name;
    QString Value;
};

struct DebugStopPresentation
{
    QString Identity;
    QString Summary;
    QString Announcement;
};

/// Displays one immutable stop and the copied values for its selected frame.
class DebugInspection final : public QWidget
{
    Q_OBJECT
public:
    explicit DebugInspection(QWidget* parentOrNull = nullptr);

    void BindStackShortcut(QWidget& inoutSource);
    void SetStop(const DebugStopPresentation& stop, const QList<DebugFrameLocation>& frames);
    void SetValues(const QList<DebugValue>& values, const QString& message);
    void Clear(const QString& message);
    [[nodiscard]] foundation::int32 GetFrameIndex() const;
    [[nodiscard]] QString GetInlineValues() const;

Q_SIGNALS:
    void FrameChanged(foundation::int32 index);
    void ValuesChanged();

private:
    QTreeWidget* mStack;
    QTreeWidget* mVariables;
    QLabel* mStop;
    QLabel* mValueStatus;
    QLineEdit* mNames;
    QString mIdentity;
    QList<DebugValue> mValues;
};
} // namespace ludus::editor
