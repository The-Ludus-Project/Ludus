#include "internal/render_graph_shader_structs.h"

#include "internal/render_graph_document.h"

#include <ludus/foundation/base/types.h>

#include <QRegularExpression>
#include <QString>

namespace ludus::editor
{
QStringList FindDeclaredShaderStructs(const QByteArray& source)
{
    static const QRegularExpression COMMENTS_AND_STRINGS(
        QStringLiteral(R"expression(/\*[\s\S]*?(?:\*/|\z)|//[^\r\n]*|"(?:\\.|[^"\\])*")expression"));
    static const QRegularExpression STRUCTURE_OR_BRACE(
        QStringLiteral("\\bstruct\\s+([A-Za-z][A-Za-z0-9_]{0,%1})\\s*\\{|[{}]")
            .arg(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - 1));
    QString text = QString::fromUtf8(source);
    text.replace(COMMENTS_AND_STRINGS, QStringLiteral(" "));
    QStringList names;
    foundation::int32 depth = 0;
    QRegularExpressionMatchIterator tokens = STRUCTURE_OR_BRACE.globalMatch(text);
    while (tokens.hasNext() == true)
    {
        const QRegularExpressionMatch token = tokens.next();
        if (token.capturedView(0).endsWith(QLatin1Char('{')) == true)
        {
            const QString name = token.captured(1);
            if (depth == 0 && name.isEmpty() == false)
            {
                names.append(name);
            }
            ++depth;
        }
        else if (depth > 0)
        {
            --depth;
        }
    }
    names.removeDuplicates();
    return names;
}
} // namespace ludus::editor
