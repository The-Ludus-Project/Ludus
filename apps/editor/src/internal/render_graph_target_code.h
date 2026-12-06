#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QList>
#include <QString>

namespace ludus::editor
{
/// A file named by the generated text's line directives. File is the package-relative path of
/// an editable package source, or empty for the generated wrapper or an SDK include; Label is
/// what the view shows.
struct RenderGraphTargetFile final
{
    QString File;
    QString Label;
};

/// The source of one generated line: an index into RenderGraphTargetCode::Files and a 1-based
/// source line, or File < 0 when the line maps nowhere (a directive, or before the first one).
struct RenderGraphTargetLine final
{
    foundation::int32 File = -1;
    foundation::int32 Line = 0;
};

/// Generated target code of one shader program context and its line map (code editor M7,
/// CE14), as `ludus render-graph shader-target` reports it. Revision is the draft revision the
/// text was compiled from; the code view compares it with the live draft before mapping.
struct RenderGraphTargetCode final
{
    QString Source;
    QString Context;
    QString Stage;
    QString Target;
    QString Entry;
    foundation::uint64 Revision = 0;
    QString Text;
    QList<RenderGraphTargetFile> Files;
    /// One entry per generated line, in order.
    QList<RenderGraphTargetLine> Lines;
};

/// Read `payload` into outCode, leaving Source and Revision for the caller. False, with the
/// reason in outError and outCode unchanged, when a field is missing or the line map does not
/// have one valid entry per generated line.
[[nodiscard]] bool
ParseRenderGraphTargetCode(const QJsonObject& payload, RenderGraphTargetCode& outCode, QString& outError);

/// The 0-based generated lines that map to 1-based `line` of package source `file`, in order.
[[nodiscard]] QList<foundation::int32>
FindRenderGraphTargetLines(const RenderGraphTargetCode& code, const QString& file, foundation::int32 line);

/// The editable package source and 1-based line that 0-based generated line `index` maps to.
/// False, leaving the outputs unchanged, for an unmapped line or one in the generated wrapper
/// or an SDK include.
[[nodiscard]] bool GetRenderGraphTargetSource(const RenderGraphTargetCode& code,
                                              foundation::int32 index,
                                              QString& outFile,
                                              foundation::int32& outLine);
} // namespace ludus::editor
