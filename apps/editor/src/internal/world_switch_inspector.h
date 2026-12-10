#pragma once

#include <ludus/foundation/base/types.h>

#include <QHash>
#include <QString>

namespace ludus::editor
{
class WorldDocument;

/// Bounded observations copied from the active built-in Play process.
class WorldSwitchInspector final
{
public:
    void Begin(const QString& absoluteWorld);
    void AppendOutput(const QString& chunk);
    void End();
    [[nodiscard]] QString DescribeAttempt(const WorldDocument& world, const QString& entity) const;
    [[nodiscard]] QString DescribeInput() const;
    [[nodiscard]] bool IsForWorld(const QString& absoluteWorld) const;

private:
    struct Attempt final
    {
        foundation::uint64 Tick = 0;
        foundation::uint64 Light = 0;
        QString Decision;
        QString Distance;
        QString Reach;
    };

    void consumeLine(const QString& line);

    QString mWorld;
    QString mPartialLine;
    QString mInput;
    QHash<foundation::uint64, Attempt> mAttempts;
    bool mIsActive = false;
    bool mIsDiscardingLine = false;
};
} // namespace ludus::editor
