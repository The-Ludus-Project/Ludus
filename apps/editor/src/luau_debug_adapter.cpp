#include "internal/luau_debug_adapter.h"

#include <ludus/foundation/base/types.h>

#include <QJsonArray>

namespace ludus::editor
{
namespace
{
constexpr int TOP_FRAME_ID = 1;
constexpr int LOCALS_REFERENCE = 1;
constexpr int GAME_HOST_DEBUG_VERSION = 1;

QString FormatScriptValue(const QJsonObject& local)
{
    enum class Kind : foundation::uint8
    {
        Nil,
        Boolean,
        Number,
        String,
        Opaque,
        Nonfinite
    };
    const int kind = local.value(QStringLiteral("kind")).toInt(-1);
    if (kind < static_cast<int>(Kind::Nil) || kind > static_cast<int>(Kind::Nonfinite))
    {
        return QStringLiteral("unavailable");
    }
    switch (static_cast<Kind>(kind))
    {
        case Kind::Nil:
            return QStringLiteral("nil");
        case Kind::Boolean:
            return local.value(QStringLiteral("boolean")).toBool() == true ? QStringLiteral("true")
                                                                           : QStringLiteral("false");
        case Kind::Number:
            return QString::number(local.value(QStringLiteral("number")).toDouble());
        case Kind::String:
            return QStringLiteral("hex %1%2")
                .arg(local.value(QStringLiteral("bytes")).toString(),
                     local.value(QStringLiteral("truncated")).toBool() == true ? QStringLiteral("…") : QString());
        case Kind::Nonfinite:
            return QStringLiteral("unavailable (nonfinite)");
        case Kind::Opaque:
            return QStringLiteral("unavailable (opaque value)");
    }
    return QStringLiteral("unavailable");
}

QJsonObject MakeGameHostCommand(const QString& action, const QJsonObject& cursor)
{
    QJsonObject command{{QStringLiteral("version"), GAME_HOST_DEBUG_VERSION}, {QStringLiteral("action"), action}};
    for (const QString& key : {QStringLiteral("session"), QStringLiteral("execution"), QStringLiteral("stop")})
    {
        command.insert(key, cursor.value(key));
    }
    return command;
}
} // namespace

QJsonObject LuauDebugAdapter::makeResponse(const QJsonObject& request, const QString& error, const QJsonObject& body)
{
    QJsonObject response{
        {QStringLiteral("seq"), ++mSequence},
        {QStringLiteral("type"), QStringLiteral("response")},
        {QStringLiteral("request_seq"), request.value(QStringLiteral("seq"))},
        {QStringLiteral("command"), request.value(QStringLiteral("command"))},
        {QStringLiteral("success"), error.isEmpty()},
    };
    if (error.isEmpty() == true)
    {
        response.insert(QStringLiteral("body"), body);
    }
    else
    {
        response.insert(QStringLiteral("message"), error);
    }
    return response;
}

void LuauDebugAdapter::SetSnapshot(const QString& stop, const QJsonObject& snapshot)
{
    mStop = stop;
    mSnapshot = snapshot;
}

// Match the Debug Adapter Protocol stackTrace, scopes and variables bodies. The source name is
// the provider's cooked chunk name; editor-side source resolution owns the authored revision.
QJsonObject LuauDebugAdapter::Request(const QJsonObject& request, const QString& stop)
{
    const QString command = request.value(QStringLiteral("command")).toString();
    const QJsonObject arguments = request.value(QStringLiteral("arguments")).toObject();
    if (command == QStringLiteral("initialize"))
    {
        return makeResponse(request,
                            {},
                            {{QStringLiteral("supportsConditionalBreakpoints"), false},
                             {QStringLiteral("supportsHitConditionalBreakpoints"), false},
                             {QStringLiteral("supportsLogPoints"), false},
                             {QStringLiteral("supportsRestartRequest"), true}});
    }
    if (stop.isEmpty() == true || stop != mStop || mSnapshot.value(QStringLiteral("partial")).toBool() == false)
    {
        return makeResponse(request, QStringLiteral("The Luau stop has expired."));
    }
    const QJsonArray copiedFrames = mSnapshot.value(QStringLiteral("frames")).toArray();
    if (command == QStringLiteral("threads"))
    {
        const QJsonObject invocation{{QStringLiteral("id"), INVOCATION_THREAD_ID},
                                     {QStringLiteral("name"), QStringLiteral("Hosted Luau invocation")}};
        return makeResponse(request, {}, {{QStringLiteral("threads"), QJsonArray{invocation}}});
    }
    if (command == QStringLiteral("stackTrace") &&
        arguments.value(QStringLiteral("threadId")).toInt() == INVOCATION_THREAD_ID)
    {
        const int total = static_cast<int>(copiedFrames.size());
        const int start = arguments.value(QStringLiteral("startFrame")).toInt();
        const int levels = arguments.value(QStringLiteral("levels")).toInt();
        if (start < 0 || levels < 0)
        {
            return makeResponse(request, QStringLiteral("Invalid Luau stack range."));
        }
        QJsonArray frames;
        for (int index = start; index < total && (levels == 0 || index - start < levels); ++index)
        {
            const QJsonObject frame = copiedFrames.at(index).toObject();
            const QString function = frame.value(QStringLiteral("function")).toString();
            frames.append(QJsonObject{
                {QStringLiteral("id"), index + TOP_FRAME_ID},
                {QStringLiteral("name"), function.isEmpty() == true ? QStringLiteral("(anonymous)") : function},
                {QStringLiteral("source"),
                 QJsonObject{{QStringLiteral("name"), frame.value(QStringLiteral("source"))},
                             {QStringLiteral("adapterData"), frame.value(QStringLiteral("node"))}}},
                {QStringLiteral("line"), frame.value(QStringLiteral("line"))},
                {QStringLiteral("column"), 0}});
        }
        return makeResponse(request,
                            {},
                            {{QStringLiteral("stackFrames"), frames}, {QStringLiteral("totalFrames"), total}});
    }
    if (command == QStringLiteral("scopes"))
    {
        const int frame = arguments.value(QStringLiteral("frameId")).toInt();
        if (frame < TOP_FRAME_ID || frame - TOP_FRAME_ID >= copiedFrames.size())
        {
            return makeResponse(request, QStringLiteral("This Luau frame is unavailable."));
        }
        if (frame != TOP_FRAME_ID)
        {
            return makeResponse(request, QStringLiteral("The Luau provider copies locals for the top frame only."));
        }
        const QJsonObject scope{{QStringLiteral("name"), QStringLiteral("Locals")},
                                {QStringLiteral("variablesReference"), LOCALS_REFERENCE},
                                {QStringLiteral("expensive"), false}};
        return makeResponse(request, {}, {{QStringLiteral("scopes"), QJsonArray{scope}}});
    }
    if (command == QStringLiteral("variables") && copiedFrames.isEmpty() == false &&
        arguments.value(QStringLiteral("variablesReference")).toInt() == LOCALS_REFERENCE)
    {
        QJsonArray variables;
        for (const QJsonValue entry : mSnapshot.value(QStringLiteral("locals")).toArray())
        {
            const QJsonObject local = entry.toObject();
            variables.append(QJsonObject{{QStringLiteral("name"), local.value(QStringLiteral("name"))},
                                         {QStringLiteral("value"), FormatScriptValue(local)},
                                         {QStringLiteral("variablesReference"), 0}});
        }
        return makeResponse(request, {}, {{QStringLiteral("variables"), variables}});
    }
    return makeResponse(request, QStringLiteral("This DAP request is unavailable for hosted Luau."));
}

QJsonObject LuauDebugAdapter::MakeExecutionCommand(const QString& command, const QJsonObject& cursor)
{
    if (command == QStringLiteral("continue") || command == QStringLiteral("restart"))
    {
        return MakeGameHostCommand(command, cursor);
    }
    if (command == QStringLiteral("next"))
    {
        return MakeGameHostCommand(QStringLiteral("over"), cursor);
    }
    if (command == QStringLiteral("stepIn"))
    {
        return MakeGameHostCommand(QStringLiteral("into"), cursor);
    }
    if (command == QStringLiteral("stepOut"))
    {
        return MakeGameHostCommand(QStringLiteral("out"), cursor);
    }
    return {};
}

QJsonObject LuauDebugAdapter::MakeBreakpointChange(const QString& asset,
                                                   const QJsonObject& breakpoint,
                                                   bool shouldEnable,
                                                   const QJsonObject& cursor)
{
    if (breakpoint.contains(QStringLiteral("condition")) == true ||
        breakpoint.contains(QStringLiteral("hitCondition")) == true ||
        breakpoint.contains(QStringLiteral("logMessage")) == true)
    {
        return {};
    }
    QJsonObject command = MakeGameHostCommand(QStringLiteral("breakpoint"), cursor);
    command.insert(QStringLiteral("asset"), asset);
    command.insert(QStringLiteral("line"), breakpoint.value(QStringLiteral("line")));
    command.insert(QStringLiteral("enabled"), shouldEnable);
    return command;
}
} // namespace ludus::editor
