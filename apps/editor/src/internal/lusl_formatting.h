#pragma once

#include "internal/code_language_registry.h"

#include <ludus/foundation/base/pointer.hpp>

#include <QString>

namespace ludus::tooling::shader_language
{
struct FormatStyle;
}

namespace ludus::editor
{
class CodeDocumentController;
class CodeEditor;

/// @brief Format the bound LUSL document in process with the LUSL formatter
/// (docs/modules/tooling/shader-language.md#formatting), as one undoable edit.
///
/// The formatter changes only whitespace, so every cursor stays with its token
/// (CodeDocumentController::ApplyWhitespaceEdits). A source that does not lex, or
/// whose layout is already canonical, is left untouched. GUI thread only.
/// @return The status-bar message describing the outcome.
[[nodiscard]] QString FormatLuslDocument(CodeDocumentController& inoutDocument);

/// Why Format Selection or Statement cannot run on an editable shader of `language`, or empty for LUSL.
[[nodiscard]] QString DescribeRangeFormatting(CodeLanguage language);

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

/// @brief Format the selected units, or the complete statement at each caret, as one undoable edit.
///
/// Uses the document's style resolution, so the result equals `luslc format --range` and the language
/// server's range formatting. A selection that cuts through a unit changes nothing and opens the
/// repair menu at the caret (ShowCodeFormatRepair). `inoutEditor` is the view of `inoutDocument`.
/// @return The status-bar message describing the outcome.
[[nodiscard]] QString FormatLuslSelection(CodeEditor& inoutEditor,
                                          CodeDocumentController& inoutDocument,
                                          const QString& projectRoot,
                                          const QString& sourcePath,
                                          LuslFormatCache& inoutCache);
} // namespace ludus::editor
