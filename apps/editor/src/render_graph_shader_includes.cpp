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
           name == QStringLiteral("scene_payload.luslh") || name == QStringLiteral("math.luslh") ||
           name == QStringLiteral("scene_triangle_queries.luslh");
}

QString ResolveRenderGraphSourcePath(const QString& owner, const QString& path)
{
    return QDir::cleanPath(QDir(QFileInfo(owner).path()).filePath(path));
}

QList<RenderGraphShaderInclude> ListRenderGraphShaderIncludes(const QMap<QString, QByteArray>& files,
                                                              const QString& file)
{
    static const QRegularExpression INCLUDES(QStringLiteral("^\\s*#\\s*include\\b([^\\n]*)"),
                                             QRegularExpression::MultilineOption);
    static const QRegularExpression EXTERN_SLANG(
        QStringLiteral("\\bextern[ \\t\\r\\n]+slang[ \\t\\r\\n]*\"([^\"\\n]+)\""));
    static const QRegularExpression QUOTED(QStringLiteral("^\\s*\"([^\"]+)\"\\s*(?://.*)?$"));
    const bool isLusl = IsLuslShaderSource(file);
    const QString text = QString::fromUtf8(files.value(file));
    QList<RenderGraphShaderInclude> includes;
    const auto classify = [&files, &file, &includes, isLusl](const QString& name) {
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
    };
    QRegularExpressionMatchIterator matches = INCLUDES.globalMatch(text);
    while (matches.hasNext() == true)
    {
        const QRegularExpressionMatch match = QUOTED.match(matches.next().captured(1));
        classify(match.hasMatch() == true ? match.captured(1) : QString());
    }
    if (isLusl == true)
    {
        matches = EXTERN_SLANG.globalMatch(text);
        while (matches.hasNext() == true)
        {
            classify(matches.next().captured(1));
        }
    }
    return includes;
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
} // namespace ludus::editor
