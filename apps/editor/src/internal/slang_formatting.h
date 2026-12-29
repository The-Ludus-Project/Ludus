#pragma once

#include <QString>

namespace ludus::tooling::shader_language
{
struct FormatStyle;
}

namespace ludus::editor
{
struct CodeFormatterTool;
struct LuslFormatCache;

/// Inputs of one Slang formatting request. All paths are absolute.
struct SlangFormatRequest final
{
    QString ProjectRoot; ///< Owning project; style files above it are ignored.
    QString SourcePath;  ///< Authored path, which need not exist yet.
    QString ClangFormat; ///< Pinned clang-format executable, from FindShaderFormatter().
    QString ToolingRoot; ///< Checkout or package that holds scripts/python/ludus_tools.
    QString PythonPath;  ///< Managed interpreter. Empty finds python3 on PATH.
    /// Format the statements at the cursors instead of the document. Comments keep their text.
    bool IsSelection = false;
};

/// @brief Prepare the shared Slang adapter (`ludus_tools/slang_format.py`) for CodeFormatter::Request.
///
/// Repository checks and the installed SDK run the same adapter, so all three protect the same Slang
/// constructs. The project style is resolved here, in process, and sent ahead of the draft.
/// Reads style files; starts no process. GUI thread only.
/// @param request Paths of this request.
/// @param inoutCache Style snapshot shared with LUSL formatting.
/// @param outTool The profile to request. Written only on success.
/// @param outMessage On failure, the cause and its repair for the status area. The source is untouched.
/// @return True when `outTool` is ready.
[[nodiscard]] bool PrepareSlangFormatter(const SlangFormatRequest& request,
                                         LuslFormatCache& inoutCache,
                                         CodeFormatterTool& outTool,
                                         QString& outMessage);
/// Prepare the same adapter from an already resolved snapshot, including a staged inspector style.
[[nodiscard]] bool PrepareResolvedSlangFormatter(const SlangFormatRequest& request,
                                                 const tooling::shader_language::FormatStyle& style,
                                                 CodeFormatterTool& outTool,
                                                 QString& outMessage);
} // namespace ludus::editor
