#include "internal/breadcrumb_text.h"

#include <QFontMetrics>
#include <QStringList>

namespace ludus::editor
{
using foundation::int32;

QString ElideBreadcrumb(const QFontMetrics& metrics,
                        const QString& text,
                        const QString& separator,
                        const QString& pinnedPrefix,
                        int32 width)
{
    if (metrics.horizontalAdvance(text) <= width)
    {
        return text;
    }
    const QString prefix = text.startsWith(pinnedPrefix) == true ? pinnedPrefix : QString();
    const QStringList segments = text.mid(prefix.size()).split(separator);
    const QString ellipsis = QStringLiteral("…");
    for (qsizetype dropped = 1; dropped < segments.size(); ++dropped)
    {
        const QString candidate = prefix + ellipsis + separator + segments.mid(dropped).join(separator);
        if (metrics.horizontalAdvance(candidate) <= width)
        {
            return candidate;
        }
    }
    // Only the last segment is left: it keeps the "… ›" marker while it still shows enough of itself to read.
    const QString marker = segments.size() > 1 ? prefix + ellipsis + separator : prefix;
    const int32 markerWidth = metrics.horizontalAdvance(marker);
    const QString name = segments.last();
    const QString shortest = name.left(BREADCRUMB_KEPT_CHARACTERS) + ellipsis + name.right(BREADCRUMB_KEPT_CHARACTERS);
    if (metrics.horizontalAdvance(shortest) <= width - markerWidth)
    {
        return marker + metrics.elidedText(name, Qt::ElideMiddle, width - markerWidth);
    }
    const int32 prefixWidth = metrics.horizontalAdvance(prefix);
    return prefix + metrics.elidedText(name, Qt::ElideMiddle, width - prefixWidth);
}
} // namespace ludus::editor
