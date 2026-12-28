#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include <QString>

namespace ludus::tooling::shader_language
{
struct FormatStyle;
enum class ShaderDialect : foundation::uint8;
} // namespace ludus::tooling::shader_language

namespace ludus::editor
{
class CodeDocumentController;

/// @brief Format the bound LUSL document in process with the LUSL formatter
/// (docs/modules/tooling/shader-language.md#formatting), as one undoable edit.
///
/// The formatter changes only whitespace, so the caret keeps its byte offset,
/// clamped to the new text. A source that does not lex, or whose layout is
/// already canonical, is left untouched. GUI thread only.
/// @return The status-bar message describing the outcome.
[[nodiscard]] QString FormatLuslDocument(CodeDocumentController& inoutDocument);

/// Keep the language library private to the code editor. One snapshot per workspace.
struct LuslFormatCache final
{
    LuslFormatCache() noexcept;
    ~LuslFormatCache();
    foundation::UniquePtr<tooling::shader_language::FormatStyle> StyleOrNull;
};

/// Outcome of resolving one shader source's project style.
struct ShaderStyleResolution final
{
    bool IsReady = false;       ///< True when the cache holds a usable style.
    bool IsNewRevision = false; ///< True when the style changed since the cache's previous resolution.
    QString Message;            ///< Failure and repair, or the first warning of a usable style.
};

/// Resolve the style of a LUSL or Slang source into the caller's cache. GUI thread only.
/// @param projectRoot Absolute project root. Unused for an untitled source.
/// @param sourcePath Absolute authored path, even for an unsaved draft. Empty selects the preset.
/// @param dialect Authored language.
/// @param inoutCache Receives the style. After a failure it holds no usable style.
[[nodiscard]] ShaderStyleResolution ResolveShaderFormatStyle(const QString& projectRoot,
                                                             const QString& sourcePath,
                                                             tooling::shader_language::ShaderDialect dialect,
                                                             LuslFormatCache& inoutCache);

/// Resolve the project style from the absolute authored path, even for an unsaved draft.
/// A configuration failure leaves the document untouched. The caller owns the cache.
[[nodiscard]] QString FormatLuslDocument(CodeDocumentController& inoutDocument,
                                         const QString& projectRoot,
                                         const QString& sourcePath,
                                         LuslFormatCache& inoutCache);
} // namespace ludus::editor
