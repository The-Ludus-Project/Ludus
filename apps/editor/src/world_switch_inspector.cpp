#include "internal/world_switch_inspector.h"

#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/parse_number.hpp>

#include <QByteArray>
#include <QJsonArray>
#include <QRegularExpression>

namespace ludus::editor
{
namespace
{
QString FormatMetres(const QString& token)
{
    const QByteArray bytes = token.toLatin1();
    foundation::float32 metres = 0;
    if (foundation::ParseFloat32(bytes.constData(), static_cast<foundation::usize>(bytes.size()), metres) !=
        foundation::NumberParseStatus::Success)
    {
        return token;
    }
    constexpr int SIGNIFICANT_DIGITS = 3;
    return QString::number(static_cast<foundation::float64>(metres), 'g', SIGNIFICANT_DIGITS);
}
} // namespace

void WorldSwitchInspector::Begin(const QString& absoluteWorld)
{
    mWorld = absoluteWorld;
    mPartialLine.clear();
    mInput.clear();
    mAttempts.clear();
    mIsActive = true;
    mIsDiscardingLine = false;
}

bool WorldSwitchInspector::IsForWorld(const QString& absoluteWorld) const
{
    return mWorld.isEmpty() == false && mWorld == absoluteWorld;
}

void WorldSwitchInspector::AppendOutput(const QString& chunk)
{
    if (mIsActive == false)
    {
        return;
    }
    constexpr qsizetype MAX_TRACE_LINE_UNITS = 4096;
    qsizetype start = 0;
    while (start < chunk.size())
    {
        const qsizetype newline = chunk.indexOf(QLatin1Char('\n'), start);
        const qsizetype end = newline < 0 ? chunk.size() : newline;
        const qsizetype length = end - start;
        if (mIsDiscardingLine == false && length <= MAX_TRACE_LINE_UNITS - mPartialLine.size())
        {
            mPartialLine += chunk.sliced(start, length);
        }
        else
        {
            mPartialLine.clear();
            mIsDiscardingLine = true;
        }
        if (newline < 0)
        {
            return;
        }
        if (mIsDiscardingLine == false)
        {
            consumeLine(mPartialLine);
        }
        mPartialLine.clear();
        mIsDiscardingLine = false;
        start = newline + 1;
    }
}

void WorldSwitchInspector::End()
{
    mIsActive = false;
    mPartialLine.clear();
}

void WorldSwitchInspector::consumeLine(const QString& line)
{
    static const QRegularExpression inputPattern(
        QStringLiteral(R"(\bWorldSwitchInput ([0-9]+) (pressed|held|released|cancelled)\s*$)"));
    static const QRegularExpression attemptPattern(QStringLiteral(
        R"(\bWorldSwitchAttempt ([0-9]+) ([0-9]+) ([0-9]+) (out-of-reach|blocked|stale-target|on|off|rejected) (\S+) (\S+)\s*$)"));
    const QRegularExpressionMatch input = inputPattern.match(line);
    if (input.hasMatch() == true)
    {
        const QString state = input.captured(2);
        QString message;
        if (state == QStringLiteral("pressed"))
        {
            message = QStringLiteral("Fresh E press");
        }
        else if (state == QStringLiteral("held"))
        {
            message = QStringLiteral("E held. No new attempt.");
        }
        else if (state == QStringLiteral("cancelled"))
        {
            message = QStringLiteral("E cleared after focus loss. Release it and press again.");
        }
        else
        {
            message = QStringLiteral("E released. No new attempt.");
        }
        mInput = QStringLiteral("Input tick %1 · %2").arg(input.captured(1), message);
        return;
    }
    const QRegularExpressionMatch attempt = attemptPattern.match(line);
    if (attempt.hasMatch() == false)
    {
        return;
    }
    constexpr int SWITCH_GROUP = 2;
    constexpr int LIGHT_GROUP = 3;
    constexpr int DECISION_GROUP = 4;
    constexpr int DISTANCE_GROUP = 5;
    constexpr int REACH_GROUP = 6;
    const foundation::uint64 id = attempt.captured(SWITCH_GROUP).toULongLong();
    const foundation::uint64 tick = attempt.captured(1).toULongLong();
    if (id == 0 || tick <= mAttempts.value(id).Tick ||
        (mAttempts.contains(id) == false && mAttempts.size() >= content::scene_format::MAX_WORLD_ENTITIES))
    {
        return;
    }
    mAttempts.insert(id,
                     {tick,
                      attempt.captured(LIGHT_GROUP).toULongLong(),
                      attempt.captured(DECISION_GROUP),
                      attempt.captured(DISTANCE_GROUP),
                      attempt.captured(REACH_GROUP)});
}

QString WorldSwitchInspector::DescribeInput() const
{
    return mIsActive == true && mInput.isEmpty() == false ? mInput : QString();
}

QString WorldSwitchInspector::DescribeAttempt(const WorldDocument& world, const QString& entity) const
{
    const Attempt attempt = mAttempts.value(ComputeEntitySourceId(entity));
    if (attempt.Tick == 0)
    {
        return mIsActive == true ? QStringLiteral("No attempt for this switch in this Play session.")
                                 : QStringLiteral("Start Play and press E to inspect an attempt.");
    }
    QString decision;
    if (attempt.Decision == QStringLiteral("out-of-reach"))
    {
        const QString distance = FormatMetres(attempt.Distance);
        const QString reach = FormatMetres(attempt.Reach);
        // The player's decision still establishes the ordering when display precision hides the gap.
        const QString measurement =
            distance == reach ? QStringLiteral("about %1 m away, just beyond the %2 m limit").arg(distance, reach)
                              : QStringLiteral("%1 m away, %2 m allowed").arg(distance, reach);
        decision = QStringLiteral("Out of reach (%1). Move closer, then press E again.").arg(measurement);
    }
    else if (attempt.Decision == QStringLiteral("blocked"))
    {
        decision =
            QStringLiteral("A Static Collider blocks the line of sight. Move to a clear position and press E again.");
    }
    else if (attempt.Decision == QStringLiteral("stale-target"))
    {
        decision =
            QStringLiteral("The target is no longer available. Choose another light in this rule and restart Play.");
    }
    else if (attempt.Decision == QStringLiteral("rejected"))
    {
        decision = QStringLiteral("Raster rejected the light change. Check the target Light and restart Play.");
    }
    else
    {
        decision =
            attempt.Decision == QStringLiteral("on") ? QStringLiteral("Turned on") : QStringLiteral("Turned off");
    }
    if (attempt.Light != 0)
    {
        QString target = QString::number(attempt.Light);
        for (const QJsonValue value : world.Draft().value(QStringLiteral("entities")).toArray())
        {
            const QJsonObject candidate = value.toObject();
            const QString key = world.GetEntityKey(candidate);
            if (ComputeEntitySourceId(key) == attempt.Light)
            {
                target = world.GetQualifiedEntityName(key);
                break;
            }
        }
        decision += QStringLiteral(" · Target %1").arg(target);
    }
    return (mIsActive == true ? QStringLiteral("E press · tick %1 · %2")
                              : QStringLiteral("Previous Play · E press · tick %1 · %2"))
        .arg(attempt.Tick)
        .arg(decision);
}
} // namespace ludus::editor
