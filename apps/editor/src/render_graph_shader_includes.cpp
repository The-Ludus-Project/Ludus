#include "internal/render_graph_shader_includes.h"

#include "internal/render_graph_shader_language.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

namespace ludus::editor
{
bool IsProvidedRenderGraphLuslHeader(const QString& name)
{
    return name == QStringLiteral("graph_schemas.luslh") || name == QStringLiteral("graph_resources.luslh") ||
           name == QStringLiteral("graph_settings.luslh") || name == QStringLiteral("graph_payload.luslh") ||
           name == QStringLiteral("ray_shader.luslh") || name == QStringLiteral("scene_shader.luslh") ||
           name == QStringLiteral("scene_payload.luslh") || name == QStringLiteral("foundation_math.luslh") ||
           name == QStringLiteral("scene_triangle_queries.luslh") ||
           name == QStringLiteral("triangle_loop_queries.luslh") ||
           name == QStringLiteral("compute_bvh_queries.luslh") || name == QStringLiteral("spatial_antialiasing.luslh");
}

QString ResolveRenderGraphSourcePath(const QString& owner, const QString& path)
{
    return QDir::cleanPath(QDir(QFileInfo(owner).path()).filePath(path));
}

namespace
{
/// The quoted name of one include directive or LUSL `extern slang` import, as a span of the decoded text.
struct IncludeNameSpan final
{
    QString Name;         ///< Empty for a computed directive.
    qsizetype Start = -1; ///< Offset of the name inside the quotes; -1 for a computed directive.
    qsizetype Length = 0;
};

/// Every directive of `text` in ListRenderGraphShaderIncludes order: includes, then LUSL imports.
QList<IncludeNameSpan> FindIncludeNameSpans(const QString& text, bool isLusl)
{
    static const QRegularExpression INCLUDES(QStringLiteral("^\\s*#\\s*include\\b([^\\n]*)"),
                                             QRegularExpression::MultilineOption);
    static const QRegularExpression EXTERN_SLANG(
        QStringLiteral("\\bextern[ \\t\\r\\n]+slang[ \\t\\r\\n]*\"([^\"\\n]+)\""));
    static const QRegularExpression QUOTED(QStringLiteral("^\\s*\"([^\"]+)\"\\s*(?://.*)?$"));
    QList<IncludeNameSpan> spans;
    QRegularExpressionMatchIterator matches = INCLUDES.globalMatch(text);
    while (matches.hasNext() == true)
    {
        const QRegularExpressionMatch directive = matches.next();
        const QRegularExpressionMatch match = QUOTED.match(directive.captured(1));
        IncludeNameSpan span;
        if (match.hasMatch() == true)
        {
            span.Name = match.captured(1);
            span.Start = directive.capturedStart(1) + match.capturedStart(1);
            span.Length = match.capturedLength(1);
        }
        spans.append(span);
    }
    if (isLusl == true)
    {
        matches = EXTERN_SLANG.globalMatch(text);
        while (matches.hasNext() == true)
        {
            const QRegularExpressionMatch match = matches.next();
            spans.append(IncludeNameSpan
            {
                .Name = match.captured(1),
                .Start = match.capturedStart(1),
                .Length = match.capturedLength(1),
            });
        }
    }
    return spans;
}
} // namespace

QList<RenderGraphShaderInclude> ListRenderGraphShaderIncludes(const QMap<QString, QByteArray>& files,
                                                              const QString& file)
{
    const bool isLusl = IsLuslShaderSource(file);
    QList<RenderGraphShaderInclude> includes;
    for (const IncludeNameSpan& span : FindIncludeNameSpans(QString::fromUtf8(files.value(file)), isLusl))
    {
        const QString& name = span.Name;
        RenderGraphShaderInclude include;
        include.Name = name;
        const QString relative = name.isEmpty() == true ? QString() : ResolveRenderGraphSourcePath(file, name);
        if (relative.isEmpty() == false && files.contains(relative) == true)
        {
            include.File = relative;
            include.Kind = RenderGraphShaderIncludeKind::Package;
        }
        else if (isLusl == true && name.isEmpty() == false && files.contains(name) == true)
        {
            include.File = name;
            include.Kind = RenderGraphShaderIncludeKind::Package;
        }
        else if (isLusl == true && IsProvidedRenderGraphLuslHeader(name) == true)
        {
            // These headers are generated or supplied by the SDK and cannot depend on project files.
            include.Kind = RenderGraphShaderIncludeKind::Provided;
        }
        includes.append(include);
    }
    return includes;
}

QByteArray ReplaceRenderGraphShaderIncludeNames(const QByteArray& source, const QString& file, const QStringList& names)
{
    // Decode as ListRenderGraphShaderIncludes does, so both see the same directives.
    QString text = QString::fromUtf8(source);
    QList<IncludeNameSpan> edits;
    const QList<IncludeNameSpan> spans = FindIncludeNameSpans(text, IsLuslShaderSource(file));
    for (qsizetype index = 0; index < spans.size() && index < names.size(); ++index)
    {
        const IncludeNameSpan& span = spans.at(index);
        if (span.Start >= 0 && names.at(index).isEmpty() == false && names.at(index) != span.Name)
        {
            edits.append(IncludeNameSpan{ .Name = names.at(index), .Start = span.Start, .Length = span.Length });
        }
    }
    if (edits.isEmpty() == true)
    {
        return source;
    }
    // Imports follow includes in directive order but may precede them in the text: apply the last span first
    // so earlier offsets stay valid.
    while (edits.isEmpty() == false)
    {
        qsizetype last = 0;
        for (qsizetype index = 1; index < edits.size(); ++index)
        {
            if (edits.at(index).Start > edits.at(last).Start)
            {
                last = index;
            }
        }
        const IncludeNameSpan edit = edits.takeAt(last);
        text.replace(edit.Start, edit.Length, edit.Name);
    }
    QByteArray bytes = text.toUtf8();
    if (source.startsWith("\xef\xbb\xbf") == true && bytes.startsWith("\xef\xbb\xbf") == false)
    {
        bytes.prepend("\xef\xbb\xbf");
    }
    return bytes;
}

bool GetRenderGraphShaderIncludes(const QMap<QString, QByteArray>& files, const QString& file, QStringList& outIncludes)
{
    outIncludes.clear();
    bool isTracked = true;
    for (const RenderGraphShaderInclude& include : ListRenderGraphShaderIncludes(files, file))
    {
        if (include.Kind == RenderGraphShaderIncludeKind::Package)
        {
            outIncludes.append(include.File);
        }
        isTracked = isTracked == true && include.Kind != RenderGraphShaderIncludeKind::Unavailable;
    }
    return isTracked;
}

void FindRenderGraphShaderClosure(const QMap<QString, QByteArray>& files,
                                  const QString& file,
                                  QSet<QString>& outFiles,
                                  QSet<QString>& outProvided)
{
    outFiles.clear();
    outProvided.clear();
    QStringList pending{file};
    while (pending.isEmpty() == false)
    {
        const QString path = pending.takeLast();
        if (outFiles.contains(path) == true || files.contains(path) == false)
        {
            continue;
        }
        outFiles.insert(path);
        for (const RenderGraphShaderInclude& include : ListRenderGraphShaderIncludes(files, path))
        {
            if (include.Kind == RenderGraphShaderIncludeKind::Package)
            {
                pending.append(include.File);
            }
            else if (include.Kind == RenderGraphShaderIncludeKind::Provided)
            {
                outProvided.insert(include.Name);
            }
        }
    }
}
} // namespace ludus::editor
