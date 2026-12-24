#pragma once

#include "internal/in_process_language_server.h"

namespace ludus::editor
{
/// The language service of `luslc lsp` in the Editor process (docs/modules/tooling/shader-language.md#language-server).
/// Accepts that command's `--root`, `--translation-unit`, `--include-directory`, `--define` and
/// `--argument-bindings` arguments, with `lsp` first; the root is a directory this process can read. Null, with a
/// repair in outError, for other arguments, an unreadable root or when memory runs out.
[[nodiscard]] InProcessLanguageServer*
CreateLuslLanguageServer(const QStringList& arguments, QObject* parentOrNull, QString& outError);
} // namespace ludus::editor
