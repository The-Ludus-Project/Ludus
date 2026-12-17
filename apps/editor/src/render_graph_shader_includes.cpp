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

bool GetRenderGraphShaderIncludes(const QMap<QString, QByteArray>& files, const QString& file, QStringList& outIncludes)
{
    static const QRegularExpression INCLUDES(QStringLiteral("^\\s*#\\s*include\\b([^\\n]*)"),
                                             QRegularExpression::MultilineOption);
    static const QRegularExpression EXTERN_SLANG(
        QStringLiteral("\\bextern[ \\t\\r\\n]+slang[ \\t\\r\\n]*\"([^\"\\n]+)\""));
    static const QRegularExpression QUOTED(QStringLiteral("^\\s*\"([^\"]+)\"\\s*$"));
    outIncludes.clear();
    const bool isLusl = IsLuslShaderSource(file);
    const QString text = QString::fromUtf8(files.value(file));
    bool isTracked = true;
    const auto track = [&files, &file, &outIncludes, &isTracked, isLusl](const QString& name) {
        const QString relative = ResolveRenderGraphSourcePath(file, name);
        if (relative.isEmpty() == false && files.contains(relative) == true)
        {
            outIncludes.append(relative);
        }
        else if (isLusl == true && files.contains(name) == true)
        {
            outIncludes.append(name);
        }
        else
        {
            // These headers are generated or supplied by the SDK and cannot depend on project files.
            const bool isProvidedHeader = isLusl == true && IsProvidedRenderGraphLuslHeader(name) == true;
            isTracked = isTracked && isProvidedHeader == true;
        }
    };
    QRegularExpressionMatchIterator matches = INCLUDES.globalMatch(text);
    while (matches.hasNext() == true)
    {
        const QRegularExpressionMatch match = QUOTED.match(matches.next().captured(1));
        track(match.hasMatch() == true ? match.captured(1) : QString());
    }
    if (isLusl == true)
    {
        matches = EXTERN_SLANG.globalMatch(text);
        while (matches.hasNext() == true)
        {
            track(matches.next().captured(1));
        }
    }
    return isTracked;
}
} // namespace ludus::editor
