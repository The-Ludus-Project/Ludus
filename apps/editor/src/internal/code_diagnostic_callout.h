#pragma once

#include <ludus/foundation/base/types.h>

#include <QFont>
#include <QSize>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Bounded, prewrapped display of the diagnostics on one caret line. The stored diagnostics are unchanged.
struct CodeDiagnosticCalloutText final
{
    QString Text;
    QSize Size;
};

/// Select this line's messages when compiler locations can be read, and prewrap whole lines.
/// Every omitted message is indicated in the displayed text.
[[nodiscard]] CodeDiagnosticCalloutText MakeCodeDiagnosticCalloutText(const QStringList& messages,
                                                                      foundation::int32 line,
                                                                      foundation::int32 column,
                                                                      const QFont& font,
                                                                      foundation::int32 width);
} // namespace ludus::editor
