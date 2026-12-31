#pragma once

#include <ludus/foundation/base/types.h>

#include <QString>

QT_BEGIN_NAMESPACE
class QFontMetrics;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Characters a breadcrumb keeps at each end of its last segment at its narrowest; a name no longer than twice this
/// plus one is never shortened there, so a World's name stays whole beside "… ›".
inline constexpr foundation::int32 BREADCRUMB_KEPT_CHARACTERS = 4;

/// A breadcrumb, segments joined by separator, shortened to width pixels. Whole leading segments give way to "…"
/// first, then the middle of the last segment, so the name at the end stays readable. pinnedPrefix, when the text
/// starts with it, is always kept.
[[nodiscard]] QString ElideBreadcrumb(const QFontMetrics& metrics,
                                      const QString& text,
                                      const QString& separator,
                                      const QString& pinnedPrefix,
                                      foundation::int32 width);
} // namespace ludus::editor
