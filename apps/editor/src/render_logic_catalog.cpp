#include "internal/render_logic_catalog.h"

#include <QRegularExpression>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString HEADER = QStringLiteral("-- ludus-operation: ");
const QString CUSTOM = QStringLiteral("Custom");

[[nodiscard]] QString GetWriteCall(const QString& type)
{
    return type == QStringLiteral("UInt32") ? QStringLiteral("api.WriteUInt32") : QStringLiteral("api.WriteFloat32");
}

/// One-based position of a variable among the inputs a script receives. Zero when the event does not read it.
[[nodiscard]] qsizetype FindInput(const RenderEvent& event, const QString& variable)
{
    const QStringList inputs =
        event.GetVariables(RenderVariableAccess::Read) + event.GetVariables(RenderVariableAccess::Previous);
    return inputs.indexOf(variable) + 1;
}

/// Replace the number in every match of pattern, whose first group precedes it and whose third follows it.
[[nodiscard]] QString RenumberCalls(const QString& text,
                                    const QRegularExpression& pattern,
                                    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): in the order they change.
                                    const QStringList& before,
                                    const QStringList& after)
{
    constexpr int32 NUMBER_GROUP = 2;
    constexpr int32 REST_GROUP = 3;
    QString result;
    qsizetype end = 0;
    QRegularExpressionMatchIterator matches = pattern.globalMatch(text);
    while (matches.hasNext() == true)
    {
        const QRegularExpressionMatch match = matches.next();
        const QString name = before.value(match.captured(NUMBER_GROUP).toLongLong() - 1);
        const qsizetype position = name.isNull() == true ? -1 : after.indexOf(name);
        result += QStringView(text).sliced(end, match.capturedStart() - end);
        result += name.isNull() == true ? match.captured()
                  : position >= 0       ? match.captured(1) + QString::number(position + 1) + match.captured(REST_GROUP)
                  : match.captured(1).startsWith(QStringLiteral("event")) == true
                      ? QStringLiteral("error(\"%1 is no longer an input\")").arg(name)
                      : QStringLiteral("error(\"%1 is no longer an output\", ").arg(name);
        end = match.capturedEnd();
    }
    // Qt 6.4 appends a view but has no operator+ for one.
    result += QStringView(text).sliced(end);
    return result;
}

/// Code before the write of a reduction, which leaves its result in `total`.
[[nodiscard]] QString GetReduction(const QString& operation)
{
    if (operation == QStringLiteral("Minimum") || operation == QStringLiteral("Maximum"))
    {
        return QStringLiteral("local total = values[1] or 0\n"
                              "for _, value in values do\n"
                              "    total = math.%1(total, value)\n"
                              "end\n")
            .arg(operation == QStringLiteral("Minimum") ? QStringLiteral("min") : QStringLiteral("max"));
    }
    if (operation == QStringLiteral("Multiply"))
    {
        return QStringLiteral("local total = 1\n"
                              "for _, value in values do\n"
                              "    total *= value\n"
                              "end\n");
    }
    const QString sum = QStringLiteral("local total = 0\n"
                                       "for _, value in values do\n"
                                       "    total += value\n"
                                       "end\n");
    return operation == QStringLiteral("Average") ? sum + QStringLiteral("total /= math.max(#values, 1)\n") : sum;
}
} // namespace

const QVector<RenderLogicOperation>& GetRenderLogicOperations()
{
    static const QVector<RenderLogicOperation> OPERATIONS{
        {QStringLiteral("Sum"),
         QStringLiteral("Sum"),
         QStringLiteral("Add variables, or every value of a completed result such as a sensor buffer."),
         {},
         {},
         RenderLogicShape::Reduce},
        {QStringLiteral("Average"),
         QStringLiteral("Average"),
         QStringLiteral("Average variables, or every value of a completed result."),
         {},
         {},
         RenderLogicShape::Reduce},
        {QStringLiteral("Minimum"),
         QStringLiteral("Minimum"),
         QStringLiteral("Keep the smallest of the values."),
         {},
         {},
         RenderLogicShape::Reduce},
        {QStringLiteral("Maximum"),
         QStringLiteral("Maximum"),
         QStringLiteral("Keep the largest of the values."),
         {},
         {},
         RenderLogicShape::Reduce},
        {QStringLiteral("Multiply"),
         QStringLiteral("Multiply"),
         QStringLiteral("Multiply variables."),
         {},
         {},
         RenderLogicShape::Reduce},
        {QStringLiteral("Divide"),
         QStringLiteral("Divide"),
         QStringLiteral("Divide one variable by another. Keeps its last value while the divisor is zero."),
         QStringLiteral("Value"),
         QStringLiteral("Divided by"),
         RenderLogicShape::Pair},
        {QStringLiteral("Compare"),
         QStringLiteral("Compare"),
         QStringLiteral("Relative difference of a value from its reference, as a percentage."),
         QStringLiteral("Value"),
         QStringLiteral("Reference"),
         RenderLogicShape::Pair},
        {QStringLiteral("Supply"),
         QStringLiteral("Supply a Graph Input"),
         QStringLiteral("Draw with a variable's value, such as an exposure, before each render."),
         {},
         {},
         RenderLogicShape::Supply},
        {QStringLiteral("Watch"),
         QStringLiteral("Watch"),
         QStringLiteral("Show values while you work. Left out of released games."),
         {},
         {},
         RenderLogicShape::Observe},
        {QStringLiteral("Log"),
         QStringLiteral("Log"),
         QStringLiteral("Keep a list of the last runs with their values. Left out of released games."),
         {},
         {},
         RenderLogicShape::Observe},
        {CUSTOM,
         QStringLiteral("New Luau Callback"),
         QStringLiteral("Start from a typed stub and write the body yourself."),
         {},
         {},
         RenderLogicShape::Custom},
    };
    return OPERATIONS;
}

const RenderLogicOperation* FindRenderLogicOperationOrNull(const QString& id)
{
    for (const RenderLogicOperation& operation : GetRenderLogicOperations())
    {
        if (operation.Id == id)
        {
            return &operation;
        }
    }
    return nullptr;
}

QByteArray MakeRenderLogicSource(const QString& operation,
                                 const RenderEvent& event,
                                 const QStringList& operands,
                                 const QStringList& outputTypes)
{
    const RenderLogicOperation* operationOrNull = FindRenderLogicOperationOrNull(operation);
    if (operationOrNull == nullptr)
    {
        return {};
    }
    const bool hasResults = event.Attachment.IsReader();
    const QString write = outputTypes.isEmpty() == true ? QString() : GetWriteCall(outputTypes.first());
    const QString values = hasResults == true ? QStringLiteral("local values = event.Results or {}\n")
                                              : QStringLiteral("local values = event.Inputs\n");
    QString text = QStringLiteral("--!strict\n") + HEADER + operation + QLatin1Char('\n');
    switch (operationOrNull->Shape)
    {
        case RenderLogicShape::Reduce:
            text += values + GetReduction(operation) + QStringLiteral("%1(1, total)\n").arg(write);
            break;
        case RenderLogicShape::Pair: {
            const qsizetype first = operands.size() < 2 ? 0 : FindInput(event, operands.first());
            const qsizetype second = operands.size() < 2 ? 0 : FindInput(event, operands.last());
            if (first == 0 || second == 0)
            {
                return {};
            }
            text += QStringLiteral("local value = event.Inputs[%1]\nlocal %3 = event.Inputs[%2]\n")
                        .arg(first)
                        .arg(second)
                        .arg(operation == QStringLiteral("Divide") ? QStringLiteral("divisor")
                                                                   : QStringLiteral("reference"));
            text += operation == QStringLiteral("Divide")
                        ? QStringLiteral("if divisor ~= 0 then\n    %1(1, value / divisor)\nend\n").arg(write)
                        : QStringLiteral("if reference ~= 0 then\n"
                                         "    %1(1, math.abs(value - reference) / math.abs(reference) * 100)\n"
                                         "end\n")
                              .arg(write);
            break;
        }
        case RenderLogicShape::Supply:
            text += QStringLiteral("%1(1, event.Inputs[1])\n").arg(write);
            break;
        case RenderLogicShape::Observe:
            text += values + QStringLiteral("for index, value in values do\n"
                                            "    if index <= 60 then\n"
                                            "        api.Report(value)\n"
                                            "    end\n"
                                            "end\n");
            break;
        case RenderLogicShape::Custom: {
            // The stub is the author's from the start.
            text = QStringLiteral("--!strict\n");
            const QStringList inputs =
                event.GetVariables(RenderVariableAccess::Read) + event.GetVariables(RenderVariableAccess::Previous);
            for (qsizetype index = 0; index < inputs.size(); ++index)
            {
                text += QStringLiteral("local %1 = event.Inputs[%2]\n")
                            .arg(QString(inputs.at(index)).replace(QLatin1Char('-'), QLatin1Char('_')))
                            .arg(index + 1);
            }
            const QString seed = inputs.isEmpty() == true
                                     ? QStringLiteral("0")
                                     : QString(inputs.first()).replace(QLatin1Char('-'), QLatin1Char('_'));
            for (qsizetype index = 0; index < outputTypes.size(); ++index)
            {
                text +=
                    QStringLiteral("%1(%2, %3)\n").arg(GetWriteCall(outputTypes.at(index))).arg(index + 1).arg(seed);
            }
            if (outputTypes.isEmpty() == true)
            {
                text += QStringLiteral("api.Report(%1)\n").arg(seed);
            }
            break;
        }
    }
    return text.toUtf8();
}

QString ReadRenderLogicOperation(const QByteArray& source)
{
    constexpr qsizetype HEADER_LINES = 2;
    const QStringList lines = QString::fromUtf8(source).split(QLatin1Char('\n'));
    for (const QString& line : lines.first(qMin(lines.size(), HEADER_LINES)))
    {
        if (line.startsWith(HEADER) == true)
        {
            const QString id = line.mid(HEADER.size()).trimmed();
            return FindRenderLogicOperationOrNull(id) == nullptr ? QString() : id;
        }
    }
    return {};
}

QString DescribeRenderLogicConnection(const QByteArray& source, const RenderEvent& event, RenderVariableAccess access)
{
    const RenderLogicOperation* operationOrNull = FindRenderLogicOperationOrNull(ReadRenderLogicOperation(source));
    if (operationOrNull == nullptr || access == RenderVariableAccess::None)
    {
        return {};
    }
    const QString alternative = QStringLiteral(" Add another event, or delete the line \"%1%2\" to edit its code "
                                               "yourself.")
                                    .arg(HEADER, operationOrNull->Id);
    if (access == RenderVariableAccess::Write)
    {
        const bool isFull = operationOrNull->Shape == RenderLogicShape::Supply ||
                            operationOrNull->Shape == RenderLogicShape::Observe ||
                            event.GetVariables(RenderVariableAccess::Write).isEmpty() == false;
        return isFull == true ? QStringLiteral("%1 has no free output.").arg(operationOrNull->Label) + alternative
                              : QString();
    }
    if (event.Attachment.IsReader() == true)
    {
        return QStringLiteral("%1 already takes the values of a completed result.").arg(operationOrNull->Label) +
               alternative;
    }
    return operationOrNull->Shape == RenderLogicShape::Pair || operationOrNull->Shape == RenderLogicShape::Supply
               ? QStringLiteral("%1 takes a fixed number of inputs.").arg(operationOrNull->Label) + alternative
               : QString();
}

QByteArray RenumberRenderLogicSource(const QByteArray& source,
                                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): in the order they change.
                                     const QStringList& inputsBefore,
                                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): inputs, then outputs.
                                     const QStringList& inputsAfter,
                                     const QStringList& outputsBefore,
                                     const QStringList& outputsAfter)
{
    static const QRegularExpression INPUT(QStringLiteral("(event\\.Inputs\\[\\s*)(\\d+)(\\s*\\])"));
    static const QRegularExpression OUTPUT(QStringLiteral("(api\\.Write(?:Float32|UInt32)\\(\\s*)(\\d+)(\\s*,\\s*)"));
    const QString text = RenumberCalls(QString::fromUtf8(source), INPUT, inputsBefore, inputsAfter);
    return RenumberCalls(text, OUTPUT, outputsBefore, outputsAfter).toUtf8();
}

RenderVariableAccess
GetRenderLogicAccess(const RenderVariable& variable, const QString& trigger, const QVector<RenderEvent>& events)
{
    // The order that render_variables.py enforces (PHASE_ORDER).
    static const QStringList PHASES{QStringLiteral("Activated"),
                                    QStringLiteral("InputsChanged"),
                                    QStringLiteral("HostFrame"),
                                    QStringLiteral("BeforeRender")};
    for (const RenderEvent& event : events)
    {
        if (event.Attachment.Id != variable.Writer || event.GetTrigger() == trigger)
        {
            continue;
        }
        const qsizetype start = PHASES.indexOf(event.GetTrigger());
        const qsizetype end = PHASES.indexOf(trigger);
        return start < 0 || (end >= 0 && start > end) ? RenderVariableAccess::Previous : RenderVariableAccess::Read;
    }
    return RenderVariableAccess::Read;
}

QString GetRenderLogicTrigger(const QStringList& reads,
                              const QVector<RenderVariable>& variables,
                              const QVector<RenderEvent>& events)
{
    QString trigger = QStringLiteral("InputsChanged");
    for (const RenderVariable& variable : variables)
    {
        for (const RenderEvent& event : events)
        {
            if (reads.contains(variable.Id) == true && variable.Writer == event.Attachment.Id)
            {
                // A value written at a boundary exists only from there on.
                const QString written = event.GetTrigger();
                trigger = event.IsCompletion() == true || written == QStringLiteral("HostFrame") ||
                                  written == QStringLiteral("BeforeRender")
                              ? written
                              : trigger;
            }
        }
    }
    return trigger;
}
} // namespace ludus::editor
