#include "internal/render_graph_shader_entries.h"
#include "internal/render_graph_shader_creation.h"
#include "internal/render_graph_shader_edits.h"

#include <QList>
#include <QRegularExpression>
#include <QSet>

namespace ludus::editor
{
namespace
{
struct Definition final
{
    QString Name;
    QString Signature;
    qsizetype Begin = 0;
    qsizetype End = 0;
    qsizetype NameOffset = 0;
};

struct ShaderFile final
{
    QString Masked;
    QList<Definition> Definitions;
    QSet<QString> Ambiguous;
    QString Problem;
};

bool IsEntryName(const QString& name)
{
    static const QRegularExpression IDENTIFIER(QStringLiteral("\\A[A-Za-z][A-Za-z0-9_]{0,62}\\z"));
    static const QStringList RESERVED = QStringLiteral(LUDUS_EDITOR_SHADER_RESERVED).split(QLatin1Char(','));
    return IDENTIFIER.match(name).hasMatch() == true && RESERVED.contains(name) == false;
}

// Only accept the editor's ordinary callback declarations. Parameter names and explicit copy-in
// don't affect the interface. Keep output directions and function-specific resource types distinct.
Definition ReadDefinition(const QString& header, qsizetype start)
{
    static const QRegularExpression HEADER(QStringLiteral(
        R"(\A\s*(?<attributes>(?:\[[^\[\]{};]+\]\s*)*)(?<result>\w+)\s+(?<name>\w+)\s*\((?<parameters>[^()]*)\)\s*\z)"));
    static const QRegularExpression PARAMETER(
        QStringLiteral(R"(\A(?:(?<direction>in|out|inout) )?(?<type>\w+) \w+\z)"));
    const QRegularExpressionMatch match = HEADER.match(header);
    if (match.hasMatch() == false)
    {
        return {};
    }
    Definition definition;
    definition.Name = match.captured(QStringLiteral("name"));
    definition.NameOffset = start + match.capturedStart(QStringLiteral("name"));
    definition.Begin = start + match.capturedStart(QStringLiteral("attributes"));
    QString attributes = match.captured(QStringLiteral("attributes"));
    attributes.remove(QRegularExpression(QStringLiteral("\\s+")));
    definition.Signature = attributes + match.captured(QStringLiteral("result"));
    const QString parameters = match.captured(QStringLiteral("parameters")).simplified();
    if (parameters.isEmpty() == false)
    {
        for (const QString& field : parameters.split(QLatin1Char(',')))
        {
            const QRegularExpressionMatch parameter = PARAMETER.match(field.trimmed());
            if (parameter.hasMatch() == false)
            {
                return {};
            }
            QString type = parameter.captured(QStringLiteral("type"));
            if (type == definition.Name + QStringLiteral("Resources"))
            {
                type = QStringLiteral("$Resources");
            }
            const QString direction = parameter.captured(QStringLiteral("direction"));
            definition.Signature += QLatin1Char(',') + (direction == QStringLiteral("in") ? QString() : direction) +
                                    QLatin1Char(':') + type;
        }
    }
    return definition;
}

// One code unit per byte keeps edit ranges exact even around UTF-8 comments. Walk balanced
// top-level bodies only, skipping strings, comments, prototypes, structs and calls.
ShaderFile ReadShaderFile(const QByteArray& bytes)
{
    ShaderFile file;
    const QByteArray marker = QByteArrayLiteral("\xef\xbb\xbf");
    QString text = QString::fromLatin1(bytes);
    if (bytes.startsWith(marker) == true)
    {
        text.replace(0, marker.size(), QString(marker.size(), QLatin1Char(' ')));
    }
    QString declarations;
    if (MaskShaderSource(text, declarations, file.Masked) == false)
    {
        file.Problem = QStringLiteral("Close the shader comment or string before editing entry points.");
        return file;
    }
    static const QRegularExpression DIRECTIVE(QStringLiteral(R"((?m)^[ \t]*#[^\r\n]*)"));
    QRegularExpressionMatchIterator directives = DIRECTIVE.globalMatch(file.Masked);
    while (directives.hasNext() == true)
    {
        const QRegularExpressionMatch directive = directives.next();
        if (directive.captured().simplified() != QStringLiteral("#include"))
        {
            file.Problem =
                QStringLiteral("Move conditional or macro declarations into an include before editing entries.");
            return file;
        }
        declarations.replace(directive.capturedStart(),
                             directive.capturedLength(),
                             QString(directive.capturedLength(), QLatin1Char(' ')));
    }
    QSet<QString> seen;
    qsizetype depth = 0;
    qsizetype start = 0;
    Definition current;
    for (qsizetype index = start; index < file.Masked.size(); ++index)
    {
        const QChar character = file.Masked.at(index);
        if (character == QLatin1Char('{'))
        {
            if (depth == 0)
            {
                current = ReadDefinition(declarations.mid(start, index - start), start);
            }
            ++depth;
        }
        else if (character == QLatin1Char('}'))
        {
            --depth;
            if (depth < 0)
            {
                break;
            }
            if (depth == 0)
            {
                start = index + 1;
                if (current.Name.isEmpty() == false)
                {
                    current.End = start;
                    if (seen.contains(current.Name) == true)
                    {
                        file.Ambiguous.insert(current.Name);
                    }
                    seen.insert(current.Name);
                    file.Definitions.append(current);
                }
            }
        }
        else if (character == QLatin1Char(';') && depth == 0)
        {
            start = index + 1;
        }
    }
    if (depth != 0 || declarations.mid(start).trimmed().isEmpty() == false)
    {
        file.Problem = QStringLiteral("Finish the shader declarations and balance the braces before editing entries.");
    }
    return file;
}

struct EntryInterface final
{
    QByteArray Stub;
    QString Signature;
};

EntryInterface GetInterface(const ShaderFile& file, const QJsonObject& program)
{
    const QString function = program.value(QStringLiteral("function")).toString();
    bool hasResources = false;
    for (const Definition& entry : file.Definitions)
    {
        if (entry.Name == function && entry.Signature.endsWith(QStringLiteral(":$Resources")) == true)
        {
            hasResources = true;
        }
    }
    hasResources = program.value(QStringLiteral("graph_resources")).toBool(hasResources);
    const QByteArray generated = MakeShaderEntryTemplate(program, hasResources);
    if (generated.isEmpty() == true)
    {
        return {};
    }
    const ShaderFile model = ReadShaderFile(generated);
    for (const Definition& definition : model.Definitions)
    {
        if (definition.Name == QStringLiteral("ShaderMain"))
        {
            return {generated.mid(definition.Begin, definition.End - definition.Begin), definition.Signature};
        }
    }
    return {};
}

ShaderEntryChoices GetChoices(const ShaderFile& file, const EntryInterface& contract)
{
    ShaderEntryChoices choices;
    choices.Problem = file.Problem;
    if (choices.Problem.isEmpty() == false)
    {
        return choices;
    }
    if (contract.Signature.isEmpty() == true)
    {
        choices.Problem = QStringLiteral("Choose a program with a supported stage and complete interface.");
        return choices;
    }
    for (const Definition& definition : file.Definitions)
    {
        if (definition.Signature == contract.Signature && file.Ambiguous.contains(definition.Name) == false &&
            IsEntryName(definition.Name) == true)
        {
            choices.Functions.append(definition.Name);
        }
    }
    return choices;
}
} // namespace

ShaderEntryChoices ListShaderEntries(const QByteArray& source, const QJsonObject& program)
{
    const ShaderFile file = ReadShaderFile(source);
    return GetChoices(file, GetInterface(file, program));
}

foundation::int32 FindShaderDefinitionLine(const QByteArray& source, const QString& function)
{
    const ShaderFile file = ReadShaderFile(source);
    for (const Definition& definition : file.Definitions)
    {
        if (definition.Name == function && file.Ambiguous.contains(function) == false)
        {
            return static_cast<foundation::int32>(file.Masked.left(definition.NameOffset).count(QLatin1Char('\n')) + 1);
        }
    }
    return 0;
}

bool PrepareShaderEntrySource(QByteArray& inoutSource,
                              const QJsonObject& program,
                              const ShaderEntryEdit& edit,
                              QString& outError)
{
    const ShaderFile file = ReadShaderFile(inoutSource);
    const EntryInterface contract = GetInterface(file, program);
    const ShaderEntryChoices choices = GetChoices(file, contract);
    outError = choices.Problem;
    if (outError.isEmpty() == false)
    {
        return false;
    }
    if (IsEntryName(edit.Function) == false)
    {
        outError =
            QStringLiteral("Use a non-reserved name of 1–63 ASCII letters, digits or '_', starting with a letter.");
        return false;
    }
    const QRegularExpression reference(QStringLiteral("\\b%1(?:Resources)?\\b").arg(edit.Function));
    if (edit.Action == ShaderEntryAction::Add)
    {
        if (file.Masked.contains(reference) == true)
        {
            outError = QStringLiteral("'%1' is already used in %2. Select it or enter another name.")
                           .arg(edit.Function, edit.Stage.Source);
            return false;
        }
        QByteArray stub = contract.Stub;
        stub.replace("ShaderMainResources resources", edit.Function.toUtf8() + "Resources resources");
        stub.replace(" ShaderMain(", " " + edit.Function.toUtf8() + "(");
        const QByteArray newline =
            inoutSource.contains("\r\n") == true ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
        stub.replace("\n", newline);
        inoutSource += newline + newline + stub + newline;
        return true;
    }
    if (choices.Functions.contains(edit.Function) == false)
    {
        outError =
            QStringLiteral(
                "Choose a unique %1 definition in %2. Check its return type and parameters or add an entry point.")
                .arg(edit.Stage.Stage, edit.Stage.Source);
        return false;
    }
    if (edit.Action == ShaderEntryAction::Delete)
    {
        for (const Definition& definition : file.Definitions)
        {
            if (definition.Name == edit.Function)
            {
                if (file.Masked.left(definition.Begin).contains(reference) == true ||
                    file.Masked.mid(definition.End).contains(reference) == true)
                {
                    outError = QStringLiteral("Remove other references to %1 in %2 before deleting it.")
                                   .arg(edit.Function, edit.Stage.Source);
                    return false;
                }
                inoutSource.remove(definition.Begin, definition.End - definition.Begin);
                return true;
            }
        }
        return false;
    }
    return true;
}
} // namespace ludus::editor
