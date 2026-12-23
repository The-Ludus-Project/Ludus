// The LUSL language service: answers Language Server Protocol messages over the same
// Ludus::ShaderLanguage library the compilers use. `luslc lsp` serves it on standard input and
// output; the Editor calls it in process where it cannot start one
// (docs/modules/tooling/shader-language.md#language-server).
#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>
#include <ludus/tooling/shader_language/semantic.hpp>

#include <string_view>

namespace ludus::tools::luslc
{
/// Largest message body; a whole snapshot fits with its JSON escaping.
inline constexpr foundation::usize MAX_MESSAGE_BYTES =
    foundation::usize{2} * tooling::shader_compiler::MAX_SOURCE_BYTES;

/// Options of the language service. The views must outlive the service.
struct LanguageServiceOptions final
{
    /// Workspace root; empty takes the client's `rootUri` from `initialize`.
    std::string_view Root;
    /// Root-relative .lusl module to preprocess when editing a header in this workspace.
    std::string_view TranslationUnit;
    /// Include directories relative to the root, as for `luslc lower`.
    foundation::BorrowedView<const foundation::BorrowedView<const char>> IncludeDirectories;
    /// Selected configuration macros, in the same order as for `luslc lower`.
    foundation::BorrowedView<const tooling::shader_language::ConfigurationValue> Configuration;
    /// Style setting of the diagnostics.
    tooling::shader_language::StyleSetting Style = tooling::shader_language::StyleSetting::Strict;
    /// How calls with writable parameters bind their arguments.
    tooling::shader_language::ArgumentRule Arguments = tooling::shader_language::ArgumentRule::Directional;
};

/// Receives the messages the service writes.
class MessageSink
{
public:
    MessageSink() noexcept = default;
    MessageSink(const MessageSink&) = delete;
    MessageSink& operator=(const MessageSink&) = delete;
    MessageSink(MessageSink&&) = delete;
    MessageSink& operator=(MessageSink&&) = delete;
    virtual ~MessageSink() = default;
    /// Send one JSON-RPC message. `body` is valid only during the call, which must not call the
    /// service again.
    virtual void Write(std::string_view body) noexcept = 0;
};

/// @brief One Language Server Protocol session.
///
/// Every message is answered before HandleMessage returns. Reads headers below the root; writes no
/// files. Use an instance from one thread at a time.
class LanguageService
{
public:
    LanguageService() noexcept = default;
    LanguageService(const LanguageService&) = delete;
    LanguageService& operator=(const LanguageService&) = delete;
    LanguageService(LanguageService&&) = delete;
    LanguageService& operator=(LanguageService&&) = delete;
    virtual ~LanguageService() = default;
    /// Handle one JSON-RPC message body, at most MAX_MESSAGE_BYTES long.
    virtual void HandleMessage(std::string_view body) noexcept = 0;
    /// True after `shutdown`.
    [[nodiscard]] virtual bool HasShutDown() const noexcept = 0;
    /// True after `exit`.
    [[nodiscard]] virtual bool HasExited() const noexcept = 0;
};

/// Create a session that writes to `inoutSink`, which must outlive it. Null, after a message on
/// standard error, when memory runs out or the root directory cannot be opened.
[[nodiscard]] foundation::core::UniquePtr<LanguageService> CreateLanguageService(const LanguageServiceOptions& options,
                                                                                 MessageSink& inoutSink) noexcept;
} // namespace ludus::tools::luslc
