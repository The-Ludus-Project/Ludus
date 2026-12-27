#include "internal/render_graph_target_code.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <QJsonArray>
#include <QJsonValue>
#include <QLatin1StringView>

namespace ludus::editor
{
using foundation::int32;
using foundation::Move;
using foundation::usize;

namespace
{
struct TargetChoice final
{
    QLatin1StringView Name;
    QLatin1StringView Label;
};

constexpr foundation::StaticArray<TargetChoice, RENDER_GRAPH_TARGET_COUNT> TARGETS{{
    {QLatin1StringView("metal"), QLatin1StringView("Metal")},
    {QLatin1StringView("wgsl"), QLatin1StringView("WGSL")},
    {QLatin1StringView("spirv"), QLatin1StringView("SPIR-V assembly")},
    {QLatin1StringView("glsl"), QLatin1StringView("GLSL ES")},
    {QLatin1StringView("dxil"), QLatin1StringView("DXIL assembly")},
}};
} // namespace

QString GetRenderGraphTargetName(usize index)
{
    return index < RENDER_GRAPH_TARGET_COUNT ? QString(TARGETS[index].Name) : QString();
}

QString GetRenderGraphTargetLabel(const QString& name)
{
    for (const TargetChoice& choice : TARGETS)
    {
        if (name == choice.Name)
        {
            return QString(choice.Label);
        }
    }
    return name;
}

bool ParseRenderGraphTargetCode(const QJsonObject& payload, RenderGraphTargetCode& outCode, QString& outError)
{
    RenderGraphTargetCode code;
    code.Context = payload.value(QStringLiteral("context")).toString();
    code.Stage = payload.value(QStringLiteral("stage")).toString();
    code.Target = payload.value(QStringLiteral("target")).toString();
    code.Entry = payload.value(QStringLiteral("entry")).toString();
    code.Text = payload.value(QStringLiteral("text")).toString();
    code.LineMappingNote = payload.value(QStringLiteral("line_mapping_note")).toString();
    if (code.Context.isEmpty() == true || code.Target.isEmpty() == true ||
        payload.value(QStringLiteral("text")).isString() == false)
    {
        outError = QStringLiteral("The target code result names no context, target or text.");
        return false;
    }
    for (const QJsonValueConstRef value : payload.value(QStringLiteral("files")).toArray())
    {
        const QJsonObject file = value.toObject();
        code.Files.append(
            {file.value(QStringLiteral("file")).toString(), file.value(QStringLiteral("label")).toString()});
    }
    const QJsonArray lines = payload.value(QStringLiteral("lines")).toArray();
    if (lines.size() != code.Text.count(QLatin1Char('\n')) + 1)
    {
        outError = QStringLiteral("The target code line map does not cover every generated line.");
        return false;
    }
    code.Lines.reserve(lines.size());
    for (const QJsonValueConstRef value : lines)
    {
        RenderGraphTargetLine line;
        if (value.isArray() == true)
        {
            const QJsonArray entry = value.toArray();
            line.File = entry.at(0).toInt(-1);
            line.Line = entry.at(1).toInt(0);
            if (entry.size() != 2 || line.File < 0 || line.File >= code.Files.size() || line.Line < 1)
            {
                outError = QStringLiteral("The target code line map names a file or line it does not list.");
                return false;
            }
        }
        else if (value.isNull() == false)
        {
            outError = QStringLiteral("The target code line map has an entry that is neither a line nor empty.");
            return false;
        }
        code.Lines.append(line);
    }
    outCode = Move(code);
    return true;
}

QList<int32> FindRenderGraphTargetLines(const RenderGraphTargetCode& code, const QString& file, int32 line)
{
    QList<int32> found;
    if (file.isEmpty() == true)
    {
        return found;
    }
    for (int32 index = 0; index < code.Lines.size(); ++index)
    {
        const RenderGraphTargetLine& entry = code.Lines.at(index);
        if (entry.File >= 0 && entry.Line == line && code.Files.at(entry.File).File == file)
        {
            found.append(index);
        }
    }
    return found;
}

bool GetRenderGraphTargetSource(const RenderGraphTargetCode& code, int32 index, QString& outFile, int32& outLine)
{
    if (index < 0 || index >= code.Lines.size())
    {
        return false;
    }
    const RenderGraphTargetLine& entry = code.Lines.at(index);
    if (entry.File < 0 || code.Files.at(entry.File).File.isEmpty() == true)
    {
        return false;
    }
    outFile = code.Files.at(entry.File).File;
    outLine = entry.Line;
    return true;
}
} // namespace ludus::editor
