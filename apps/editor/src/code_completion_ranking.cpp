#include "internal/code_completion_ranking.h"

#include <ludus/foundation/base/core.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

namespace ludus::editor
{
namespace
{
using namespace foundation;

// A parameter label longer than this is not read; it is no declaration an operand could fit.
constexpr qsizetype MAX_PARAMETER_LABEL_UNITS = 512;

// Types compare without white space, so `Texture2D<float4,2>` equals `Texture2D<float4, 2>`.
QString NormalizeType(const QString& type)
{
    QString result;
    result.reserve(type.size());
    for (const QChar character : type)
    {
        if (character.isSpace() == false)
        {
            result.append(character);
        }
    }
    return result;
}

bool ParseParameterLabel(const QString& label, CodeExpectedParameter& outParameter)
{
    QString declaration = label.trimmed();
    const qsizetype defaultValue = declaration.indexOf(QLatin1Char('='));
    if (defaultValue >= 0)
    {
        declaration = declaration.left(defaultValue).trimmed();
    }
    static const QRegularExpression MODIFIER(QStringLiteral(R"(^(in|out|inout|ref|const|uniform|constref)\s+)"));
    bool shouldBeWritable = false;
    while (true)
    {
        const QRegularExpressionMatch match = MODIFIER.match(declaration);
        if (match.hasMatch() == false)
        {
            break;
        }
        const QString modifier = match.captured(1);
        shouldBeWritable = shouldBeWritable == true || modifier == QStringLiteral("out") ||
                           modifier == QStringLiteral("inout") || modifier == QStringLiteral("ref");
        declaration = declaration.mid(match.capturedLength()).trimmed();
    }
    // `Type name` or `Type name[N]`; a label that is only a type keeps all of it.
    static const QRegularExpression NAMED(QStringLiteral(R"(^(.*\S)\s+[A-Za-z_][A-Za-z0-9_]*\s*(\[[^\]]*\])?$)"));
    const QRegularExpressionMatch named = NAMED.match(declaration);
    QString type = named.hasMatch() == true ? named.captured(1) + named.captured(2) : declaration;
    type = type.trimmed();
    if (type.isEmpty() == true)
    {
        return false;
    }
    outParameter = { .Label = label.trimmed(), .Type = type, .ShouldBeWritable = shouldBeWritable };
    return true;
}

} // namespace

bool ReadCodeExpectedParameter(const QJsonValue& signatureHelp, CodeExpectedParameter& outParameter)
{
    const QJsonObject help = signatureHelp.toObject();
    const QJsonArray signatures = help.value(QStringLiteral("signatures")).toArray();
    const int32 active = help.value(QStringLiteral("activeSignature")).toInt();
    if (active < 0 || active >= signatures.size())
    {
        return false;
    }
    const QJsonObject signature = signatures.at(active).toObject();
    const QString signatureLabel = signature.value(QStringLiteral("label")).toString();
    const QJsonArray parameters = signature.value(QStringLiteral("parameters")).toArray();
    const int32 parameterIndex =
        signature.value(QStringLiteral("activeParameter")).toInt(help.value(QStringLiteral("activeParameter")).toInt());
    if (parameterIndex < 0 || parameterIndex >= parameters.size())
    {
        return false;
    }
    const QJsonValue label = parameters.at(parameterIndex).toObject().value(QStringLiteral("label"));
    QString text;
    if (label.isString() == true)
    {
        text = label.toString();
    }
    else
    {
        const QJsonArray range = label.toArray();
        const int32 start = range.size() == 2 ? range.at(0).toInt(-1) : -1;
        const int32 end = range.size() == 2 ? range.at(1).toInt(-1) : -1;
        if (start < 0 || end < start || end > signatureLabel.size())
        {
            return false;
        }
        text = signatureLabel.mid(start, end - start);
    }
    if (text.size() > MAX_PARAMETER_LABEL_UNITS)
    {
        return false;
    }
    return ParseParameterLabel(text, outParameter);
}

CodeCompletionOperands::CodeCompletionOperands(const CodeCompletionContexts& contexts)
{
    const CodeCompletionContext* selectedOrNull = nullptr;
    for (const CodeCompletionContext& context : contexts.Contexts)
    {
        if (context.Identity == contexts.Selected)
        {
            selectedOrNull = &context;
        }
    }
    if (selectedOrNull == nullptr)
    {
        return;
    }
    QList<QSet<QString>> declared;
    declared.reserve(contexts.Contexts.size());
    for (const CodeCompletionContext& context : contexts.Contexts)
    {
        QSet<QString> names;
        for (const CodeContextOperand& operand : context.Operands)
        {
            names.insert(operand.Name);
        }
        declared.append(names);
    }
    for (const CodeContextOperand& operand : selectedOrNull->Operands)
    {
        Entry entry{ .Operand = operand, .MissingFrom = {} };
        for (qsizetype index = 0; index < contexts.Contexts.size(); ++index)
        {
            if (declared.at(index).contains(operand.Name) == false)
            {
                entry.MissingFrom.append(contexts.Contexts.at(index).Identity);
            }
        }
        mSelected.insert(operand.Name, entry);
    }
}

bool CodeCompletionOperands::IsEmpty() const noexcept
{
    return mSelected.isEmpty();
}

CodeOperandAssessment CodeCompletionOperands::Assess(const QString& label, const CodeExpectedParameter& expected) const
{
    CodeOperandAssessment result;
    const QHash<QString, Entry>::const_iterator found = mSelected.constFind(label);
    if (found == mSelected.cend())
    {
        return result;
    }
    const CodeContextOperand& operand = found->Operand;
    result.Type = operand.Type;
    QStringList notes;
    if (expected.Type.isEmpty() == false)
    {
        const QString type = NormalizeType(expected.Type);
        const bool isTypeMatch = type == NormalizeType(operand.Type) || type == NormalizeType(operand.ValueType);
        const bool isAccessMatch = expected.ShouldBeWritable == false || operand.IsWritable == true;
        if (isTypeMatch == true && isAccessMatch == true)
        {
            result.Fit = CodeOperandFit::Compatible;
            notes.append(QStringLiteral("fits %1").arg(expected.Label));
        }
        else
        {
            result.Fit = CodeOperandFit::Incompatible;
            notes.append(isTypeMatch == true ? QStringLiteral("read-only; %1 is written").arg(expected.Label)
                                             : QStringLiteral("parameter expects %1").arg(expected.Type));
        }
    }
    if (found->MissingFrom.isEmpty() == false)
    {
        const QString contexts = found->MissingFrom.join(QStringLiteral(", "));
        notes.append(QStringLiteral("not declared in %1").arg(contexts));
        result.Explanation =
            QStringLiteral("The build compiles this source in every context, and %1 does not declare %2, so the "
                           "build would reject it there. Add a %2 binding to %1, or use a name every context "
                           "declares.")
                .arg(contexts, label);
    }
    result.Note = notes.join(QStringLiteral(" · "));
    return result;
}
} // namespace ludus::editor
