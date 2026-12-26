#pragma once

#include <ludus/foundation/base/pointer.hpp>

#include <QString>

namespace ludus::tooling::shader_language
{
struct FormatStyle;
}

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

/// Resolve the project style from the absolute authored path, even for an unsaved draft.
/// A configuration failure leaves the document untouched. The caller owns the cache.
[[nodiscard]] QString FormatLuslDocument(CodeDocumentController& inoutDocument,
                                         const QString& projectRoot,
                                         const QString& sourcePath,
                                         LuslFormatCache& inoutCache);
} // namespace ludus::editor
