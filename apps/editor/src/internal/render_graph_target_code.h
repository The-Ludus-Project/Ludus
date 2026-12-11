#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QList>
#include <QString>

namespace ludus::editor
{
/// How many targets the Target Code view compiles and maps (code editor M7, CE14): Metal from
/// its `#line` directives, WGSL from a copy with directives, and SPIR-V as assembly with its
/// `OpLine` instructions. GetRenderGraphTargetName lists them in the order the window offers.
inline constexpr foundation::usize RENDER_GRAPH_TARGET_COUNT = 3;

/// The `ludus render-graph shader-target --target` name of target `index`, in offer order
/// ("metal", "wgsl", "spirv"); empty when `index` is not below RENDER_GRAPH_TARGET_COUNT.
[[nodiscard]] QString GetRenderGraphTargetName(foundation::usize index);

/// What the Target Code view calls target `name` ("Metal", "WGSL", "SPIR-V assembly"); `name`
/// itself for a name it does not offer.
[[nodiscard]] QString GetRenderGraphTargetLabel(const QString& name);

/// A file named by the generated text's line directives. File is the package-relative path of
/// an editable package source, or empty for generated code and SDK files. Label is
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
/// CE14), as `ludus render-graph shader-target` reports it. Text is the artifact the build
/// produces, or for SPIR-V its assembly with line information. Revision is the draft revision the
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
    /// Optional explanation of how this artifact was built and which statements it can map.
    QString LineMappingNote;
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
/// False, leaving the outputs unchanged, for an unmapped line or one from generated code
/// or an SDK file.
[[nodiscard]] bool GetRenderGraphTargetSource(const RenderGraphTargetCode& code,
                                              foundation::int32 index,
                                              QString& outFile,
                                              foundation::int32& outLine);
} // namespace ludus::editor
