#include "internal/render_script_operations.h"

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// The write call of an input's type.
[[nodiscard]] QString GetWriteCall(const RenderScriptCandidate& candidate)
{
    return candidate.Layout.toString() == QStringLiteral("UInt32") ? QStringLiteral("api.WriteUInt32")
                                                                   : QStringLiteral("api.WriteFloat32");
}

[[nodiscard]] QString GetAuthoredText(const RenderScriptCandidate& candidate)
{
    return QString::number(candidate.Authored.toDouble(1));
}
} // namespace

QVector<RenderScriptOperation> GetRenderScriptOperations(const RenderScriptCandidate& candidate)
{
    if (candidate.IsWrite == false)
    {
        return {
            {
                .Id = QStringLiteral("watch"),
                .Label = QStringLiteral("Watch the result"),
                .Description = QStringLiteral("Reports each value it reads."),
            },
            {
                .Id = QStringLiteral("average"),
                .Label = QStringLiteral("Running average"),
                .Description = QStringLiteral("Smooths the first value over successive reads and reports it."),
            },
            {
                .Id = QStringLiteral("change"),
                .Label = QStringLiteral("Change since the last read"),
                .Description = QStringLiteral("Reports the first value's difference from the previous read."),
            },
        };
    }
    QVector<RenderScriptOperation> operations{
        {
            .Id = QStringLiteral("hold"),
            .Label = QStringLiteral("Hold a value"),
            .Description = QStringLiteral("Writes one number, starting from the authored value."),
        },
    };
    if (candidate.Layout.toString() == QStringLiteral("UInt32"))
    {
        operations.append(
        {
            .Id = QStringLiteral("double"),
            .Label = QStringLiteral("Double on every run"),
            .Description = QStringLiteral("Starts at the authored count and doubles it up to 4096."),
        });
        return operations;
    }
    operations.append(
    {
        .Id = QStringLiteral("ease"),
        .Label = QStringLiteral("Ease toward a target"),
        .Description = QStringLiteral("Moves part of the way from the authored value to a target on every run."),
    });
    operations.append(
    {
        .Id = QStringLiteral("pulse"),
        .Label = QStringLiteral("Pulse over runs"),
        .Description = QStringLiteral("Varies the authored value along a sine wave."),
    });
    return operations;
}

QByteArray MakeRenderScriptSource(const QString& operation, const RenderScriptCandidate& candidate)
{
    const QString header =
        QStringLiteral("--!strict\n-- %1 %2.\n")
            .arg(candidate.IsWrite == true ? QStringLiteral("Drives") : QStringLiteral("Reads"), candidate.GetName());
    const QString write = GetWriteCall(candidate);
    const QString authored = GetAuthoredText(candidate);
    QString body;
    if (operation == QStringLiteral("hold"))
    {
        body = QStringLiteral("%1(1, %2)\n").arg(write, authored);
    }
    else if (operation == QStringLiteral("double"))
    {
        body = QStringLiteral("local doublings = math.min(event.State, 12)\n"
                              "%1(1, math.min(%2 * 2 ^ doublings, 4096))\n"
                              "api.SetState(event.State + 1)\n")
                   .arg(write, authored);
    }
    else if (operation == QStringLiteral("ease"))
    {
        body = QStringLiteral("local start = %2\n"
                              "local target = start * 2\n"
                              "-- State keeps the progress of this view, from 0 to 1.\n"
                              "local progress = event.State + (1 - event.State) * 0.1\n"
                              "%1(1, start + (target - start) * progress)\n"
                              "api.SetState(progress)\n")
                   .arg(write, authored);
    }
    else if (operation == QStringLiteral("pulse"))
    {
        body = QStringLiteral("local authored = %2\n"
                              "%1(1, authored * (1 + 0.25 * math.sin(event.State * 0.5)))\n"
                              "api.SetState(event.State + 1)\n")
                   .arg(write, authored);
    }
    else if (operation == QStringLiteral("watch"))
    {
        body = QStringLiteral("for index, value in event.Results or {} do\n"
                              "    api.Report(value)\n"
                              "end\n");
    }
    else if (operation == QStringLiteral("average"))
    {
        body = QStringLiteral("local value = event.Result or 0\n"
                              "-- State keeps the average; the first read starts it.\n"
                              "local average = if event.State == 0 then value else event.State + (value - event.State) "
                              "* 0.1\n"
                              "api.Report(average)\n"
                              "api.SetState(average)\n");
    }
    else if (operation == QStringLiteral("change"))
    {
        body = QStringLiteral("local value = event.Result or 0\n"
                              "api.Report(value - event.State)\n"
                              "api.SetState(value)\n");
    }
    else
    {
        return {};
    }
    return (header + body).toUtf8();
}

QString DescribeRenderScriptPortCall(const QJsonObject& port, int32 ordinal)
{
    if (port.value(QStringLiteral("access")).toString() != QStringLiteral("Write"))
    {
        return QStringLiteral("event.Results lists the values of every endpoint in this order.");
    }
    return QStringLiteral("Write it with api.Write%1(%2, value).")
        .arg(port.value(QStringLiteral("layout")).toString())
        .arg(ordinal);
}

QString MakeNativeRenderScriptStub(const QString& id, const RenderScriptCandidate& candidate)
{
    QString name = id;
    if (name.isEmpty() == false)
    {
        name.replace(0, 1, name.at(0).toUpper());
    }
    const QString body =
        candidate.IsWrite == false
            ? QStringLiteral("    // event.Results holds the granted fields in order.\n"
                             "    return outCommands.Report(event.Result);\n")
            : QStringLiteral("    static_cast<void>(event);\n"
                             "    return outCommands.Write(1, ludus::runtime::render_scripts::Kind::%1, %2);\n")
                  .arg(candidate.Layout.toString(), GetAuthoredText(candidate));
    return QStringLiteral("#include <ludus/runtime/render_scripts/host.hpp>\n\n"
                          "// Binds %1. Register it as Program::NativeOrNull with the same ports as the attachment.\n"
                          "ludus::runtime::render_scripts::Status\n"
                          "%2(const ludus::runtime::render_scripts::Event& event,\n"
                          "   ludus::runtime::render_scripts::Commands& outCommands) noexcept\n"
                          "{\n%3}\n")
        .arg(candidate.GetName(), name, body);
}

QString DescribeNativeRenderScriptSetup()
{
    return QStringLiteral(
        "C++ bound to a graph endpoint runs only in your own host. Copy the stub and register it there, or choose a "
        "Luau callback to run it here. To build and run C++ in the Editor, use render variables in View > Logic.");
}
} // namespace ludus::editor
