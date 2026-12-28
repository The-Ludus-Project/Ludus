// The LUSL language service (docs/modules/tooling/shader-language.md#language-server).
//
// Thanks to Microsoft, Language Server Protocol 3.17 (Base Protocol, text synchronization,
// publishDiagnostics, definition, hover, documentSymbol, formatting, completion, signatureHelp,
// codeAction and semanticTokens),
// https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/, whose message shapes
// this follows. Positions are UTF-16, the protocol's default encoding. Code actions follow its "Code Action Request"
// and "TextDocumentEdit": a quick fix carries the diagnostic it repairs and a WorkspaceEdit versioned for the checked
// text; a repair that needs the user's judgment sets `needsConfirmation` through its "ChangeAnnotation". Signature help
// follows its "Signature Help Request": parameter labels are UTF-16 offsets into the signature label when the client
// accepts them, and each signature names its own active parameter.

#include "language_service.hpp"

#include "binding_completion.hpp"
#include "signature_text.hpp"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/stable_sort.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/status.hpp>
#include <ludus/tooling/shader_language/argument_migration.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>
#include <ludus/tooling/shader_language/parameter_bindings.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>
#include <ludus/tooling/shader_language/semantic.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

#include <new>

namespace ludus::tools::luslc
{
namespace
{
namespace parsing = ludus::foundation::parsing;

/// Open documents the server tracks; each joins the snapshot of the others.
constexpr usize MAX_DOCUMENTS = compiler::MAX_SOURCE_FILES;
/// JSON-RPC error codes.
constexpr std::string_view METHOD_NOT_FOUND_CODE = "-32601";
constexpr std::string_view INVALID_REQUEST_CODE = "-32600";
constexpr std::string_view REQUEST_FAILED_CODE = "-32803";
/// Most ranges one formatting request takes.
constexpr usize MAX_FORMAT_RANGES = 4096;
/// LSP DiagnosticSeverity.
constexpr uint64 SEVERITY_ERROR = 1;
constexpr uint64 SEVERITY_WARNING = 2;
/// LSP TextDocumentSyncKind.Incremental.
constexpr uint64 SYNC_INCREMENTAL = 2;
/// LSP SymbolKind.
constexpr uint64 SYMBOL_METHOD = 6;
constexpr uint64 SYMBOL_FIELD = 8;
constexpr uint64 SYMBOL_ENUM = 10;
constexpr uint64 SYMBOL_INTERFACE = 11;
constexpr uint64 SYMBOL_FUNCTION = 12;
constexpr uint64 SYMBOL_VARIABLE = 13;
constexpr uint64 SYMBOL_CONSTANT = 14;
constexpr uint64 SYMBOL_ENUM_MEMBER = 22;
constexpr uint64 SYMBOL_STRUCT = 23;
/// LSP CompletionItemKind.
constexpr uint64 COMPLETION_FUNCTION = 3;
constexpr uint64 COMPLETION_FIELD = 5;
constexpr uint64 COMPLETION_VARIABLE = 6;
constexpr uint64 COMPLETION_INTERFACE = 8;
constexpr uint64 COMPLETION_ENUM = 13;
constexpr uint64 COMPLETION_KEYWORD = 14;
constexpr uint64 COMPLETION_CONSTANT = 21;
constexpr uint64 COMPLETION_STRUCT = 22;
/// Code units of a code point outside the Basic Multilingual Plane in UTF-16.
constexpr uint32 SURROGATE_PAIR_UNITS = 2;
/// UTF-8 lead byte masks.
constexpr uint8 CONTINUATION_MASK = 0xC0U;
constexpr uint8 CONTINUATION_BYTE = 0x80U;
constexpr uint8 FOUR_BYTE_LEAD = 0xF0U;
/// Hexadecimal digits of a percent escape.
constexpr uint32 HEXADECIMAL_BASE = 16;
constexpr uint32 DECIMAL_DIGIT_LIMIT = 10;
constexpr std::string_view FILE_SCHEME = "file://";
/// Characters a file URI keeps unescaped.
constexpr std::string_view URI_SAFE = "/-._~";
/// Scalar spellings offered by completion, with their vector and matrix forms.
constexpr std::string_view SCALAR_NAMES[] =
    {"bool", "int16", "uint16", "int32", "uint32", "int64", "uint64", "float16", "float32", "float64"};
constexpr std::string_view RESOURCE_NAMES[] = {"Texture2D",
                                               "Texture3D",
                                               "TextureCube",
                                               "Texture2DArray",
                                               "DepthTexture2D",
                                               "RWTexture2D",
                                               "SamplerState",
                                               "SamplerComparisonState",
                                               "ConstantBuffer",
                                               "StructuredBuffer",
                                               "RWStructuredBuffer"};
constexpr uint32 MIN_COMPONENTS = 2;
constexpr uint32 MAX_COMPONENTS = 4;
/// The LSP CodeActionKind of a repair, and of a rewrite of code that is already valid.
constexpr std::string_view QUICK_FIX_KIND = "quickfix";
constexpr std::string_view REWRITE_KIND = "refactor.rewrite";
/// LSP CodeActionTriggerKind.Automatic: the client asks on its own, as when the caret moves.
constexpr uint64 TRIGGER_AUTOMATIC = 2;
/// Titles of the argument migration, and the identifier of its change annotation.
constexpr std::string_view MIGRATE_CALL_TITLE = "Write this call's arguments with direction operators";
constexpr std::string_view MIGRATE_FILE_TITLE = "Write every call in this file with direction operators";
constexpr std::string_view RENAME_PARAMETERS_TITLE = "Drop the out and inout prefixes of this file's parameters";
constexpr std::string_view MIGRATION_ANNOTATION = "argument-migration";
/// SemanticTokensLegend: every token is a `parameter`, and its modifiers say how it is used.
constexpr std::string_view SEMANTIC_TOKENS_LEGEND =
    "{\"tokenTypes\":[\"parameter\"],\"tokenModifiers\":[\"declaration\",\"in\",\"out\",\"inout\",\"label\"]}";
constexpr uint64 MODIFIER_DECLARATION = 1U << 0U;
constexpr uint64 MODIFIER_IN = 1U << 1U;
constexpr uint64 MODIFIER_OUT = 1U << 2U;
constexpr uint64 MODIFIER_INOUT = 1U << 3U; // ludus-style: magic-number bit position in the legend above
constexpr uint64 MODIFIER_LABEL = 1U << 4U; // ludus-style: magic-number bit position in the legend above
/// Title of the `surface-visibility-origin` repair, and the identifier of its change annotation.
constexpr std::string_view RECEIVER_FIX_TITLE = "Use surface hit as visibility receiver";
constexpr std::string_view RECEIVER_FIX_ANNOTATION = "surface-visibility-origin";
/// Longest before or after spelling a code action title quotes; longer repairs name the diagnostic.
constexpr usize MAX_TITLE_SPAN_BYTES = 64;
/// Overloads one signature help answer lists.
constexpr usize MAX_SIGNATURES = 16;
/// Earlier overloads a signature's documentation is looked up through.
constexpr usize MAX_DOCUMENTATION_STEPS = MAX_SIGNATURES;

[[nodiscard]] bool IsIdentifierByte(char value) noexcept
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
           value == '_';
}

[[nodiscard]] uint32 GetHexadecimalValue(char value) noexcept
{
    if (value >= '0' && value <= '9')
    {
        return static_cast<uint32>(value - '0');
    }
    if (value >= 'a' && value <= 'f')
    {
        return static_cast<uint32>(value - 'a') + DECIMAL_DIGIT_LIMIT;
    }
    if (value >= 'A' && value <= 'F')
    {
        return static_cast<uint32>(value - 'A') + DECIMAL_DIGIT_LIMIT;
    }
    return HEXADECIMAL_BASE;
}

[[nodiscard]] bool AppendText(std::string_view text, Array<char>& inoutText) noexcept
{
    return inoutText.TryAddRange(foundation::BorrowedView<const char>(text.data(), text.size())) == true;
}

[[nodiscard]] std::string_view GetView(const Array<char>& text) noexcept
{
    return std::string_view(text.GetData(), text.GetSize());
}

/// Bytes of a Windows drive prefix such as `C:`.
constexpr usize DRIVE_PREFIX_BYTES = 2;

/// Whether `path` starts with a Windows drive prefix (`C:`) followed by a separator or its end.
[[nodiscard]] bool IsDrivePrefix(std::string_view path) noexcept
{
    if (path.size() < DRIVE_PREFIX_BYTES || path[1] != ':')
    {
        return false;
    }
    const char letter = path[0];
    const bool isLetter = (letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z');
    return isLetter == true &&
           (path.size() == DRIVE_PREFIX_BYTES || path[DRIVE_PREFIX_BYTES] == '/' || path[DRIVE_PREFIX_BYTES] == '\\');
}

/// The local path of a `file://` URI, percent-decoded; false for other schemes.
[[nodiscard]] bool DecodeFileUri(std::string_view uri, Array<char>& outPath) noexcept
{
    outPath.Clear();
    if (uri.starts_with(FILE_SCHEME) == false)
    {
        return false;
    }
    uri.remove_prefix(FILE_SCHEME.size());
    // `file://host/path`: only the empty host (`file:///path`) names a local file.
    if (uri.empty() == true || uri.front() != '/')
    {
        return false;
    }
#if defined(LUDUS_PLATFORM_WINDOWS)
    // `file:///C:/path` names the drive path `C:/path`.
    if (IsDrivePrefix(uri.substr(1)) == true)
    {
        uri.remove_prefix(1);
    }
#endif
    for (usize i = 0; i < uri.size(); ++i)
    {
        char value = uri[i];
        if (value == '%' && i + 2 < uri.size())
        {
            const uint32 high = GetHexadecimalValue(uri[i + 1]);
            const uint32 low = GetHexadecimalValue(uri[i + 2]);
            if (high < HEXADECIMAL_BASE && low < HEXADECIMAL_BASE)
            {
                value = static_cast<char>(high * HEXADECIMAL_BASE + low);
                i += 2;
            }
        }
        if (outPath.TryAdd(value) == false)
        {
            return false;
        }
    }
    return true;
}

/// A `file://` URI of the local path `path`.
[[nodiscard]] bool EncodeFileUri(std::string_view path, Array<char>& outUri) noexcept
{
    constexpr std::string_view DIGITS = "0123456789ABCDEF";
    outUri.Clear();
    bool isOk = AppendText(FILE_SCHEME, outUri);
    // A drive path `C:/path` is `file:///C:/path`; the drive colon stays literal.
    if (IsDrivePrefix(path) == true)
    {
        isOk = isOk == true && outUri.TryAdd('/') == true &&
               AppendText(path.substr(0, DRIVE_PREFIX_BYTES), outUri) == true;
        path.remove_prefix(DRIVE_PREFIX_BYTES);
    }
    for (const char value : path)
    {
        if (IsIdentifierByte(value) == true || URI_SAFE.find(value) != std::string_view::npos)
        {
            isOk = isOk == true && outUri.TryAdd(value) == true;
            continue;
        }
        const uint8 byte = static_cast<uint8>(value);
        isOk = isOk == true && outUri.TryAdd('%') == true && outUri.TryAdd(DIGITS[byte / HEXADECIMAL_BASE]) == true &&
               outUri.TryAdd(DIGITS[byte % HEXADECIMAL_BASE]) == true;
    }
    return isOk;
}

/// A protocol position: zero-based line and UTF-16 column.
struct Position final
{
    uint64 Line = 0;
    uint64 Character = 0;
};

/// The position just past `bytes`, which start at `position`.
[[nodiscard]] Position AdvancePosition(std::string_view bytes, Position position) noexcept
{
    for (const char character : bytes)
    {
        const uint8 byte = static_cast<uint8>(character);
        if (byte == '\n')
        {
            ++position.Line;
            position.Character = 0;
        }
        else if ((byte & CONTINUATION_MASK) != CONTINUATION_BYTE)
        {
            position.Character += byte >= FOUR_BYTE_LEAD ? SURROGATE_PAIR_UNITS : 1;
        }
    }
    return position;
}

/// The position of byte `offset` in `text`.
[[nodiscard]] Position GetPosition(std::string_view text, usize offset) noexcept
{
    return AdvancePosition(text.substr(0, offset), Position{});
}

/// The length of `text` in UTF-16 code units.
[[nodiscard]] uint64 GetUtf16Length(std::string_view text) noexcept
{
    uint64 units = 0;
    for (const char value : text)
    {
        const uint8 byte = static_cast<uint8>(value);
        if ((byte & CONTINUATION_MASK) != CONTINUATION_BYTE)
        {
            units += byte >= FOUR_BYTE_LEAD ? SURROGATE_PAIR_UNITS : 1;
        }
    }
    return units;
}

/// The byte offset of `position` in `text`, clamped to the line's end.
[[nodiscard]] usize GetOffset(std::string_view text, const Position& position) noexcept
{
    usize offset = 0;
    for (uint64 line = 0; line < position.Line && offset < text.size(); ++offset)
    {
        line += text[offset] == '\n' ? 1 : 0;
    }
    uint64 character = 0;
    while (offset < text.size() && text[offset] != '\n' && character < position.Character)
    {
        const uint8 byte = static_cast<uint8>(text[offset]);
        character += byte >= FOUR_BYTE_LEAD ? SURROGATE_PAIR_UNITS : 1;
        ++offset;
        while (offset < text.size() && (static_cast<uint8>(text[offset]) & CONTINUATION_MASK) == CONTINUATION_BYTE)
        {
            ++offset;
        }
    }
    return offset;
}

/// A request or notification: its id (absent for notifications) and parameters.
struct Message final
{
    parsing::JsonValue Id;
    parsing::JsonValue Parameters;
};

/// JSON-RPC error codes the server answers with.
enum class ErrorCode : uint8
{
    InvalidRequest,
    MethodNotFound,
    /// The request is valid but cannot be carried out; the client shows the message.
    RequestFailed,
};

/// One open document.
struct Document final
{
    Array<char> Uri;
    /// Path relative to the workspace root, as the snapshot names it.
    Array<char> Path;
    Array<char> Text;
    /// The client's version of Text, from the last didOpen or didChange that set it.
    uint64 Version = 0;
    bool HasVersion = false;
    /// False after a change that could not be applied: Text then differs from the client's text.
    bool IsTextCurrent = true;
    bool IsInsideRoot = false;
    /// The last published check offered a receiver fix, which every request must prove again.
    bool HasReceiverFix = false;
};

/// The front-end results of the last analyzed document.
struct Analysis final
{
    Snapshot Files;
    language::PreprocessRequest Request;
    language::PreprocessResult Preprocessed;
    language::SyntaxTree Tree;
    language::SemanticModel Model;
    bool HasTree = false;
    bool HasModel = false;
    /// Index of the analyzed document in mDocuments, or MAX_DOCUMENTS.
    usize Document = MAX_DOCUMENTS;
};

/// A byte range of the analyzed document, end exclusive.
struct ByteSpan final
{
    usize First = 0;
    usize Last = 0;
};

/// A migration of the analyzed document's arguments, planned once per analysis.
struct CachedPlan final
{
    language::MigrationPlan Plan;
    bool IsCurrent = false;
};

/// One semantic token of the analyzed document.
struct SemanticToken final
{
    usize Offset = 0;
    usize Bytes = 0;
    uint64 Modifiers = 0;
};

class LuslLanguageService final : public LanguageService
{
public:
    LuslLanguageService(const LanguageServiceOptions& options, MessageSink& inoutSink) noexcept
        : mOptions(options), mSink(inoutSink)
    {
    }

    [[nodiscard]] bool Initialize() noexcept
    {
        if (mOutput.TryResize(MAX_MESSAGE_BYTES) == false || mAnalysis.Files.Initialize() == false)
        {
            WriteError("LUSL language service: out of memory\n");
            return false;
        }
        if (mOptions.Root.empty() == false && openRoot(mOptions.Root) == false)
        {
            WriteError("LUSL language service: the root directory cannot be opened\n");
            return false;
        }
        return true;
    }

    [[nodiscard]] bool HasShutDown() const noexcept override
    {
        return mHasShutDown;
    }

    [[nodiscard]] bool HasExited() const noexcept override
    {
        return mHasExited;
    }

    void HandleMessage(std::string_view body) noexcept override
    {
        parsing::JsonLimits limits;
        limits.MaxInputBytes = MAX_MESSAGE_BYTES;
        limits.MaxStringBytes = compiler::MAX_SOURCE_BYTES;
        limits.MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS;
        limits.MaxDepth = parsing::MAX_JSON_DEPTH;
        limits.MaxWorkspaceBytes = MAX_MESSAGE_BYTES * 4; // ludus-style: magic-number yyjson node overhead per byte
        parsing::JsonDocument document;
        parsing::ParseError error;
        if (document.Read(body, error, limits) != parsing::ParseStatus::Ok || document.Root().Object() == false)
        {
            respondError(parsing::JsonValue{}, ErrorCode::InvalidRequest, "the message is not a JSON object");
            return;
        }
        const parsing::JsonValue root = document.Root();
        std::string_view method;
        const parsing::JsonValue id = root.Get("id");
        const bool isRequest = id.Valid() == true && id.Null() == false;
        if (root.Get("method").String(method) == false)
        {
            // A response to a request of ours; the server sends none.
            return;
        }
        const parsing::JsonValue parameters = root.Get("params");
        const Message request{ .Id = id, .Parameters = parameters };
        if (mHasShutDown == true && method != "exit")
        {
            if (isRequest == true)
            {
                respondError(id, ErrorCode::InvalidRequest, "the server is shut down");
            }
            return;
        }
        if (method == "initialize")
        {
            initialize(request);
        }
        else if (method == "shutdown")
        {
            mHasShutDown = true;
            respondNull(id);
        }
        else if (method == "exit")
        {
            mHasExited = true;
        }
        else if (method == "textDocument/didOpen")
        {
            didOpen(parameters);
        }
        else if (method == "textDocument/didChange")
        {
            didChange(parameters);
        }
        else if (method == "textDocument/didClose")
        {
            didClose(parameters);
        }
        else if (method == "textDocument/definition")
        {
            respondDefinition(request);
        }
        else if (method == "textDocument/hover")
        {
            respondHover(request);
        }
        else if (method == "textDocument/documentSymbol")
        {
            respondSymbols(request);
        }
        else if (method == "textDocument/formatting")
        {
            respondFormatting(request);
        }
        else if (method == "textDocument/rangeFormatting" || method == "textDocument/rangesFormatting")
        {
            respondRangeFormatting(request);
        }
        else if (method == "textDocument/completion")
        {
            respondCompletion(request);
        }
        else if (method == "textDocument/signatureHelp")
        {
            respondSignatureHelp(request);
        }
        else if (method == "textDocument/codeAction")
        {
            respondCodeActions(request);
        }
        else if (method == "textDocument/semanticTokens/full")
        {
            respondSemanticTokens(request);
        }
        else if (isRequest == true)
        {
            respondError(id, ErrorCode::MethodNotFound, "the LUSL language server does not implement this method");
        }
    }

private:
    // ----- Output ---------------------------------------------------------------------------------

    void writeMessage(parsing::JsonWriter& inoutWriter) noexcept
    {
        std::span<const uint8> body;
        if (inoutWriter.Finish(body) != parsing::ParseStatus::Ok)
        {
            WriteError("LUSL language service: a response exceeded the message budget\n");
            return;
        }
        mSink.Write(std::string_view(reinterpret_cast<const char*>(body.data()), body.size()));
    }

    [[nodiscard]] parsing::JsonWriter makeWriter() noexcept
    {
        return parsing::JsonWriter(std::span<uint8>(mOutput.GetData(), mOutput.GetSize()));
    }

    /// Start a response to `id` (its JSON value, echoed as received).
    void beginResponse(parsing::JsonWriter& inoutWriter, parsing::JsonValue id) noexcept
    {
        inoutWriter.Raw("{\"jsonrpc\":\"2.0\",\"id\":");
        writeId(inoutWriter, id);
        inoutWriter.Raw(",\"result\":");
    }

    static void writeId(parsing::JsonWriter& inoutWriter, parsing::JsonValue id) noexcept
    {
        std::string_view text;
        uint64 number = 0;
        if (id.String(text) == true)
        {
            inoutWriter.String(text);
        }
        else if (id.Integer(number) == true)
        {
            inoutWriter.Integer(number);
        }
        else
        {
            inoutWriter.Raw("null");
        }
    }

    void respondError(parsing::JsonValue id, ErrorCode error, std::string_view message) noexcept
    {
        const std::string_view code = error == ErrorCode::MethodNotFound  ? METHOD_NOT_FOUND_CODE
                                      : error == ErrorCode::RequestFailed ? REQUEST_FAILED_CODE
                                                                          : INVALID_REQUEST_CODE;
        parsing::JsonWriter writer = makeWriter();
        writer.Raw("{\"jsonrpc\":\"2.0\",\"id\":");
        writeId(writer, id);
        writer.Raw(",\"error\":{\"code\":");
        writer.Raw(code);
        writer.Raw(",\"message\":");
        writer.String(message);
        writer.Raw("}}");
        writeMessage(writer);
    }

    void respondNull(parsing::JsonValue id) noexcept
    {
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, id);
        writer.Raw("null}");
        writeMessage(writer);
    }

    // ----- Session --------------------------------------------------------------------------------

    [[nodiscard]] bool openRoot(std::string_view path) noexcept
    {
        mRootPath.Clear();
        if (AppendText(path, mRootPath) == false)
        {
            return false;
        }
#if defined(LUDUS_PLATFORM_WINDOWS)
        // `--root C:\path` names the directory that file URIs decode to `C:/path`. Documents match
        // the root, and result URIs are built from it, by '/'-separated prefix.
        for (usize i = 0; i < mRootPath.GetSize(); ++i)
        {
            if (mRootPath[i] == '\\')
            {
                mRootPath[i] = '/';
            }
        }
#endif
        while (mRootPath.GetSize() > 1 && mRootPath[mRootPath.GetSize() - 1] == '/')
        {
            mRootPath.RemoveLast();
        }
        mHasRoot = mRoot.Open(GetView(mRootPath)).Succeeded() == true;
        return mHasRoot;
    }

    void initialize(const Message& message) noexcept
    {
        const parsing::JsonValue id = message.Id;
        const parsing::JsonValue parameters = message.Parameters;
        std::string_view rootUri;
        Array<char> path;
        if (mHasRoot == false && parameters.Get("rootUri").String(rootUri) == true &&
            DecodeFileUri(rootUri, path) == true)
        {
            (void)openRoot(GetView(path));
        }
        // Versioned edits let the client refuse a fix computed for text it has since changed.
        bool canVersionEdits = false;
        mCanVersionEdits = parameters.Get("capabilities")
                                   .Get("workspace")
                                   .Get("workspaceEdit")
                                   .Get("documentChanges")
                                   .Boolean(canVersionEdits) == true &&
                           canVersionEdits == true;
        // An annotated edit asks the client to confirm it with the user first.
        mCanAnnotateEdits = mCanVersionEdits == true && parameters.Get("capabilities")
                                                                .Get("workspace")
                                                                .Get("workspaceEdit")
                                                                .Get("changeAnnotationSupport")
                                                                .Object() == true;
        // Offsets name a parameter's place in the label even when its spelling repeats there.
        bool canUseLabelOffsets = false;
        mCanUseLabelOffsets = parameters.Get("capabilities")
                                      .Get("textDocument")
                                      .Get("signatureHelp")
                                      .Get("signatureInformation")
                                      .Get("parameterInformation")
                                      .Get("labelOffsetSupport")
                                      .Boolean(canUseLabelOffsets) == true &&
                              canUseLabelOffsets == true;
        bool canDisableActions = false;
        mCanDisableActions = parameters.Get("capabilities")
                                     .Get("textDocument")
                                     .Get("codeAction")
                                     .Get("disabledSupport")
                                     .Boolean(canDisableActions) == true &&
                             canDisableActions == true;
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, id);
        writer.Raw("{\"capabilities\":{\"positionEncoding\":\"utf-16\",\"textDocumentSync\":{\"openClose\":true,"
                   "\"change\":");
        writer.Integer(SYNC_INCREMENTAL);
        writer.Raw(
            "},\"definitionProvider\":true,\"hoverProvider\":true,\"documentSymbolProvider\":true,"
            "\"documentFormattingProvider\":true,\"documentRangeFormattingProvider\":{\"rangesSupport\":true},"
            "\"completionProvider\":{\"triggerCharacters\":[\".\"]},"
            "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"],\"retriggerCharacters\":[\")\",\"=\"]},"
            "\"codeActionProvider\":{\"codeActionKinds\":[\"quickfix\",\"refactor.rewrite\"]},"
            "\"semanticTokensProvider\":{\"full\":true,\"legend\":");
        writer.Raw(SEMANTIC_TOKENS_LEGEND);
        writer.Raw("}},\"serverInfo\":{\"name\":\"luslc\"}}}");
        writeMessage(writer);
    }

    // ----- Documents ------------------------------------------------------------------------------

    [[nodiscard]] usize findDocument(std::string_view uri) const noexcept
    {
        for (usize i = 0; i < mDocuments.GetSize(); ++i)
        {
            if (GetView(mDocuments[i].Uri) == uri)
            {
                return i;
            }
        }
        return MAX_DOCUMENTS;
    }

    [[nodiscard]] usize getDocument(parsing::JsonValue parameters) const noexcept
    {
        std::string_view uri;
        if (parameters.Get("textDocument").Get("uri").String(uri) == false)
        {
            return MAX_DOCUMENTS;
        }
        return findDocument(uri);
    }

    void didOpen(parsing::JsonValue parameters) noexcept
    {
        const parsing::JsonValue item = parameters.Get("textDocument");
        std::string_view uri;
        std::string_view text;
        if (item.Get("uri").String(uri) == false || item.Get("text").String(text) == false)
        {
            return;
        }
        usize index = findDocument(uri);
        if (index == MAX_DOCUMENTS)
        {
            if (mDocuments.GetSize() >= MAX_DOCUMENTS)
            {
                WriteError("LUSL language service: too many open documents\n");
                return;
            }
            Document document;
            Array<char> path;
            if (AppendText(uri, document.Uri) == false || DecodeFileUri(uri, path) == false)
            {
                return;
            }
            const std::string_view local = GetView(path);
            const std::string_view root = GetView(mRootPath);
            document.IsInsideRoot = mHasRoot == true && local.size() > root.size() + 1 &&
                                    local.starts_with(root) == true && local[root.size()] == '/';
            if (AppendText(document.IsInsideRoot == true ? local.substr(root.size() + 1) : local, document.Path) ==
                    false ||
                mDocuments.TryAdd(Move(document)) == false)
            {
                return;
            }
            index = mDocuments.GetSize() - 1;
        }
        Document& opened = mDocuments[index];
        opened.HasVersion = item.Get("version").Integer(opened.Version) == true;
        opened.Text.Clear();
        opened.IsTextCurrent = AppendText(text, opened.Text) == true;
        if (opened.IsTextCurrent == true)
        {
            publish(index);
        }
    }

    void didChange(parsing::JsonValue parameters) noexcept
    {
        const usize index = getDocument(parameters);
        const parsing::JsonValue changes = parameters.Get("contentChanges");
        if (index == MAX_DOCUMENTS || changes.Array() == false)
        {
            return;
        }
        Document& changed = mDocuments[index];
        changed.HasVersion = parameters.Get("textDocument").Get("version").Integer(changed.Version) == true;
        for (usize i = 0; i < changes.Count(); ++i)
        {
            const parsing::JsonValue change = changes.At(i);
            std::string_view text;
            if (change.Get("text").String(text) == false)
            {
                continue;
            }
            Array<char>& current = changed.Text;
            const parsing::JsonValue range = change.Get("range");
            Position start;
            Position end;
            if (range.Valid() == false || readPosition(range.Get("start"), start) == false ||
                readPosition(range.Get("end"), end) == false)
            {
                current.Clear();
                changed.IsTextCurrent = AppendText(text, current) == true;
                continue;
            }
            const usize first = GetOffset(GetView(current), start);
            const usize last = GetOffset(GetView(current), end);
            Array<char> edited;
            if (AppendText(GetView(current).substr(0, first), edited) == false || AppendText(text, edited) == false ||
                AppendText(GetView(current).substr(last < first ? first : last), edited) == false)
            {
                // The server's copy no longer matches the client's: offer no edits until a full replacement.
                changed.IsTextCurrent = false;
                mAnalysis.Document = MAX_DOCUMENTS;
                return;
            }
            current = Move(edited);
        }
        publish(index);
    }

    void didClose(parsing::JsonValue parameters) noexcept
    {
        const usize index = getDocument(parameters);
        if (index == MAX_DOCUMENTS)
        {
            return;
        }
        Array<char> uri = Move(mDocuments[index].Uri);
        mDocuments.RemoveAt(index);
        mAnalysis.Document = MAX_DOCUMENTS;
        parsing::JsonWriter writer = makeWriter();
        writer.Raw("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
        writer.String(GetView(uri));
        writer.Raw(",\"diagnostics\":[]}}");
        writeMessage(writer);
    }

    [[nodiscard]] static bool readPosition(parsing::JsonValue value, Position& outPosition) noexcept
    {
        return value.Get("line").Integer(outPosition.Line) == true &&
               value.Get("character").Integer(outPosition.Character) == true;
    }

    // ----- Analysis -------------------------------------------------------------------------------

    [[nodiscard]] language::CheckOptions makeCheckOptions() const noexcept
    {
        language::CheckOptions options;
        options.Style = mOptions.Style;
        options.Arguments = mOptions.Arguments;
        return options;
    }

    /// Check document `index` with the other open documents in place of their files on disk.
    [[nodiscard]] bool analyze(usize index, std::string_view sourceOverride = {}) noexcept
    {
        Analysis& analysis = mAnalysis;
        analysis.Document = MAX_DOCUMENTS;
        mBindingPlan.IsCurrent = false;
        mRenamePlan.IsCurrent = false;
        analysis.HasTree = false;
        analysis.HasModel = false;
        analysis.Files.Clear();
        const Document& document = mDocuments[index];
        const std::string_view source = sourceOverride.empty() == true ? GetView(document.Text) : sourceOverride;
        if (analysis.Files.TryAddText(GetView(document.Path), source) == false)
        {
            return false;
        }
        for (usize i = 0; i < mDocuments.GetSize(); ++i)
        {
            if (i != index && mDocuments[i].IsInsideRoot == true &&
                analysis.Files.TryAddText(GetView(mDocuments[i].Path), GetView(mDocuments[i].Text)) == false)
            {
                return false;
            }
        }
        // File zero always owns the editor's offsets, even when preprocessing starts in
        // the including module. Load it after the overlays so unsaved bytes win.
        std::string_view module = GetView(document.Path);
        if (mHasRoot == true && document.IsInsideRoot == true)
        {
            if (module.ends_with(".luslh") == true && mOptions.TranslationUnit.empty() == false)
            {
                module = mOptions.TranslationUnit;
                if (analysis.Files.TryAdd(mRoot, module, true) == false)
                {
                    return false;
                }
            }
            if (analysis.Files.AddDependencies(mRoot, mOptions.IncludeDirectories) == false)
            {
                return false;
            }
        }
        analysis.Request = language::PreprocessRequest{};
        analysis.Request.Files = analysis.Files.GetFiles();
        analysis.Request.Source = MakeView(module);
        analysis.Request.IncludeDirectories = mOptions.IncludeDirectories;
        analysis.Request.Configuration = mOptions.Configuration;
        analysis.Document = index;
        if (language::Preprocess(analysis.Request, analysis.Preprocessed) != language::Status::Ready)
        {
            return true;
        }
        analysis.HasTree =
            language::Parse(analysis.Request, analysis.Preprocessed, analysis.Tree) == language::Status::Ready;
        if (analysis.HasTree == false)
        {
            return true;
        }
        (void)
            language::Check(analysis.Request, analysis.Preprocessed, analysis.Tree, makeCheckOptions(), analysis.Model);
        analysis.HasModel = analysis.Model.Symbols.IsEmpty() == false;
        return true;
    }

    /// Analyze document `index` unless the last analysis is of it.
    [[nodiscard]] bool ensureAnalysis(usize index) noexcept
    {
        return mAnalysis.Document == index || analyze(index) == true;
    }

    /// Analyze document `index`, re-reading included files when it depends on any so header edits
    /// made on disk cannot leave hover, completion, signature help or semantic tokens stale.
    [[nodiscard]] bool ensureFreshAnalysis(usize index) noexcept
    {
        return (mAnalysis.Document == index && mAnalysis.Files.GetFiles().GetSize() <= 1) || analyze(index) == true;
    }

    void writeRange(parsing::JsonWriter& inoutWriter, std::string_view text, usize first, usize last) noexcept
    {
        const Position start = GetPosition(text, first);
        // A range is short: continue from its start rather than rescanning the document.
        const Position end = last >= first && first <= text.size()
                                 ? AdvancePosition(text.substr(first, last - first), start)
                                 : GetPosition(text, last);
        writePositions(inoutWriter, start, end);
    }

    static void writePositions(parsing::JsonWriter& inoutWriter, const Position& start, const Position& end) noexcept
    {
        inoutWriter.Raw("{\"start\":{\"line\":");
        inoutWriter.Integer(start.Line);
        inoutWriter.Raw(",\"character\":");
        inoutWriter.Integer(start.Character);
        inoutWriter.Raw("},\"end\":{\"line\":");
        inoutWriter.Integer(end.Line);
        inoutWriter.Raw(",\"character\":");
        inoutWriter.Integer(end.Character);
        inoutWriter.Raw("}}");
    }

    /// The end of the identifier, or the next character, at `offset`.
    [[nodiscard]] static usize getWordEnd(std::string_view text, usize offset) noexcept
    {
        usize end = offset;
        while (end < text.size() && IsIdentifierByte(text[end]) == true)
        {
            ++end;
        }
        return end == offset && offset < text.size() ? offset + 1 : end;
    }

    /// The byte offset in the analyzed document where `diagnostic` is shown. A problem in an included
    /// file is shown on the document's first line.
    [[nodiscard]] static usize getDiagnosticStart(const language::Diagnostic& diagnostic) noexcept
    {
        return diagnostic.Location.FileIndex == 0 ? diagnostic.Location.ByteOffset : 0;
    }

    /// The end of the range shown for `diagnostic` starting at `first`: its authored span when it has
    /// one in the analyzed document, otherwise the word there.
    [[nodiscard]] static usize
    getDiagnosticEnd(std::string_view text, const language::Diagnostic& diagnostic, usize first) noexcept
    {
        const usize spanBytes = diagnostic.SpanBytes;
        if (diagnostic.Location.FileIndex == 0 && spanBytes != 0 && first <= text.size() &&
            spanBytes <= text.size() - first)
        {
            return first + spanBytes;
        }
        return getWordEnd(text, first);
    }

    /// Write `diagnostic` as publishDiagnostics reports it.
    void writeDiagnostic(parsing::JsonWriter& inoutWriter, const language::Diagnostic& diagnostic) noexcept
    {
        const std::string_view text = GetView(mDocuments[mAnalysis.Document].Text);
        const usize first = getDiagnosticStart(diagnostic);
        Line message;
        // A problem in an included file names its place.
        if (diagnostic.Location.FileIndex != 0 && diagnostic.Location.IsValid() == true &&
            diagnostic.Location.FileIndex != language::CONFIGURATION_SOURCE)
        {
            message.Append(mAnalysis.Files.GetPath(diagnostic.Location.FileIndex));
            message.Append(":");
            message.AppendUnsigned(diagnostic.Location.Line);
            message.Append(": ");
        }
        message.Append(language::GetDiagnosticCodeName(diagnostic.Code));
        message.Append(": ");
        message.Append(diagnostic.Message.GetView());
        Line code;
        code.Append("LUSL");
        code.AppendUnsigned(static_cast<uint64>(diagnostic.Code), DIAGNOSTIC_CODE_DIGITS);
        inoutWriter.Raw("{\"range\":");
        writeRange(inoutWriter, text, first, getDiagnosticEnd(text, diagnostic, first));
        inoutWriter.Raw(",\"severity\":");
        inoutWriter.Integer(diagnostic.Level == language::Severity::Error ? SEVERITY_ERROR : SEVERITY_WARNING);
        inoutWriter.Raw(",\"code\":");
        inoutWriter.String(code.GetView());
        inoutWriter.Raw(",\"source\":\"luslc\",\"message\":");
        inoutWriter.String(message.GetView());
        inoutWriter.Raw("}");
    }

    void writeDiagnostics(parsing::JsonWriter& inoutWriter,
                          const Array<language::Diagnostic>& diagnostics,
                          bool& inoutIsFirst) noexcept
    {
        for (const language::Diagnostic& diagnostic : diagnostics)
        {
            inoutWriter.Raw(inoutIsFirst == true ? "" : ",");
            inoutIsFirst = false;
            writeDiagnostic(inoutWriter, diagnostic);
        }
    }

    void publish(usize index) noexcept
    {
        if (analyze(index) == false)
        {
            return;
        }
        mDocuments[index].HasReceiverFix = hasReceiverFix();
        parsing::JsonWriter writer = makeWriter();
        writer.Raw("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
        writer.String(GetView(mDocuments[index].Uri));
        writer.Raw(",\"diagnostics\":[");
        bool isFirst = true;
        writeDiagnostics(writer, mAnalysis.Preprocessed.Diagnostics, isFirst);
        writeDiagnostics(writer, mAnalysis.Tree.Diagnostics, isFirst);
        if (mAnalysis.HasTree == true)
        {
            writeDiagnostics(writer, mAnalysis.Model.Diagnostics, isFirst);
        }
        writer.Raw("]}}");
        writeMessage(writer);
    }

    // ----- Queries --------------------------------------------------------------------------------

    /// The preprocessed token of the analyzed document at `offset`, or NO_TOKEN.
    [[nodiscard]] uint32 findToken(usize offset) const noexcept
    {
        const Array<language::Token>& tokens = mAnalysis.Preprocessed.Tokens;
        for (uint32 i = 0; i < tokens.GetSize(); ++i)
        {
            const language::SourceLocation& location = tokens[i].Location;
            if (location.FileIndex == 0 && tokens[i].ExpansionIndex == language::NO_EXPANSION &&
                location.ByteOffset <= offset && offset < location.ByteOffset + tokens[i].SpellingSize)
            {
                return i;
            }
        }
        return language::NO_TOKEN;
    }

    [[nodiscard]] bool hasSymbol(uint32 node) const noexcept
    {
        return mAnalysis.HasModel == true && node < mAnalysis.Model.NodeSymbols.GetSize() &&
               mAnalysis.Model.NodeSymbols[node] != language::NO_SYMBOL;
    }

    /// The syntax node whose principal token is `token`, preferring one bound to a symbol. A callee
    /// name is bound through its call, whose first child it is.
    [[nodiscard]] uint32 findNode(uint32 token) const noexcept
    {
        uint32 found = language::NO_NODE;
        for (uint32 i = 0; i < mAnalysis.Tree.Nodes.GetSize(); ++i)
        {
            if (mAnalysis.Tree.Nodes[i].Token != token)
            {
                continue;
            }
            if (hasSymbol(i) == true)
            {
                return i;
            }
            found = found == language::NO_NODE ? i : found;
        }
        for (uint32 i = 0; i < mAnalysis.Tree.Nodes.GetSize() && found != language::NO_NODE; ++i)
        {
            if (mAnalysis.Tree.Nodes[i].Kind == language::SyntaxKind::CallExpression &&
                mAnalysis.Tree.Nodes[i].FirstChild == found && hasSymbol(i) == true)
            {
                return i;
            }
        }
        return found;
    }

    /// The node at the request's position, or NO_NODE; `outDocument` is its document.
    [[nodiscard]] uint32 locate(parsing::JsonValue parameters, usize& outDocument) noexcept
    {
        outDocument = getDocument(parameters);
        Position position;
        if (outDocument == MAX_DOCUMENTS || readPosition(parameters.Get("position"), position) == false ||
            ensureFreshAnalysis(outDocument) == false || mAnalysis.HasTree == false)
        {
            return language::NO_NODE;
        }
        const uint32 token = findToken(GetOffset(GetView(mDocuments[outDocument].Text), position));
        return token == language::NO_TOKEN ? language::NO_NODE : findNode(token);
    }

    [[nodiscard]] std::string_view spellToken(uint32 token) const noexcept
    {
        return token < mAnalysis.Preprocessed.Tokens.GetSize()
                   ? language::GetTokenSpelling(mAnalysis.Request,
                                                mAnalysis.Preprocessed,
                                                mAnalysis.Preprocessed.Tokens[token])
                   : std::string_view{};
    }

    /// @brief The symbol `node` refers to, or NO_SYMBOL.
    ///
    /// An argument label refers to the parameter of the resolved call, not to a caller's variable of
    /// the same name. A name inside a specialized template refers to the template's parameter.
    /// `outArgument` receives the resolved argument of a label; its Argument is NO_NODE otherwise.
    [[nodiscard]] uint32 resolveSymbol(uint32 node, language::ResolvedArgument& outArgument) const noexcept
    {
        outArgument = language::ResolvedArgument{};
        if (hasSymbol(node) == true)
        {
            return mAnalysis.Model.NodeSymbols[node];
        }
        language::ParameterBindings bindings;
        if (node == language::NO_NODE || mAnalysis.HasModel == false ||
            language::CollectParameterBindings(mAnalysis.Request,
                                               mAnalysis.Preprocessed,
                                               mAnalysis.Tree,
                                               mAnalysis.Model,
                                               bindings) != language::Status::Ready)
        {
            return language::NO_SYMBOL;
        }
        for (const language::ResolvedArgument& argument : bindings.Arguments)
        {
            if (argument.Argument == node && argument.Binding != language::ArgumentBinding::Positional)
            {
                outArgument = argument;
                return argument.Parameter;
            }
        }
        for (const language::ParameterOccurrence& occurrence : bindings.Occurrences)
        {
            if (occurrence.Node == node)
            {
                return occurrence.Parameter;
            }
        }
        return language::NO_SYMBOL;
    }

    /// The direction hover, completion and signature help show for a parameter; a parameter without a
    /// keyword is an input.
    [[nodiscard]] static std::string_view getDirectionQualifier(language::ParameterDirection direction) noexcept
    {
        return direction == language::ParameterDirection::Out     ? "out "
               : direction == language::ParameterDirection::Inout ? "inout "
                                                                  : "in ";
    }

    void respondDefinition(const Message& message) noexcept
    {
        const parsing::JsonValue id = message.Id;
        const parsing::JsonValue parameters = message.Parameters;
        usize document = MAX_DOCUMENTS;
        const uint32 node = locate(parameters, document);
        language::ResolvedArgument argument;
        const uint32 symbol = resolveSymbol(node, argument);
        const uint32 name =
            symbol != language::NO_SYMBOL ? mAnalysis.Model.Symbols[symbol].NameToken : language::NO_TOKEN;
        if (name == language::NO_TOKEN || name >= mAnalysis.Preprocessed.Tokens.GetSize())
        {
            respondNull(id);
            return;
        }
        const language::Token& token = mAnalysis.Preprocessed.Tokens[name];
        const usize file = token.Location.FileIndex;
        Array<char> path;
        Array<char> uri;
        if (file == 0)
        {
            (void)AppendText(GetView(mDocuments[document].Uri), uri);
        }
        else if (AppendText(GetView(mRootPath), path) == false || path.TryAdd('/') == false ||
                 AppendText(mAnalysis.Files.GetPath(file), path) == false || EncodeFileUri(GetView(path), uri) == false)
        {
            respondNull(id);
            return;
        }
        const std::string_view text = mAnalysis.Files.GetText(file);
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, id);
        writer.Raw("{\"uri\":");
        writer.String(GetView(uri));
        writer.Raw(",\"range\":");
        writeRange(writer, text, token.Location.ByteOffset, token.Location.ByteOffset + token.SpellingSize);
        writer.Raw("}}");
        writeMessage(writer);
    }

    /// Hover and signature help show the declared space, which is absent from the interned type.
    [[nodiscard]] language::TypeNameText formatDeclaredType(const language::Symbol& declared) const noexcept
    {
        const language::SemanticModel& model = mAnalysis.Model;
        const language::TypeNameText base =
            language::FormatTypeName(model, declared.Type, mAnalysis.Request, mAnalysis.Preprocessed);
        const Array<language::SyntaxNode>& nodes = mAnalysis.Tree.Nodes;
        if (declared.Declaration >= nodes.GetSize())
        {
            return base;
        }
        uint32 type = nodes[declared.Declaration].FirstChild;
        while (type != language::NO_NODE && nodes[type].Kind == language::SyntaxKind::Attribute)
        {
            type = nodes[type].NextSibling;
        }
        if (type == language::NO_NODE || nodes[type].Kind != language::SyntaxKind::Type ||
            nodes[type].FirstChild == language::NO_NODE)
        {
            return base;
        }

        // Insert inside a resource's element type, or before any array dimensions.
        const uint32 element = nodes[type].FirstChild;
        const bool hasNestedType = nodes[element].FirstChild != language::NO_NODE;
        if (hasNestedType == true)
        {
            type = element;
        }
        const std::string_view name = base.GetView();
        const usize end = name.find(hasNestedType == true ? '>' : '[');
        language::TypeNameText text;
        (void)text.TryAssign(name.substr(0, end));
        for (uint32 child = nodes[type].FirstChild; child != language::NO_NODE; child = nodes[child].NextSibling)
        {
            const uint32 symbol = model.NodeSymbols[child];
            if (symbol >= model.Symbols.GetSize() || model.Symbols[symbol].Kind != language::SymbolKind::Space ||
                text.TryAppend(child == nodes[type].FirstChild ? "<" : ", ") != StringStatus::Ok ||
                text.TryAppend(spellToken(model.Symbols[symbol].NameToken)) != StringStatus::Ok)
            {
                return base;
            }
        }
        if (text.TryAppend(">") != StringStatus::Ok ||
            (end < name.size() && text.TryAppend(name.substr(end)) != StringStatus::Ok))
        {
            return base;
        }
        return text;
    }

    /// Read the declared initializer text of `parameter` via DescribeParameter, collapsing runs of
    /// whitespace to a single space. Returns false when the parameter has no initializer.
    [[nodiscard]] bool getParameterInitializer(uint32 parameter, Array<char>& outInitializer) const noexcept
    {
        outInitializer.Clear();
        language::DeclaredParameter described;
        if (language::DescribeParameter(mAnalysis.Request,
                                        mAnalysis.Preprocessed,
                                        mAnalysis.Tree,
                                        mAnalysis.Model,
                                        parameter,
                                        described) == false ||
            described.InitializerNode == language::NO_NODE)
        {
            return false;
        }
        const language::SourceSpan& span = described.Initializer;
        const std::string_view fileText =
            span.Location.IsValid() == true ? mAnalysis.Files.GetText(span.Location.FileIndex) : std::string_view{};
        if (span.IsEditable == true && span.Bytes > 0 && span.Location.ByteOffset <= fileText.size() &&
            span.Bytes <= fileText.size() - span.Location.ByteOffset)
        {
            const std::string_view raw = fileText.substr(span.Location.ByteOffset, span.Bytes);
            bool isAfterSpace = false;
            for (const char character : raw)
            {
                const bool isSpace = character == ' ' || character == '\t' || character == '\r' || character == '\n';
                if (isSpace == true)
                {
                    isAfterSpace = true;
                    continue;
                }
                if (isAfterSpace == true && outInitializer.IsEmpty() == false && outInitializer.TryAdd(' ') == false)
                {
                    return false;
                }
                isAfterSpace = false;
                if (outInitializer.TryAdd(character) == false)
                {
                    return false;
                }
            }
            return outInitializer.IsEmpty() == false;
        }
        const language::SyntaxNode& node = mAnalysis.Tree.Nodes[described.InitializerNode];
        for (uint32 token = node.FirstToken; token <= node.LastToken && token < mAnalysis.Preprocessed.Tokens.GetSize();
             ++token)
        {
            const std::string_view spelling = spellToken(token);
            if (spelling.empty() == true)
            {
                continue;
            }
            if (outInitializer.IsEmpty() == false && outInitializer.TryAdd(' ') == false)
            {
                return false;
            }
            if (AppendText(spelling, outInitializer) == false)
            {
                return false;
            }
        }
        return outInitializer.IsEmpty() == false;
    }

    /// Explain whether callers must supply `parameter` and what an initializer means.
    /// Returns false when `parameter` is a plain required input.
    [[nodiscard]] bool describeParameterRequirement(uint32 parameter, Line& outRequirement) const noexcept
    {
        outRequirement = Line{};
        language::DeclaredParameter described;
        if (language::DescribeParameter(mAnalysis.Request,
                                        mAnalysis.Preprocessed,
                                        mAnalysis.Tree,
                                        mAnalysis.Model,
                                        parameter,
                                        described) == false)
        {
            return false;
        }
        Array<char> initializer;
        const bool hasInitializer = getParameterInitializer(parameter, initializer);
        if (described.Direction == language::ParameterDirection::Out)
        {
            if (hasInitializer == true)
            {
                const std::string_view value = GetView(initializer);
                outRequirement.Append("Required destination. The function initializes ");
                outRequirement.Append(described.Name);
                outRequirement.Append(" to ");
                outRequirement.Append(value == "0" ? "zero" : value);
                outRequirement.Append(" on entry.");
            }
            else
            {
                outRequirement.Append("Required destination.");
            }
            return true;
        }
        if (described.Direction == language::ParameterDirection::Inout)
        {
            outRequirement.Append("Required initialized writable destination.");
            return true;
        }
        if (described.IsRequired == false && hasInitializer == true)
        {
            outRequirement.Append("Optional input. Omit it to use ");
            outRequirement.Append(GetView(initializer));
            outRequirement.Append(".");
            return true;
        }
        return false;
    }

    /// Append the declared initializer (` = value`) of `parameter` when it has one.
    void appendParameterInitializer(uint32 parameter, Line& inoutLine) const noexcept
    {
        Array<char> initializer;
        if (getParameterInitializer(parameter, initializer) == true)
        {
            inoutLine.Append(" = ");
            inoutLine.Append(GetView(initializer));
        }
    }

    /// A one-line description of `symbol`, as hover shows it.
    void describeSymbol(uint32 symbol, Line& inoutLine) const noexcept
    {
        const language::Symbol& declared = mAnalysis.Model.Symbols[symbol];
        const std::string_view name = spellToken(declared.NameToken);
        switch (declared.Kind)
        {
            case language::SymbolKind::Function:
            case language::SymbolKind::Intrinsic: {
                const language::TypeNameText result = formatDeclaredType(declared);
                inoutLine.Append(result.GetView());
                inoutLine.Append(" ");
                inoutLine.Append(name);
                inoutLine.Append("(");
                for (uint32 i = 0; i < declared.MemberCount; ++i)
                {
                    const uint32 parameterSymbol = mAnalysis.Model.Members[declared.FirstMember + i];
                    const language::Symbol& parameter = mAnalysis.Model.Symbols[parameterSymbol];
                    const language::TypeNameText type = formatDeclaredType(parameter);
                    inoutLine.Append(i == 0 ? "" : ", ");
                    inoutLine.Append(getDirectionQualifier(parameter.Direction));
                    inoutLine.Append(type.GetView());
                    inoutLine.Append(" ");
                    inoutLine.Append(spellToken(parameter.NameToken));
                    appendParameterInitializer(parameterSymbol, inoutLine);
                }
                inoutLine.Append(")");
                return;
            }
            case language::SymbolKind::Struct:
                inoutLine.Append("struct ");
                inoutLine.Append(name);
                return;
            case language::SymbolKind::Interface:
                inoutLine.Append("interface ");
                inoutLine.Append(name);
                return;
            case language::SymbolKind::Enum:
                inoutLine.Append("enum class ");
                inoutLine.Append(name);
                return;
            case language::SymbolKind::Concept:
                inoutLine.Append("concept ");
                inoutLine.Append(name);
                return;
            case language::SymbolKind::Space:
                inoutLine.Append("space ");
                inoutLine.Append(name);
                return;
            case language::SymbolKind::Enumerator: {
                inoutLine.Append(spellToken(mAnalysis.Model.Symbols[declared.Parent].NameToken));
                inoutLine.Append("::");
                inoutLine.Append(name);
                return;
            }
            default: {
                const language::TypeNameText type = formatDeclaredType(declared);
                inoutLine.Append(getConstantQualifier(declared));
                if (declared.Kind == language::SymbolKind::Parameter)
                {
                    inoutLine.Append(getDirectionQualifier(declared.Direction));
                }
                inoutLine.Append(type.GetView());
                inoutLine.Append(" ");
                inoutLine.Append(name);
                if (declared.Kind == language::SymbolKind::Parameter)
                {
                    appendParameterInitializer(symbol, inoutLine);
                }
                return;
            }
        }
    }

    /// True for a `static const` variable; a function-local `const` belongs to its function.
    [[nodiscard]] bool isStaticConstant(const language::Symbol& declared) const noexcept
    {
        return declared.Kind == language::SymbolKind::Variable && declared.IsConstant == true &&
               declared.Declaration < mAnalysis.Tree.Nodes.GetSize() &&
               mAnalysis.Tree.Nodes[declared.Declaration].IsStatic == true;
    }

    /// The qualifier a hover shows before the type of `declared`, as its declaration spells it.
    [[nodiscard]] std::string_view getConstantQualifier(const language::Symbol& declared) const noexcept
    {
        if (declared.Kind == language::SymbolKind::Parameter)
        {
            return declared.IsConstParameter == true ? "const " : std::string_view{};
        }
        if (declared.Kind != language::SymbolKind::Variable || declared.IsConstant == false)
        {
            return {};
        }
        return isStaticConstant(declared) == true ? "static const " : "const ";
    }

    void respondHover(const Message& message) noexcept
    {
        const parsing::JsonValue id = message.Id;
        const parsing::JsonValue parameters = message.Parameters;
        usize document = MAX_DOCUMENTS;
        const uint32 node = locate(parameters, document);
        if (node == language::NO_NODE || mAnalysis.HasModel == false)
        {
            respondNull(id);
            return;
        }
        Line text;
        language::ResolvedArgument argument;
        const uint32 symbol = resolveSymbol(node, argument);
        const uint32 type = mAnalysis.Model.NodeTypes[node];
        if (symbol != language::NO_SYMBOL)
        {
            describeSymbol(symbol, text);
        }
        else if (type != language::NO_TYPE)
        {
            const language::TypeNameText name =
                language::FormatTypeName(mAnalysis.Model, type, mAnalysis.Request, mAnalysis.Preprocessed);
            if (argument.Argument != language::NO_NODE)
            {
                text.Append(getDirectionQualifier(argument.Direction));
            }
            text.Append(name.GetView());
            if (argument.Argument != language::NO_NODE)
            {
                // The label of a built-in function, whose parameters have no declaration.
                text.Append(" ");
                text.Append(argument.Name);
            }
        }
        else
        {
            respondNull(id);
            return;
        }
        Line markdown;
        markdown.Append("```lusl\n");
        markdown.Append(text.GetView());
        markdown.Append("\n```");
        if (symbol != language::NO_SYMBOL)
        {
            const language::Symbol& hovered = mAnalysis.Model.Symbols[symbol];
            if (hovered.Kind == language::SymbolKind::Parameter)
            {
                Line requirement;
                if (describeParameterRequirement(symbol, requirement) == true)
                {
                    markdown.Append("\n\n");
                    markdown.Append(requirement.GetView());
                }
            }
            else if (hovered.Kind == language::SymbolKind::Function || hovered.Kind == language::SymbolKind::Intrinsic)
            {
                bool hasNote = false;
                for (uint32 i = 0; i < hovered.MemberCount; ++i)
                {
                    const uint32 parameterSymbol = mAnalysis.Model.Members[hovered.FirstMember + i];
                    Array<char> initializer;
                    Line requirement;
                    if (getParameterInitializer(parameterSymbol, initializer) == true &&
                        describeParameterRequirement(parameterSymbol, requirement) == true)
                    {
                        markdown.Append(hasNote == false ? "\n\n" : "\n");
                        hasNote = true;
                        markdown.Append(spellToken(mAnalysis.Model.Symbols[parameterSymbol].NameToken));
                        markdown.Append(": ");
                        markdown.Append(requirement.GetView());
                    }
                }
            }
        }
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, id);
        writer.Raw("{\"contents\":{\"kind\":\"markdown\",\"value\":");
        writer.String(markdown.GetView());
        writer.Raw("}}}");
        writeMessage(writer);
    }

    [[nodiscard]] static uint64 getSymbolKind(const language::Symbol& declared, bool isMember) noexcept
    {
        switch (declared.Kind)
        {
            case language::SymbolKind::Function:
                return isMember == true ? SYMBOL_METHOD : SYMBOL_FUNCTION;
            case language::SymbolKind::Struct:
                return SYMBOL_STRUCT;
            case language::SymbolKind::Enum:
                return SYMBOL_ENUM;
            case language::SymbolKind::Enumerator:
                return SYMBOL_ENUM_MEMBER;
            case language::SymbolKind::Interface:
            case language::SymbolKind::Concept:
                return SYMBOL_INTERFACE;
            case language::SymbolKind::Field:
                return SYMBOL_FIELD;
            default:
                return declared.IsConstant == true ? SYMBOL_CONSTANT : SYMBOL_VARIABLE;
        }
    }

    /// Write the DocumentSymbol of the declaration `node`; false when it names nothing.
    [[nodiscard]] bool writeSymbol(parsing::JsonWriter& inoutWriter, uint32 node, bool isMember, bool isFirst) noexcept
    {
        const uint32 symbol =
            node < mAnalysis.Model.NodeSymbols.GetSize() ? mAnalysis.Model.NodeSymbols[node] : language::NO_SYMBOL;
        if (symbol == language::NO_SYMBOL)
        {
            return false;
        }
        const language::Symbol& declared = mAnalysis.Model.Symbols[symbol];
        const language::SyntaxNode& syntax = mAnalysis.Tree.Nodes[node];
        const Array<language::Token>& tokens = mAnalysis.Preprocessed.Tokens;
        if (declared.NameToken >= tokens.GetSize() || tokens[declared.NameToken].Location.FileIndex != 0 ||
            syntax.FirstToken >= tokens.GetSize() || syntax.LastToken >= tokens.GetSize())
        {
            return false;
        }
        const std::string_view text = GetView(mDocuments[mAnalysis.Document].Text);
        const language::Token& name = tokens[declared.NameToken];
        const language::Token& first = tokens[syntax.FirstToken];
        const language::Token& last = tokens[syntax.LastToken];
        const usize start = first.Location.FileIndex == 0 ? first.Location.ByteOffset : name.Location.ByteOffset;
        const usize end = last.Location.FileIndex == 0 ? last.Location.ByteOffset + last.SpellingSize
                                                       : name.Location.ByteOffset + name.SpellingSize;
        inoutWriter.Raw(isFirst == true ? "{\"name\":" : ",{\"name\":");
        inoutWriter.String(spellToken(declared.NameToken));
        inoutWriter.Raw(",\"kind\":");
        inoutWriter.Integer(getSymbolKind(declared, isMember));
        inoutWriter.Raw(",\"range\":");
        writeRange(inoutWriter, text, start, end < start ? start : end);
        inoutWriter.Raw(",\"selectionRange\":");
        writeRange(inoutWriter, text, name.Location.ByteOffset, name.Location.ByteOffset + name.SpellingSize);
        if (declared.Kind == language::SymbolKind::Struct || declared.Kind == language::SymbolKind::Enum ||
            declared.Kind == language::SymbolKind::Interface)
        {
            inoutWriter.Raw(",\"children\":[");
            bool isChildFirst = true;
            for (uint32 child = syntax.FirstChild; child != language::NO_NODE;
                 child = mAnalysis.Tree.Nodes[child].NextSibling)
            {
                if (writeSymbol(inoutWriter, child, true, isChildFirst) == true)
                {
                    isChildFirst = false;
                }
            }
            inoutWriter.Raw("]");
        }
        inoutWriter.Raw("}");
        return true;
    }

    void respondSymbols(const Message& message) noexcept
    {
        const parsing::JsonValue id = message.Id;
        const parsing::JsonValue parameters = message.Parameters;
        const usize document = getDocument(parameters);
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, id);
        writer.Raw("[");
        if (document != MAX_DOCUMENTS && ensureAnalysis(document) == true && mAnalysis.HasModel == true)
        {
            bool isFirst = true;
            for (uint32 node = mAnalysis.Tree.Nodes[0].FirstChild; node != language::NO_NODE;
                 node = mAnalysis.Tree.Nodes[node].NextSibling)
            {
                const bool isBlock = mAnalysis.Tree.Nodes[node].Kind == language::SyntaxKind::ExternSlangBlock;
                for (uint32 item = isBlock == true ? mAnalysis.Tree.Nodes[node].FirstChild : node;
                     item != language::NO_NODE;
                     item = isBlock == true ? mAnalysis.Tree.Nodes[item].NextSibling : language::NO_NODE)
                {
                    if (writeSymbol(writer, item, false, isFirst) == true)
                    {
                        isFirst = false;
                    }
                }
            }
        }
        writer.Raw("]}");
        writeMessage(writer);
    }

    /// Resolve the style of `document` into mFormatStyle, or answer request `id` with the reason it failed.
    [[nodiscard]] bool resolveStyle(parsing::JsonValue id, usize document) noexcept
    {
        const std::string_view path = document != MAX_DOCUMENTS && mDocuments[document].IsInsideRoot == true
                                          ? GetView(mDocuments[document].Path)
                                          : std::string_view{};
        if (language::ResolveFormatStyle(mRoot, MakeView(path), language::ShaderDialect::Lusl, mFormatStyle) ==
            language::Status::Ready)
        {
            return true;
        }
        Line reason;
        if (mFormatStyle.Diagnostics.IsEmpty() == false)
        {
            const language::StyleRowText row = language::DescribeStyleProperty(mFormatStyle.Diagnostics[0]);
            reason.Append(row.GetView());
        }
        else
        {
            reason.Append("Cannot resolve shader style. Free memory and retry.");
        }
        respondError(id, ErrorCode::InvalidRequest, reason.GetView());
        return false;
    }

    /// Read `range`, or each of `ranges`, as byte spans of `text`.
    [[nodiscard]] static bool readFormatSpans(parsing::JsonValue parameters,
                                              std::string_view text,
                                              Array<language::FormatSpan>& outSpans) noexcept
    {
        const parsing::JsonValue ranges = parameters.Get("ranges");
        const bool hasRanges = ranges.Array();
        const usize count = hasRanges == true ? ranges.Count() : 1;
        if (count == 0 || count > MAX_FORMAT_RANGES)
        {
            return false;
        }
        for (usize i = 0; i < count; ++i)
        {
            const parsing::JsonValue range = hasRanges == true ? ranges.At(i) : parameters.Get("range");
            Position start;
            Position end;
            if (readPosition(range.Get("start"), start) == false || readPosition(range.Get("end"), end) == false)
            {
                return false;
            }
            const usize first = GetOffset(text, start);
            const usize last = GetOffset(text, end);
            if (outSpans.TryAdd(language::FormatSpan{first, last < first ? 0 : last - first}) == false)
            {
                return false;
            }
        }
        return true;
    }

    /// Format the complete statements in the requested ranges with minimal edits. A range that cuts a
    /// statement gets an error that names the repair, because the protocol has no other way to say it.
    void respondRangeFormatting(const Message& message) noexcept
    {
        const usize document = getDocument(message.Parameters);
        if (resolveStyle(message.Id, document) == false)
        {
            return;
        }
        const bool isUsable = document != MAX_DOCUMENTS && mDocuments[document].IsTextCurrent == true;
        const std::string_view text = isUsable == true ? GetView(mDocuments[document].Text) : std::string_view{};
        Array<language::FormatSpan> spans;
        if (isUsable == true && readFormatSpans(message.Parameters, text, spans) == false)
        {
            respondError(message.Id, ErrorCode::InvalidRequest, "range formatting takes 1 to 4096 document ranges");
            return;
        }
        language::FormatRefusal refusal;
        language::FormatResult result;
        if (isUsable == true)
        {
            // A source that does not lex has no edits; its diagnostics say why.
            (void)language::FormatSelections(MakeView(text), mFormatStyle, spans, refusal, result);
        }
        if (refusal.Reason != language::FormatRefusalReason::None &&
            refusal.Reason != language::FormatRefusalReason::NoTarget)
        {
            respondError(message.Id, ErrorCode::RequestFailed, language::DescribeFormatRefusal(refusal.Reason));
            return;
        }
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, message.Id);
        writer.Raw("[");
        const std::string_view formatted(result.Text.GetData(), result.Text.GetSize());
        usize offset = 0;
        Position position;
        for (usize i = 0; i < result.Edits.GetSize(); ++i)
        {
            // Edits are in source order: continue from the last one rather than rescanning the document.
            const language::FormatEdit& edit = result.Edits[i];
            position = AdvancePosition(text.substr(offset, edit.Original.Offset - offset), position);
            offset = edit.Original.Offset + edit.Original.Size;
            const Position end = AdvancePosition(text.substr(edit.Original.Offset, edit.Original.Size), position);
            writer.Raw(i == 0 ? "{\"range\":" : ",{\"range\":");
            writePositions(writer, position, end);
            writer.Raw(",\"newText\":");
            writer.String(formatted.substr(edit.ReplacementOffset, edit.ReplacementSize));
            writer.Raw("}");
            position = end;
        }
        writer.Raw("]}");
        writeMessage(writer);
    }

    void respondFormatting(const Message& message) noexcept
    {
        const parsing::JsonValue id = message.Id;
        const parsing::JsonValue parameters = message.Parameters;
        const usize document = getDocument(parameters);
        if (resolveStyle(id, document) == false)
        {
            return;
        }
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, id);
        language::FormatResult result;
        if (document == MAX_DOCUMENTS ||
            language::FormatSource(MakeView(GetView(mDocuments[document].Text)), mFormatStyle, result) !=
                language::Status::Ready)
        {
            // A source that does not lex is left alone; its diagnostics say why.
            writer.Raw("[]}");
            writeMessage(writer);
            return;
        }
        const std::string_view text = GetView(mDocuments[document].Text);
        const std::string_view formatted(result.Text.GetData(), result.Text.GetSize());
        if (formatted == text)
        {
            writer.Raw("[]}");
            writeMessage(writer);
            return;
        }
        writer.Raw("[{\"range\":");
        writeRange(writer, text, 0, text.size());
        writer.Raw(",\"newText\":");
        writer.String(formatted);
        writer.Raw("}]}");
        writeMessage(writer);
    }

    static void
    writeCompletion(parsing::JsonWriter& inoutWriter, std::string_view label, uint64 kind, bool& inoutIsFirst) noexcept
    {
        inoutWriter.Raw(inoutIsFirst == true ? "{\"label\":" : ",{\"label\":");
        inoutIsFirst = false;
        inoutWriter.String(label);
        inoutWriter.Raw(",\"kind\":");
        inoutWriter.Integer(kind);
        inoutWriter.Raw("}");
    }

    [[nodiscard]] static uint64 getCompletionKind(const language::Symbol& declared) noexcept
    {
        switch (declared.Kind)
        {
            case language::SymbolKind::Function:
            case language::SymbolKind::Intrinsic:
                return COMPLETION_FUNCTION;
            case language::SymbolKind::Struct:
                return COMPLETION_STRUCT;
            case language::SymbolKind::Enum:
                return COMPLETION_ENUM;
            case language::SymbolKind::Interface:
            case language::SymbolKind::Concept:
                return COMPLETION_INTERFACE;
            case language::SymbolKind::Field:
                return COMPLETION_FIELD;
            default:
                return declared.IsConstant == true ? COMPLETION_CONSTANT : COMPLETION_VARIABLE;
        }
    }

    [[nodiscard]] static usize getMemberStart(std::string_view text, usize offset) noexcept
    {
        while (offset > 0 && IsIdentifierByte(text[offset - 1]) == true)
        {
            --offset;
        }
        return offset >= 2 && text[offset - 1] == '.' ? offset : std::string_view::npos;
    }

    /// Analyze a private copy with the unfinished member removed. Byte offsets
    /// up to the receiver stay stable, and ordinary diagnostics keep the real text.
    [[nodiscard]] bool analyzeCompletionReceiver(usize document, std::string_view text, usize memberStart) noexcept
    {
        usize memberEnd = memberStart;
        while (memberEnd < text.size() && IsIdentifierByte(text[memberEnd]) == true)
        {
            ++memberEnd;
        }
        const std::string_view rest = text.substr(memberEnd);
        const usize next = rest.find_first_not_of(" \t\r");
        const bool shouldAddTerminator = next == std::string_view::npos || rest[next] == '\n' || rest[next] == '}';
        Array<char> repaired;
        if (AppendText(text.substr(0, memberStart - 1), repaired) == false ||
            (shouldAddTerminator == true && repaired.TryAdd(';') == false) || AppendText(rest, repaired) == false)
        {
            return false;
        }
        return analyze(document, GetView(repaired));
    }

    /// Fields and methods of the receiver, or false when the caret follows no dot.
    [[nodiscard]] bool
    writeMemberCompletions(parsing::JsonWriter& inoutWriter, usize memberStart, bool& inoutIsFirst) noexcept
    {
        if (memberStart == std::string_view::npos)
        {
            return false;
        }
        const uint32 token = findToken(memberStart - 2);
        const uint32 node = token == language::NO_TOKEN ? language::NO_NODE : findNode(token);
        if (node == language::NO_NODE || mAnalysis.HasModel == false)
        {
            return true;
        }
        const uint32 type = mAnalysis.Model.NodeTypes[node];
        if (type == language::NO_TYPE || mAnalysis.Model.Types[type].Kind != language::TypeKind::Struct)
        {
            return true;
        }
        const language::Symbol& structure = mAnalysis.Model.Symbols[mAnalysis.Model.Types[type].Symbol];
        for (uint32 i = 0; i < structure.MemberCount; ++i)
        {
            const language::Symbol& member =
                mAnalysis.Model.Symbols[mAnalysis.Model.Members[structure.FirstMember + i]];
            writeCompletion(inoutWriter, spellToken(member.NameToken), getCompletionKind(member), inoutIsFirst);
        }
        return true;
    }

    void respondCompletion(const Message& message) noexcept
    {
        const parsing::JsonValue id = message.Id;
        const parsing::JsonValue parameters = message.Parameters;
        const usize document = getDocument(parameters);
        Position position;
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, id);
        writer.Raw("[");
        bool isFirst = true;
        if (document != MAX_DOCUMENTS && readPosition(parameters.Get("position"), position) == true &&
            ensureFreshAnalysis(document) == true)
        {
            const std::string_view text = GetView(mDocuments[document].Text);
            const usize caret = GetOffset(text, position);
            const usize memberStart = getMemberStart(text, caret);
            const bool shouldRecover = memberStart != std::string_view::npos && mAnalysis.HasTree == false;
            if (shouldRecover == true)
            {
                static_cast<void>(analyzeCompletionReceiver(document, text, memberStart));
            }
            bool isPrivate = shouldRecover;
            if (writeMemberCompletions(writer, memberStart, isFirst) == false)
            {
                CallSite site;
                usize visibleEnd = caret;
                if (FindCallSite(text, caret, site) == true)
                {
                    isPrivate = analyzeUnfinishedCall(document, site);
                    // A private copy ends at the call.
                    visibleEnd = isPrivate == true ? site.CompletedEnd : caret;
                    writeBindingCompletions(writer, site, caret, isFirst);
                }
                writeLocalCompletions(writer, visibleEnd, isFirst);
                writeNameCompletions(writer, isFirst);
            }
            if (isPrivate == true)
            {
                mAnalysis.Document = MAX_DOCUMENTS;
            }
        }
        writer.Raw("]}");
        writeMessage(writer);
    }

    /// The bytes `node` spans in the analyzed document; false when it starts or ends elsewhere.
    [[nodiscard]] bool getNodeSpan(uint32 node, ByteSpan& outSpan) const noexcept
    {
        const Array<language::Token>& tokens = mAnalysis.Preprocessed.Tokens;
        const language::SyntaxNode& syntax = mAnalysis.Tree.Nodes[node];
        if (syntax.FirstToken >= tokens.GetSize() || syntax.LastToken >= tokens.GetSize() ||
            tokens[syntax.FirstToken].Location.FileIndex != 0 || tokens[syntax.LastToken].Location.FileIndex != 0)
        {
            return false;
        }
        outSpan.First = tokens[syntax.FirstToken].Location.ByteOffset;
        outSpan.Last = usize{tokens[syntax.LastToken].Location.ByteOffset} + tokens[syntax.LastToken].SpellingSize;
        return outSpan.First <= outSpan.Last;
    }

    /// The parameters and local variables declared before byte `caret` in the scopes around it.
    void writeLocalCompletions(parsing::JsonWriter& inoutWriter, usize caret, bool& inoutIsFirst) noexcept
    {
        const Array<language::SyntaxNode>& nodes = mAnalysis.Tree.Nodes;
        uint32 scope = mAnalysis.HasTree == true && nodes.IsEmpty() == false ? 0 : language::NO_NODE;
        while (scope != language::NO_NODE)
        {
            const language::SyntaxKind kind = nodes[scope].Kind;
            // Declarations at module level and in types are not locals.
            const bool hasLocals =
                kind != language::SyntaxKind::TranslationUnit && kind != language::SyntaxKind::ExternSlangBlock &&
                kind != language::SyntaxKind::StructDeclaration && kind != language::SyntaxKind::InterfaceDeclaration &&
                kind != language::SyntaxKind::ExtensionDeclaration;
            uint32 inner = language::NO_NODE;
            for (uint32 child = nodes[scope].FirstChild; child != language::NO_NODE; child = nodes[child].NextSibling)
            {
                ByteSpan span;
                if (getNodeSpan(child, span) == false)
                {
                    continue;
                }
                const bool isDeclaration = nodes[child].Kind == language::SyntaxKind::VariableDeclaration ||
                                           nodes[child].Kind == language::SyntaxKind::Parameter;
                if (isDeclaration == true && hasLocals == true && span.Last <= caret)
                {
                    const std::string_view name = spellToken(nodes[child].Token);
                    if (name.empty() == false)
                    {
                        const bool isConstant = nodes[child].IsConst == true || nodes[child].IsStatic == true;
                        writeCompletion(inoutWriter,
                                        name,
                                        isConstant == true ? COMPLETION_CONSTANT : COMPLETION_VARIABLE,
                                        inoutIsFirst);
                    }
                }
                inner = span.First < caret && caret < span.Last ? child : inner;
            }
            scope = inner;
        }
    }

    /// Complete bindings such as `queries <=> queries` for the argument at the caret. Each replaces
    /// the typed prefix in one edit and is found by the parameter's name.
    void writeBindingCompletions(parsing::JsonWriter& inoutWriter,
                                 const CallSite& site,
                                 usize caret,
                                 bool& inoutIsFirst) noexcept
    {
        if (mAnalysis.HasModel == false)
        {
            return;
        }
        const std::string_view text = GetView(mDocuments[mAnalysis.Document].Text);
        const BindingQuery query
        {
            .Request = mAnalysis.Request,
            .Preprocessed = mAnalysis.Preprocessed,
            .Model = mAnalysis.Model,
            .Options = makeCheckOptions(),
            .Text = text,
            .Site = site,
            .Caret = caret,
        };
        StaticArray<BindingSuggestion, MAX_BINDING_SUGGESTIONS> suggestions{};
        const usize count = FindBindingSuggestions(query, suggestions);
        usize start = caret;
        while (start > 0 && IsIdentifierByte(text[start - 1]) == true)
        {
            --start;
        }
        for (usize i = 0; i < count; ++i)
        {
            const BindingSuggestion& suggestion = suggestions[i];
            Line binding;
            binding.Append(suggestion.Name);
            binding.Append(" ");
            binding.Append(GetBindingOperator(suggestion.Direction));
            binding.Append(" ");
            binding.Append(suggestion.Name);
            Line detail;
            Line documentation;
            bool hasDocumentation = false;
            if (suggestion.Parameter != language::NO_SYMBOL)
            {
                describeSymbol(suggestion.Parameter, detail);
                hasDocumentation = describeParameterRequirement(suggestion.Parameter, documentation);
            }
            else
            {
                detail.Append(getDirectionQualifier(suggestion.Direction));
                detail.Append(suggestion.Name);
            }
            // A space sorts before every name, so clients that sort by text list the binding first.
            Line order;
            order.Append(" ");
            order.Append(suggestion.Name);
            inoutWriter.Raw(inoutIsFirst == true ? "{\"label\":" : ",{\"label\":");
            inoutIsFirst = false;
            inoutWriter.String(binding.GetView());
            inoutWriter.Raw(",\"kind\":");
            inoutWriter.Integer(COMPLETION_VARIABLE);
            inoutWriter.Raw(",\"detail\":");
            inoutWriter.String(detail.GetView());
            if (hasDocumentation == true)
            {
                inoutWriter.Raw(",\"documentation\":");
                inoutWriter.String(documentation.GetView());
            }
            inoutWriter.Raw(",\"filterText\":");
            inoutWriter.String(suggestion.Name);
            inoutWriter.Raw(",\"sortText\":");
            inoutWriter.String(order.GetView());
            inoutWriter.Raw(",\"preselect\":true,\"textEdit\":{\"range\":");
            writeRange(inoutWriter, text, start, caret);
            inoutWriter.Raw(",\"newText\":");
            inoutWriter.String(binding.GetView());
            inoutWriter.Raw("}}");
        }
    }

    /// Keywords, built-in types and every module-level name.
    void writeNameCompletions(parsing::JsonWriter& inoutWriter, bool& inoutIsFirst) noexcept
    {
        const BorrowedView<const std::string_view> keywords = language::GetKeywords();
        for (usize i = 0; i < keywords.GetSize(); ++i)
        {
            writeCompletion(inoutWriter, keywords[i], COMPLETION_KEYWORD, inoutIsFirst);
        }
        for (const std::string_view scalar : SCALAR_NAMES)
        {
            writeCompletion(inoutWriter, scalar, COMPLETION_STRUCT, inoutIsFirst);
            for (uint32 size = MIN_COMPONENTS; size <= MAX_COMPONENTS; ++size)
            {
                Line vector;
                vector.Append(scalar);
                vector.Append("x");
                vector.AppendUnsigned(size);
                writeCompletion(inoutWriter, vector.GetView(), COMPLETION_STRUCT, inoutIsFirst);
            }
        }
        for (const std::string_view resource : RESOURCE_NAMES)
        {
            writeCompletion(inoutWriter, resource, COMPLETION_STRUCT, inoutIsFirst);
        }
        if (mAnalysis.HasModel == false)
        {
            return;
        }
        for (const language::Symbol& declared : mAnalysis.Model.Symbols)
        {
            const bool isModuleLevel =
                declared.Parent == language::NO_SYMBOL &&
                (declared.Kind == language::SymbolKind::Intrinsic || declared.Kind == language::SymbolKind::Function ||
                 declared.Kind == language::SymbolKind::Struct || declared.Kind == language::SymbolKind::Enum ||
                 declared.Kind == language::SymbolKind::Interface || declared.Kind == language::SymbolKind::Concept ||
                 (declared.Kind == language::SymbolKind::Variable &&
                  (isStaticConstant(declared) == true || declared.IsGroupshared == true ||
                   declared.Slot != language::NO_LOCATION || declared.IsExtern == true)));
            if (isModuleLevel == true)
            {
                const std::string_view name =
                    declared.NameToken == language::NO_TOKEN ? std::string_view{} : spellToken(declared.NameToken);
                if (name.empty() == false)
                {
                    writeCompletion(inoutWriter, name, getCompletionKind(declared), inoutIsFirst);
                }
            }
        }
    }

    // ----- Signature help -------------------------------------------------------------------------

    /// One overload a signature help answer may list.
    struct Overload final
    {
        uint32 Symbol = language::NO_SYMBOL;
        /// The parameter the caret's argument binds to; the parameter count when it binds to none.
        uint32 ActiveParameter = 0;
        /// False when an argument written in the call cannot bind to this overload.
        bool IsViable = true;
    };

    /// The checked call at the caret: its CallExpression and the overload the checker chose.
    struct CheckedCall final
    {
        /// The CallExpression node, or NO_NODE when the analyzed text has no such call.
        uint32 Node = language::NO_NODE;
        /// The function template the checker resolved the call to, or NO_SYMBOL.
        uint32 Resolved = language::NO_SYMBOL;
    };

    /// The CallExpression whose callee is the token at byte `calleeOffset` of the analyzed
    /// document, or NO_NODE.
    [[nodiscard]] uint32 findCall(usize calleeOffset) const noexcept
    {
        const uint32 callee = findToken(calleeOffset);
        if (callee == language::NO_TOKEN)
        {
            return language::NO_NODE;
        }
        const Array<language::SyntaxNode>& nodes = mAnalysis.Tree.Nodes;
        for (uint32 i = 0; i < nodes.GetSize(); ++i)
        {
            if (nodes[i].Kind == language::SyntaxKind::CallExpression && nodes[i].FirstChild != language::NO_NODE &&
                nodes[nodes[i].FirstChild].Token == callee)
            {
                return i;
            }
        }
        return language::NO_NODE;
    }

    /// The template a specialization instance `symbol` was made from, or `symbol` itself.
    [[nodiscard]] uint32 getTemplate(uint32 symbol) const noexcept
    {
        for (const language::Specialization& specialization : mAnalysis.Model.Specializations)
        {
            if (specialization.Function == symbol)
            {
                return specialization.Template;
            }
        }
        return symbol;
    }

    /// The position of the parameter `name` of `function`, or its parameter count.
    [[nodiscard]] uint32 findParameter(const language::Symbol& function, std::string_view name) const noexcept
    {
        for (uint32 i = 0; i < function.MemberCount; ++i)
        {
            const language::Symbol& parameter =
                mAnalysis.Model.Symbols[mAnalysis.Model.Members[function.FirstMember + i]];
            if (spellToken(parameter.NameToken) == name)
            {
                return i;
            }
        }
        return function.MemberCount;
    }

    /// Whether an argument of `site` names the parameter at `position` of `function`.
    [[nodiscard]] bool isLabeled(const CallSite& site, const language::Symbol& function, uint32 position) const noexcept
    {
        for (usize i = 0; i < site.LabelCount; ++i)
        {
            if (findParameter(function, site.Labels[i]) == position)
            {
                return true;
            }
        }
        return false;
    }

    /// False when a value of type `argument` certainly cannot be passed for a parameter of type
    /// `parameter`. Untyped constants and unknown types stay possible; the checker decides exactly.
    [[nodiscard]] bool canPass(uint32 argument, uint32 parameter) const noexcept
    {
        const Array<language::SemanticType>& types = mAnalysis.Model.Types;
        if (argument == parameter || argument >= types.GetSize() || parameter >= types.GetSize())
        {
            return true;
        }
        const language::SemanticType& source = types[argument];
        const language::SemanticType& target = types[parameter];
        const bool isUntyped =
            source.Kind == language::TypeKind::UntypedInteger || source.Kind == language::TypeKind::UntypedFloat;
        const bool isInferredLength = source.Kind == language::TypeKind::Array &&
                                      target.Kind == language::TypeKind::Array && target.Count == 0 &&
                                      source.Element == target.Element;
        return isUntyped == true || isInferredLength == true || source.Kind == language::TypeKind::Error ||
               target.Kind == language::TypeKind::Error || target.Kind == language::TypeKind::TypeParameter;
    }

    /// Bind the arguments of `site` to `inoutOverload`: whether those written before and after the
    /// caret's can bind, by name or position and by type where the call was checked, and which
    /// parameter the caret's argument takes. For the overload the checker resolved, the checker's
    /// own binding of the caret's argument is used.
    void bindOverload(const CallSite& site, const CheckedCall& checked, Overload& inoutOverload) const noexcept
    {
        const language::SemanticModel& model = mAnalysis.Model;
        const language::Symbol& function = model.Symbols[inoutOverload.Symbol];
        const uint32 count = function.MemberCount;
        for (usize i = 0; i < site.LabelCount; ++i)
        {
            inoutOverload.IsViable = inoutOverload.IsViable == true && findParameter(function, site.Labels[i]) < count;
        }
        if (site.Label.empty() == false)
        {
            inoutOverload.ActiveParameter = findParameter(function, site.Label);
            inoutOverload.IsViable = inoutOverload.IsViable == true && inoutOverload.ActiveParameter < count;
        }
        else
        {
            // The author has not written this argument's name yet: explain the next parameter without one.
            uint32 position = site.IsArgumentWritten == true ? site.PositionalBefore : 0;
            while (position < count && isLabeled(site, function, position) == true)
            {
                ++position;
            }
            inoutOverload.ActiveParameter = position;
            inoutOverload.IsViable =
                inoutOverload.IsViable == true && (site.IsArgumentWritten == false || position < count);
        }
        if (checked.Node == language::NO_NODE)
        {
            return;
        }
        const Array<language::SyntaxNode>& nodes = mAnalysis.Tree.Nodes;
        uint32 positional = 0;
        uint32 index = 0;
        for (uint32 argument = nodes[nodes[checked.Node].FirstChild].NextSibling; argument != language::NO_NODE;
             argument = nodes[argument].NextSibling, ++index)
        {
            const bool isNamed = nodes[argument].Token != language::NO_TOKEN;
            const uint32 parameter =
                isNamed == true ? findParameter(function, spellToken(nodes[argument].Token)) : positional++;
            if (index == site.ArgumentsBefore)
            {
                // The caret's argument may be unfinished; the checker's binding names its parameter.
                if (inoutOverload.Symbol == checked.Resolved && argument < model.NodeParameters.GetSize() &&
                    model.NodeParameters[argument] != language::NO_SYMBOL)
                {
                    inoutOverload.ActiveParameter = model.NodeParameters[argument];
                }
                continue;
            }
            if (parameter >= count)
            {
                inoutOverload.IsViable = false;
                continue;
            }
            const uint32 value = nodes[argument].FirstChild;
            const uint32 type = value < model.NodeTypes.GetSize() ? model.NodeTypes[value] : language::NO_TYPE;
            const uint32 parameterType = model.Symbols[model.Members[function.FirstMember + parameter]].Type;
            inoutOverload.IsViable = inoutOverload.IsViable == true && canPass(type, parameterType) == true;
        }
        inoutOverload.IsViable = inoutOverload.IsViable == true || inoutOverload.Symbol == checked.Resolved;
    }

    /// Read the `///` comment of the declaration of `symbol`; empty for a declaration a macro wrote.
    void readSymbolDocumentation(uint32 symbol, Documentation& outDocumentation) const noexcept
    {
        ReadDocumentation({}, 0, outDocumentation);
        const uint32 declaration = mAnalysis.Model.Symbols[symbol].Declaration;
        if (declaration >= mAnalysis.Tree.Nodes.GetSize())
        {
            return;
        }
        const uint32 first = mAnalysis.Tree.Nodes[declaration].FirstToken;
        if (first >= mAnalysis.Preprocessed.Tokens.GetSize() ||
            mAnalysis.Preprocessed.Tokens[first].ExpansionIndex != language::NO_EXPANSION)
        {
            return;
        }
        const language::SourceLocation& location = mAnalysis.Preprocessed.Tokens[first].Location;
        ReadDocumentation(mAnalysis.Files.GetText(location.FileIndex), location.ByteOffset, outDocumentation);
    }

    /// The overload of the same name declared directly before `symbol`, with only whitespace (and
    /// the earlier declaration's `;`) between them, or NO_SYMBOL. Such a group of overloads shares
    /// the comment written above its first declaration.
    [[nodiscard]] uint32 findPrecedingOverload(uint32 symbol) const noexcept
    {
        const language::SemanticModel& model = mAnalysis.Model;
        const Array<language::Token>& tokens = mAnalysis.Preprocessed.Tokens;
        const Array<language::SyntaxNode>& nodes = mAnalysis.Tree.Nodes;
        const uint32 declaration = model.Symbols[symbol].Declaration;
        if (declaration >= nodes.GetSize() || nodes[declaration].FirstToken >= tokens.GetSize())
        {
            return language::NO_SYMBOL;
        }
        const language::Token& start = tokens[nodes[declaration].FirstToken];
        const std::string_view name = spellToken(model.Symbols[symbol].NameToken);
        const std::string_view text = mAnalysis.Files.GetText(start.Location.FileIndex);
        for (uint32 other = 0; other < model.Symbols.GetSize(); ++other)
        {
            const language::Symbol& candidate = model.Symbols[other];
            if (other == symbol || candidate.Kind != language::SymbolKind::Function ||
                candidate.Declaration >= nodes.GetSize() ||
                nodes[candidate.Declaration].LastToken >= tokens.GetSize() || spellToken(candidate.NameToken) != name)
            {
                continue;
            }
            const language::Token& end = tokens[nodes[candidate.Declaration].LastToken];
            const usize endOffset = usize{end.Location.ByteOffset} + end.SpellingSize;
            if (end.Location.FileIndex != start.Location.FileIndex || end.ExpansionIndex != language::NO_EXPANSION ||
                endOffset > start.Location.ByteOffset || start.ExpansionIndex != language::NO_EXPANSION)
            {
                continue;
            }
            std::string_view gap = text.substr(endOffset, start.Location.ByteOffset - endOffset);
            if (gap.starts_with(';') == true)
            {
                gap.remove_prefix(1);
            }
            if (IsBlank(gap) == true)
            {
                return other;
            }
        }
        return language::NO_SYMBOL;
    }

    /// The documentation of overload `symbol`: its own `///` comment, or that of the group of
    /// overloads it is written in.
    void readOverloadDocumentation(uint32 symbol, Documentation& outDocumentation) const noexcept
    {
        uint32 current = symbol;
        for (usize step = 0; step < MAX_DOCUMENTATION_STEPS && current != language::NO_SYMBOL; ++step)
        {
            readSymbolDocumentation(current, outDocumentation);
            if (outDocumentation.IsEmpty() == false)
            {
                return;
            }
            current = findPrecedingOverload(current);
        }
    }

    /// Write one SignatureInformation: the declaration as hover spells it, its documentation and
    /// its parameters, with `overload`'s active parameter.
    void writeSignature(parsing::JsonWriter& inoutWriter, const Overload& overload) noexcept
    {
        const language::SemanticModel& model = mAnalysis.Model;
        const language::Symbol& function = model.Symbols[overload.Symbol];
        Array<char> label;
        StaticArray<uint64, language::MAX_FUNCTION_PARAMETERS> starts{};
        StaticArray<uint64, language::MAX_FUNCTION_PARAMETERS> ends{};
        StaticArray<usize, language::MAX_FUNCTION_PARAMETERS> byteStarts{};
        StaticArray<usize, language::MAX_FUNCTION_PARAMETERS> byteEnds{};
        const uint32 count = function.MemberCount < language::MAX_FUNCTION_PARAMETERS
                                 ? function.MemberCount
                                 : language::MAX_FUNCTION_PARAMETERS;
        const language::TypeNameText returnType = formatDeclaredType(function);
        bool isOk = AppendText(returnType.GetView(), label) == true && AppendText(" ", label) == true &&
                    AppendText(spellToken(function.NameToken), label) == true && AppendText("(", label) == true;
        for (uint32 i = 0; i < count && isOk == true; ++i)
        {
            const uint32 parameterSymbol = model.Members[function.FirstMember + i];
            const language::Symbol& parameter = model.Symbols[parameterSymbol];
            const language::TypeNameText parameterType = formatDeclaredType(parameter);
            isOk = (i == 0 || AppendText(", ", label) == true);
            byteStarts[i] = label.GetSize();
            starts[i] = GetUtf16Length(GetView(label));
            isOk = isOk == true && AppendText(getDirectionQualifier(parameter.Direction), label) == true &&
                   AppendText(parameterType.GetView(), label) == true && AppendText(" ", label) == true &&
                   AppendText(spellToken(parameter.NameToken), label) == true;
            Array<char> initializer;
            if (isOk == true && getParameterInitializer(parameterSymbol, initializer) == true)
            {
                isOk = AppendText(" = ", label) == true && AppendText(GetView(initializer), label) == true;
            }
            byteEnds[i] = label.GetSize();
            ends[i] = GetUtf16Length(GetView(label));
        }
        isOk = isOk == true && AppendText(")", label) == true;
        Documentation documentation;
        readOverloadDocumentation(overload.Symbol, documentation);
        inoutWriter.Raw("{\"label\":");
        inoutWriter.String(GetView(label));
        if (documentation.GetSummary().empty() == false)
        {
            inoutWriter.Raw(",\"documentation\":");
            inoutWriter.String(documentation.GetSummary());
        }
        inoutWriter.Raw(",\"parameters\":[");
        for (uint32 i = 0; i < count && isOk == true; ++i)
        {
            inoutWriter.Raw(i == 0 ? "{\"label\":" : ",{\"label\":");
            if (mCanUseLabelOffsets == true)
            {
                inoutWriter.Raw("[");
                inoutWriter.Integer(starts[i]);
                inoutWriter.Raw(",");
                inoutWriter.Integer(ends[i]);
                inoutWriter.Raw("]");
            }
            else
            {
                inoutWriter.String(GetView(label).substr(byteStarts[i], byteEnds[i] - byteStarts[i]));
            }
            const uint32 parameterSymbol = model.Members[function.FirstMember + i];
            const language::Symbol& parameter = model.Symbols[parameterSymbol];
            const std::string_view parameterDocumentation = documentation.GetParameter(spellToken(parameter.NameToken));
            Line requirement;
            const bool hasRequirement = describeParameterRequirement(parameterSymbol, requirement);
            if (parameterDocumentation.empty() == false || hasRequirement == true)
            {
                Line combined;
                if (parameterDocumentation.empty() == false)
                {
                    combined.Append(parameterDocumentation);
                }
                if (hasRequirement == true)
                {
                    if (parameterDocumentation.empty() == false)
                    {
                        combined.Append("\n");
                    }
                    combined.Append(requirement.GetView());
                }
                inoutWriter.Raw(",\"documentation\":");
                inoutWriter.String(combined.GetView());
            }
            inoutWriter.Raw("}");
        }
        inoutWriter.Raw("],\"activeParameter\":");
        inoutWriter.Integer(overload.ActiveParameter);
        inoutWriter.Raw("}");
    }

    /// The overloads named like the call at `site`, declared before it, in declaration order: the
    /// viable ones when any is, otherwise all. Returns the count; `outActive` is the checker's
    /// resolved overload when it is listed, otherwise the first.
    [[nodiscard]] usize collectOverloads(const CallSite& site,
                                         StaticArray<Overload, MAX_SIGNATURES>& outOverloads,
                                         usize& outActive) const noexcept
    {
        const language::SemanticModel& model = mAnalysis.Model;
        CheckedCall checked{ .Node = findCall(site.CalleeOffset), .Resolved = language::NO_SYMBOL };
        const uint32 callee = findToken(site.CalleeOffset);
        uint32 owner = language::NO_SYMBOL;
        if (site.IsMethod == true)
        {
            if (checked.Node != language::NO_NODE && checked.Node < model.NodeCallKinds.GetSize() &&
                model.NodeCallKinds[checked.Node] == language::CallKind::Method)
            {
                checked.Resolved = getTemplate(model.NodeSymbols[checked.Node]);
                owner = checked.Resolved != language::NO_SYMBOL ? model.Symbols[checked.Resolved].Parent
                                                                : language::NO_SYMBOL;
            }
            else if (checked.Node != language::NO_NODE)
            {
                const uint32 member = mAnalysis.Tree.Nodes[checked.Node].FirstChild;
                const uint32 receiver =
                    member != language::NO_NODE ? mAnalysis.Tree.Nodes[member].FirstChild : language::NO_NODE;
                const uint32 type =
                    receiver < model.NodeTypes.GetSize() ? model.NodeTypes[receiver] : language::NO_TYPE;
                owner = type < model.Types.GetSize() ? model.Types[type].Symbol : language::NO_SYMBOL;
            }
            if (owner == language::NO_SYMBOL)
            {
                return 0;
            }
        }
        else if (checked.Node != language::NO_NODE && checked.Node < model.NodeCallKinds.GetSize() &&
                 model.NodeCallKinds[checked.Node] == language::CallKind::Function)
        {
            checked.Resolved = getTemplate(model.NodeSymbols[checked.Node]);
        }
        usize count = 0;
        bool hasViable = false;
        for (uint32 symbol = 0; symbol < model.Symbols.GetSize() && count < MAX_SIGNATURES; ++symbol)
        {
            const language::Symbol& declared = model.Symbols[symbol];
            // C order: a free function is visible after its declaration; a method belongs to its receiver type.
            const bool isVisible = site.IsMethod == true
                                       ? (declared.Parent == owner)
                                       : (declared.Parent == language::NO_SYMBOL &&
                                          (callee == language::NO_TOKEN || declared.NameToken < callee));
            const bool isCandidate = declared.Kind == language::SymbolKind::Function && isVisible == true &&
                                     declared.NameToken != language::NO_TOKEN &&
                                     spellToken(declared.NameToken) == site.Callee && getTemplate(symbol) == symbol;
            if (isCandidate == false)
            {
                continue;
            }
            Overload overload{ .Symbol = symbol, .ActiveParameter = 0, .IsViable = true };
            bindOverload(site, checked, overload);
            hasViable = hasViable == true || overload.IsViable == true;
            outOverloads[count] = overload;
            ++count;
        }
        usize kept = 0;
        outActive = 0;
        for (usize i = 0; i < count; ++i)
        {
            if (hasViable == true && outOverloads[i].IsViable == false)
            {
                continue;
            }
            outActive = outOverloads[i].Symbol == checked.Resolved ? kept : outActive;
            outOverloads[kept] = outOverloads[i];
            ++kept;
        }
        return kept;
    }

    /// When the document around the call at `site` has no model, analyze a private copy closed after
    /// the call's completed arguments, or with the function being edited emptied. Returns true when
    /// the last analysis is of such a copy, which the caller must retire.
    [[nodiscard]] bool analyzeUnfinishedCall(usize document, const CallSite& site) noexcept
    {
        if (mAnalysis.HasModel == true)
        {
            return false;
        }
        const std::string_view text = GetView(mDocuments[document].Text);
        Array<char> repaired;
        if (MakeClosedCallText(text, site, repaired) == true)
        {
            static_cast<void>(analyze(document, GetView(repaired)));
        }
        if (mAnalysis.HasModel == false && MakeEmptiedBodyText(text, site, repaired) == true)
        {
            static_cast<void>(analyze(document, GetView(repaired)));
        }
        return true;
    }

    /// Signature help: the overloads of the call around the caret, from the declarations the
    /// document loads. An unfinished call is checked in a private copy closed after its completed
    /// arguments, or with the function being edited emptied; published diagnostics keep the real text.
    void respondSignatureHelp(const Message& message) noexcept
    {
        const parsing::JsonValue parameters = message.Parameters;
        const usize document = getDocument(parameters);
        Position position;
        if (document == MAX_DOCUMENTS || readPosition(parameters.Get("position"), position) == false)
        {
            respondNull(message.Id);
            return;
        }
        const std::string_view text = GetView(mDocuments[document].Text);
        CallSite site;
        if (FindCallSite(text, GetOffset(text, position), site) == false || ensureFreshAnalysis(document) == false)
        {
            respondNull(message.Id);
            return;
        }
        const bool isPrivate = analyzeUnfinishedCall(document, site);
        StaticArray<Overload, MAX_SIGNATURES> overloads{};
        usize active = 0;
        const usize count = mAnalysis.HasModel == true ? collectOverloads(site, overloads, active) : 0;
        if (count == 0)
        {
            respondNull(message.Id);
        }
        else
        {
            parsing::JsonWriter writer = makeWriter();
            beginResponse(writer, message.Id);
            writer.Raw("{\"signatures\":[");
            for (usize i = 0; i < count; ++i)
            {
                writer.Raw(i == 0 ? "" : ",");
                writeSignature(writer, overloads[i]);
            }
            writer.Raw("],\"activeSignature\":");
            writer.Integer(active);
            writer.Raw(",\"activeParameter\":");
            writer.Integer(overloads[active].ActiveParameter);
            writer.Raw("}}");
            writeMessage(writer);
        }
        if (isPrivate == true)
        {
            mAnalysis.Document = MAX_DOCUMENTS;
        }
    }

    // ----- Code actions ---------------------------------------------------------------------------

    /// True unless the request's `context.only` excludes actions of `offered` kind.
    [[nodiscard]] static bool isKindRequested(parsing::JsonValue context, std::string_view offered) noexcept
    {
        const parsing::JsonValue only = context.Get("only");
        if (only.Array() == false)
        {
            return true;
        }
        for (usize i = 0; i < only.Count(); ++i)
        {
            std::string_view kind;
            // A kind includes the kinds below it, as `refactor` does `refactor.rewrite`; the empty kind
            // includes every kind.
            if (only.At(i).String(kind) == true && (kind.empty() == true || kind == offered ||
                                                    (offered.starts_with(kind) == true && offered[kind.size()] == '.')))
            {
                return true;
            }
        }
        return false;
    }

    /// The bytes the fix of `diagnostic` edits, or false when the fix cannot be offered as an edit of
    /// the analyzed document: it has no edits, or one targets another file or leaves the text.
    [[nodiscard]] static bool
    getFixSpan(const language::Diagnostic& diagnostic, std::string_view text, ByteSpan& outSpan) noexcept
    {
        const language::DiagnosticFix& fix = diagnostic.Fix;
        if (fix.EditCount == 0 || fix.EditCount > language::MAX_FIX_EDITS || diagnostic.Location.FileIndex != 0)
        {
            return false;
        }
        outSpan = ByteSpan{ .First = text.size(), .Last = 0 };
        for (usize i = 0; i < fix.EditCount; ++i)
        {
            const language::TextEdit& edit = fix.Edits[i];
            const usize end = usize{edit.ByteOffset} + edit.RemovedBytes;
            if (edit.FileIndex != 0 || end > text.size())
            {
                return false;
            }
            outSpan.First = edit.ByteOffset < outSpan.First ? edit.ByteOffset : outSpan.First;
            outSpan.Last = end > outSpan.Last ? end : outSpan.Last;
        }
        return true;
    }

    /// `text` with leading and trailing spaces and tabs removed.
    [[nodiscard]] static std::string_view trimSpaces(std::string_view text) noexcept
    {
        constexpr std::string_view SPACES = " \t";
        const usize first = text.find_first_not_of(SPACES);
        if (first == std::string_view::npos)
        {
            return {};
        }
        return text.substr(first, text.find_last_not_of(SPACES) - first + 1);
    }

    /// The bytes of `span` in `text` after the edits of `fix`, which all lie inside it.
    [[nodiscard]] static bool applyFix(const language::DiagnosticFix& fix,
                                       std::string_view text,
                                       const ByteSpan& span,
                                       Array<char>& outText) noexcept
    {
        outText.Clear();
        // Edits never overlap; visit them in offset order.
        StaticArray<usize, language::MAX_FIX_EDITS> order{};
        for (usize i = 0; i < fix.EditCount; ++i)
        {
            usize slot = i;
            while (slot > 0 && fix.Edits[order[slot - 1]].ByteOffset > fix.Edits[i].ByteOffset)
            {
                order[slot] = order[slot - 1];
                --slot;
            }
            order[slot] = i;
        }
        usize cursor = span.First;
        for (usize i = 0; i < fix.EditCount; ++i)
        {
            const language::TextEdit& edit = fix.Edits[order[i]];
            if (edit.ByteOffset < cursor ||
                AppendText(text.substr(cursor, edit.ByteOffset - cursor), outText) == false ||
                AppendText(edit.Inserted.GetView(), outText) == false)
            {
                return false;
            }
            cursor = usize{edit.ByteOffset} + edit.RemovedBytes;
        }
        return AppendText(text.substr(cursor, span.Last - cursor), outText) == true;
    }

    /// Extend `inoutSpan` to the `)` that closes each `(` it opens on the same line, so a title
    /// quotes a whole call such as `mul(a, b)`.
    static void closeParentheses(std::string_view text, ByteSpan& inoutSpan) noexcept
    {
        usize depth = 0;
        for (usize i = inoutSpan.First; i < inoutSpan.Last; ++i)
        {
            depth += text[i] == '(' ? 1 : 0;
            depth -= text[i] == ')' && depth > 0 ? 1 : 0;
        }
        while (depth > 0 && inoutSpan.Last < text.size() && text[inoutSpan.Last] != '\n')
        {
            depth += text[inoutSpan.Last] == '(' ? 1 : 0;
            depth -= text[inoutSpan.Last] == ')' ? 1 : 0;
            ++inoutSpan.Last;
        }
    }

    /// Write "Change `before` to `after`" for the repair of `span`; false when either spelling
    /// is too long or spans lines.
    [[nodiscard]] static bool describeChange(const language::DiagnosticFix& fix,
                                             std::string_view text,
                                             const ByteSpan& span,
                                             Line& outTitle) noexcept
    {
        Array<char> repaired;
        if (applyFix(fix, text, span, repaired) == false)
        {
            return false;
        }
        const std::string_view before = trimSpaces(text.substr(span.First, span.Last - span.First));
        const std::string_view after = trimSpaces(GetView(repaired));
        const bool isQuotable = before.size() <= MAX_TITLE_SPAN_BYTES && after.size() <= MAX_TITLE_SPAN_BYTES &&
                                before.find('\n') == std::string_view::npos &&
                                after.find('\n') == std::string_view::npos && after.empty() == false;
        if (isQuotable == false)
        {
            return false;
        }
        outTitle = Line{};
        outTitle.Append(before.empty() == true ? "Insert `" : "Change `");
        outTitle.Append(before.empty() == true ? after : before);
        if (before.empty() == false)
        {
            outTitle.Append("` to `");
            outTitle.Append(after);
        }
        outTitle.Append("`");
        return true;
    }

    /// True for the repair of `surface-visibility-origin`. It moves the ray's start, so unlike a
    /// spelling repair it is offered only as a versioned edit and asks for confirmation.
    [[nodiscard]] static bool isReceiverFix(const language::Diagnostic& diagnostic) noexcept
    {
        return diagnostic.Code == language::DiagnosticCode::SurfaceVisibilityOrigin && diagnostic.Fix.EditCount != 0;
    }

    /// The bytes a request must touch to be offered the fix of `diagnostic`: its place and repair.
    [[nodiscard]] static ByteSpan
    getActionSpan(const language::Diagnostic& diagnostic, std::string_view text, const ByteSpan& fixSpan) noexcept
    {
        const usize start = getDiagnosticStart(diagnostic);
        const usize end = getWordEnd(text, start);
        return ByteSpan
        {
            .First = start < fixSpan.First ? start : fixSpan.First,
            .Last = end > fixSpan.Last ? end : fixSpan.Last,
        };
    }

    /// True when the last analysis offers a receiver fix.
    [[nodiscard]] bool hasReceiverFix() const noexcept
    {
        if (mAnalysis.HasTree == false)
        {
            return false;
        }
        for (const language::Diagnostic& diagnostic : mAnalysis.Model.Diagnostics)
        {
            if (isReceiverFix(diagnostic) == true)
            {
                return true;
            }
        }
        return false;
    }

    /// Write the annotation of a receiver fix: what it changes, and that the user must confirm it.
    static void writeReceiverAnnotation(parsing::JsonWriter& inoutWriter,
                                        const language::Diagnostic& diagnostic,
                                        std::string_view text,
                                        const ByteSpan& fixSpan) noexcept
    {
        Line change;
        Line description;
        if (describeChange(diagnostic.Fix, text, getActionSpan(diagnostic, text, fixSpan), change) == true)
        {
            description.Append(change.GetView());
            description.Append(". ");
        }
        description.Append("The visibility ray then starts at the surface hit's offset point instead of the exact "
                           "position. Cancel to keep an explicit origin.");
        inoutWriter.Raw(",\"changeAnnotations\":{");
        inoutWriter.String(RECEIVER_FIX_ANNOTATION);
        inoutWriter.Raw(":{\"label\":");
        inoutWriter.String(RECEIVER_FIX_TITLE);
        inoutWriter.Raw(",\"needsConfirmation\":true,\"description\":");
        inoutWriter.String(description.GetView());
        inoutWriter.Raw("}}");
    }

    /// The title of the fix of `diagnostic`: the spelling it changes and what it becomes, quoted
    /// with the diagnostic's own token where they share a line.
    [[nodiscard]] static Line
    makeFixTitle(const language::Diagnostic& diagnostic, std::string_view text, const ByteSpan& fixSpan) noexcept
    {
        if (isReceiverFix(diagnostic) == true)
        {
            Line title;
            title.Append(RECEIVER_FIX_TITLE);
            return title;
        }
        const usize start = getDiagnosticStart(diagnostic);
        ByteSpan span
        {
            .First = start < fixSpan.First ? start : fixSpan.First,
            .Last = getWordEnd(text, start) > fixSpan.Last ? getWordEnd(text, start) : fixSpan.Last,
        };
        closeParentheses(text, span);
        Line title;
        if (describeChange(diagnostic.Fix, text, span, title) == true)
        {
            return title;
        }
        // The diagnostic lies apart from its repair, as a read is from its declaration.
        span = fixSpan;
        closeParentheses(text, span);
        if (describeChange(diagnostic.Fix, text, span, title) == true)
        {
            return title;
        }
        title = Line{};
        title.Append("Apply the suggested ");
        title.Append(language::GetDiagnosticCodeName(diagnostic.Code));
        title.Append(" repair");
        return title;
    }

    /// Write a quick fix for each diagnostic in `diagnostics` whose place or repair touches `range`.
    void writeCodeActions(parsing::JsonWriter& inoutWriter,
                          const Array<language::Diagnostic>& diagnostics,
                          const ByteSpan& range,
                          bool& inoutIsFirst) noexcept
    {
        const Document& document = mDocuments[mAnalysis.Document];
        const std::string_view text = GetView(document.Text);
        for (const language::Diagnostic& diagnostic : diagnostics)
        {
            ByteSpan fixSpan;
            if (getFixSpan(diagnostic, text, fixSpan) == false)
            {
                continue;
            }
            // Both ends are inclusive, so a caret just after the diagnostic's token still finds it.
            const ByteSpan span = getActionSpan(diagnostic, text, fixSpan);
            if (range.Last < span.First || span.Last < range.First)
            {
                continue;
            }
            // Without a version to compare, a client could apply this to text it has since changed.
            const bool isReceiver = isReceiverFix(diagnostic);
            if (isReceiver == true && (mCanVersionEdits == false || document.HasVersion == false))
            {
                continue;
            }
            const bool isAnnotated = isReceiver == true && mCanAnnotateEdits == true;
            const Line title = makeFixTitle(diagnostic, text, fixSpan);
            inoutWriter.Raw(inoutIsFirst == true ? "{\"title\":" : ",{\"title\":");
            inoutIsFirst = false;
            inoutWriter.String(title.GetView());
            inoutWriter.Raw(",\"kind\":");
            inoutWriter.String(QUICK_FIX_KIND);
            inoutWriter.Raw(",\"isPreferred\":true,\"diagnostics\":[");
            writeDiagnostic(inoutWriter, diagnostic);
            inoutWriter.Raw("],\"edit\":");
            if (mCanVersionEdits == true)
            {
                inoutWriter.Raw("{\"documentChanges\":[{\"textDocument\":{\"uri\":");
                inoutWriter.String(GetView(document.Uri));
                inoutWriter.Raw(",\"version\":");
                if (document.HasVersion == true)
                {
                    inoutWriter.Integer(document.Version);
                }
                else
                {
                    inoutWriter.Raw("null");
                }
                inoutWriter.Raw("},\"edits\":[");
            }
            else
            {
                inoutWriter.Raw("{\"changes\":{");
                inoutWriter.String(GetView(document.Uri));
                inoutWriter.Raw(":[");
            }
            for (usize i = 0; i < diagnostic.Fix.EditCount; ++i)
            {
                const language::TextEdit& edit = diagnostic.Fix.Edits[i];
                inoutWriter.Raw(i == 0 ? "{\"range\":" : ",{\"range\":");
                writeRange(inoutWriter, text, edit.ByteOffset, usize{edit.ByteOffset} + edit.RemovedBytes);
                inoutWriter.Raw(",\"newText\":");
                inoutWriter.String(edit.Inserted.GetView());
                if (isAnnotated == true)
                {
                    inoutWriter.Raw(",\"annotationId\":");
                    inoutWriter.String(RECEIVER_FIX_ANNOTATION);
                }
                inoutWriter.Raw("}");
            }
            // Close the edits, then the edit object and the action.
            inoutWriter.Raw(mCanVersionEdits == true ? "]}]" : "]}");
            if (isAnnotated == true)
            {
                writeReceiverAnnotation(inoutWriter, diagnostic, text, fixSpan);
            }
            inoutWriter.Raw("}}");
        }
    }

    /// Quick fixes for the diagnostics in the requested range, computed from a check of the text the
    /// server holds now and versioned with it. A document whose last change could not be applied
    /// gets none: its text is not the client's.
    void respondCodeActions(const Message& message) noexcept
    {
        const parsing::JsonValue parameters = message.Parameters;
        const parsing::JsonValue range = parameters.Get("range");
        const usize document = getDocument(parameters);
        Position start;
        Position end;
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, message.Id);
        writer.Raw("[");
        if (document != MAX_DOCUMENTS && mDocuments[document].IsTextCurrent == true &&
            readPosition(range.Get("start"), start) == true && readPosition(range.Get("end"), end) == true)
        {
            const std::string_view text = GetView(mDocuments[document].Text);
            const usize first = GetOffset(text, start);
            const usize last = GetOffset(text, end);
            const ByteSpan requested{ .First = first, .Last = last < first ? first : last };
            // The receiver fix depends on declarations in headers, which can change on disk after the
            // last check: prove it against the files as they are now. The published check decides, not
            // the last analysis, so headers caught halfway through a rewrite do not withdraw it for good.
            // An explicit request also reads the headers again before it plans a migration.
            const parsing::JsonValue context = parameters.Get("context");
            uint64 trigger = 0;
            const bool isAutomatic =
                context.Get("triggerKind").Integer(trigger) == true && trigger == TRIGGER_AUTOMATIC;
            const bool isFresh = mDocuments[document].HasReceiverFix == true || isAutomatic == false
                                     ? analyze(document)
                                     : ensureAnalysis(document);
            const bool isQuickFixRequested = isKindRequested(context, QUICK_FIX_KIND);
            bool isFirst = true;
            if (isFresh == true && isQuickFixRequested == true)
            {
                writeCodeActions(writer, mAnalysis.Preprocessed.Diagnostics, requested, isFirst);
                writeCodeActions(writer, mAnalysis.Tree.Diagnostics, requested, isFirst);
            }
            if (isFresh == true && isQuickFixRequested == true && mAnalysis.HasTree == true)
            {
                writeCodeActions(writer, mAnalysis.Model.Diagnostics, requested, isFirst);
            }
            if (isFresh == true && isKindRequested(context, getMigrationKind()) == true)
            {
                writeMigrationActions(writer, requested, isAutomatic, isFirst);
            }
        }
        writer.Raw("]}");
        writeMessage(writer);
    }

    // ----- Argument migration ---------------------------------------------------------------------

    /// Under the directional rule the migration repairs errors; before it, it rewrites valid code.
    [[nodiscard]] std::string_view getMigrationKind() const noexcept
    {
        return mOptions.Arguments == language::ArgumentRule::Directional ? QUICK_FIX_KIND : REWRITE_KIND;
    }

    /// The migration of the analyzed document, planned once per analysis; null when out of memory.
    /// The Editor sees one program, so parameters of header functions keep their names.
    [[nodiscard]] const language::MigrationPlan* getPlan(bool shouldRename) noexcept
    {
        CachedPlan& cached = shouldRename == true ? mRenamePlan : mBindingPlan;
        if (cached.IsCurrent == false)
        {
            Array<language::SourceOwner> owners;
            if (CollectOwners(mAnalysis.Files, mOptions.IncludeDirectories, owners) == false)
            {
                return nullptr;
            }
            // An action edits the open document only, so a rename that a header would have to follow is withheld.
            for (usize i = 1; i < owners.GetSize(); ++i)
            {
                owners[i] = owners[i] == language::SourceOwner::Author ? language::SourceOwner::External : owners[i];
            }
            language::MigrationOptions options;
            options.ShouldRenameParameters = shouldRename;
            options.AreHeaderCallersKnown = false;
            options.Owners = BorrowedView<const language::SourceOwner>(owners.GetData(), owners.GetSize());
            if (language::PlanArgumentMigration(BorrowedView<const language::PreprocessRequest>(&mAnalysis.Request, 1),
                                                options,
                                                cached.Plan) != language::Status::Ready)
            {
                return nullptr;
            }
            cached.IsCurrent = true;
        }
        return &cached.Plan;
    }

    /// The bytes of `call` from its function's name to its closing parenthesis, or false as for getNodeSpan.
    [[nodiscard]] bool getCallSpan(uint32 call, ByteSpan& outSpan) const noexcept
    {
        ByteSpan arguments;
        ByteSpan callee;
        const uint32 function = mAnalysis.Tree.Nodes[call].FirstChild;
        if (function == language::NO_NODE || getNodeSpan(call, arguments) == false ||
            getNodeSpan(function, callee) == false)
        {
            return false;
        }
        outSpan = { .First = callee.First < arguments.First ? callee.First : arguments.First, .Last = arguments.Last };
        return true;
    }

    /// The innermost call around `range` that has a writable parameter and an argument written
    /// positionally or with an `out` or `inout` mark. `outCallee` receives the place of the function's name.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the call, then the name in it.
    [[nodiscard]] bool findLegacyCall(const ByteSpan& range, ByteSpan& outCall, ByteSpan& outCallee) const noexcept
    {
        language::ParameterBindings bindings;
        if (mAnalysis.HasModel == false || language::CollectParameterBindings(mAnalysis.Request,
                                                                              mAnalysis.Preprocessed,
                                                                              mAnalysis.Tree,
                                                                              mAnalysis.Model,
                                                                              bindings) != language::Status::Ready)
        {
            return false;
        }
        bool isFound = false;
        for (usize first = 0; first < bindings.Arguments.GetSize();)
        {
            const uint32 call = bindings.Arguments[first].Call;
            bool isWriting = false;
            bool isLegacy = false;
            usize last = first;
            for (; last < bindings.Arguments.GetSize() && bindings.Arguments[last].Call == call; ++last)
            {
                const language::ResolvedArgument& argument = bindings.Arguments[last];
                isWriting = isWriting == true || argument.Direction == language::ParameterDirection::Out ||
                            argument.Direction == language::ParameterDirection::Inout;
                isLegacy = isLegacy == true || argument.Binding == language::ArgumentBinding::Positional ||
                           argument.Mark.Bytes != 0 ||
                           spellToken(mAnalysis.Tree.Nodes[argument.Argument].Token) != argument.Name;
            }
            ByteSpan span;
            if (isWriting == true && isLegacy == true && getCallSpan(call, span) == true && span.First <= range.First &&
                range.Last <= span.Last && (isFound == false || span.Last - span.First < outCall.Last - outCall.First))
            {
                outCall = span;
                const uint32 name = mAnalysis.Tree.Nodes[mAnalysis.Tree.Nodes[call].FirstChild].Token;
                const usize place = mAnalysis.Preprocessed.Tokens[name].Location.ByteOffset;
                outCallee = { .First = place, .Last = place };
                isFound = true;
            }
            first = last;
        }
        return isFound;
    }

    /// True when `range` touches the declaration of a parameter that keeps a direction prefix.
    [[nodiscard]] bool touchesPrefixedParameter(const ByteSpan& range) const noexcept
    {
        for (uint32 node = 0; mAnalysis.HasModel == true && node < mAnalysis.Tree.Nodes.GetSize(); ++node)
        {
            const language::SyntaxNode& syntax = mAnalysis.Tree.Nodes[node];
            ByteSpan span;
            if (syntax.Kind != language::SyntaxKind::Parameter || getNodeSpan(node, span) == false ||
                range.Last < span.First || span.Last < range.First)
            {
                continue;
            }
            const std::string_view name = spellToken(syntax.Token);
            constexpr std::string_view OUT_PREFIX = "out";
            constexpr std::string_view INOUT_PREFIX = "inout";
            const usize prefix = name.starts_with(INOUT_PREFIX) == true ? INOUT_PREFIX.size()
                                 : name.starts_with(OUT_PREFIX) == true ? OUT_PREFIX.size()
                                                                        : 0;
            if (prefix != 0 && prefix < name.size() && name[prefix] >= 'A' && name[prefix] <= 'Z')
            {
                return true;
            }
        }
        return false;
    }

    /// Write one migration action for the edits of `plan` in `span` of the analyzed document; nothing
    /// when there are none. `isPreviewed` asks the user to confirm the edits first.
    void writeMigrationAction(parsing::JsonWriter& inoutWriter,
                              std::string_view title,
                              const language::MigrationPlan& plan,
                              const ByteSpan& span,
                              std::string_view descriptionOrEmpty,
                              bool& inoutIsFirst) noexcept
    {
        const Document& document = mDocuments[mAnalysis.Document];
        const std::string_view text = GetView(document.Text);
        const bool isPreviewed = descriptionOrEmpty.empty() == false && mCanAnnotateEdits == true;
        bool hasEdit = false;
        for (const language::MigrationEdit& planned : plan.Edits)
        {
            const language::TextEdit& edit = planned.Edit;
            const usize end = usize{edit.ByteOffset} + edit.RemovedBytes;
            if (edit.FileIndex != 0 || edit.ByteOffset < span.First || end > span.Last || end > text.size())
            {
                continue;
            }
            if (hasEdit == false)
            {
                inoutWriter.Raw(inoutIsFirst == true ? "{\"title\":" : ",{\"title\":");
                inoutIsFirst = false;
                inoutWriter.String(title);
                inoutWriter.Raw(",\"kind\":");
                inoutWriter.String(getMigrationKind());
                inoutWriter.Raw(",\"edit\":{\"documentChanges\":[{\"textDocument\":{\"uri\":");
                inoutWriter.String(GetView(document.Uri));
                inoutWriter.Raw(",\"version\":");
                inoutWriter.Integer(document.Version);
                inoutWriter.Raw("},\"edits\":[");
            }
            inoutWriter.Raw(hasEdit == false ? "{\"range\":" : ",{\"range\":");
            hasEdit = true;
            writeRange(inoutWriter, text, edit.ByteOffset, end);
            inoutWriter.Raw(",\"newText\":");
            inoutWriter.String(edit.Inserted.GetView());
            if (isPreviewed == true)
            {
                inoutWriter.Raw(",\"annotationId\":");
                inoutWriter.String(MIGRATION_ANNOTATION);
            }
            inoutWriter.Raw("}");
        }
        if (hasEdit == false)
        {
            return;
        }
        inoutWriter.Raw("]}]");
        if (isPreviewed == true)
        {
            inoutWriter.Raw(",\"changeAnnotations\":{");
            inoutWriter.String(MIGRATION_ANNOTATION);
            inoutWriter.Raw(":{\"label\":");
            inoutWriter.String(title);
            inoutWriter.Raw(",\"needsConfirmation\":true,\"description\":");
            inoutWriter.String(descriptionOrEmpty);
            inoutWriter.Raw("}}");
        }
        inoutWriter.Raw("}}");
    }

    /// Write why the migration leaves the text at `span` alone, as an action the client shows disabled.
    void writeBlockedMigration(parsing::JsonWriter& inoutWriter,
                               const language::MigrationPlan& plan,
                               const ByteSpan& span,
                               std::string_view title,
                               bool& inoutIsFirst) noexcept
    {
        for (const language::MigrationNote& note : plan.Notes)
        {
            // A program with errors has no plan at all.
            const bool isHere = note.Location.FileIndex == 0 && span.First <= note.Location.ByteOffset &&
                                note.Location.ByteOffset <= span.Last;
            if (mCanDisableActions == false ||
                (isHere == false && note.Issue != language::MigrationIssue::ProgramErrors))
            {
                continue;
            }
            inoutWriter.Raw(inoutIsFirst == true ? "{\"title\":" : ",{\"title\":");
            inoutIsFirst = false;
            inoutWriter.String(title);
            inoutWriter.Raw(",\"kind\":");
            inoutWriter.String(getMigrationKind());
            inoutWriter.Raw(",\"disabled\":{\"reason\":");
            inoutWriter.String(note.Message.GetView());
            inoutWriter.Raw("}}");
            return;
        }
    }

    [[nodiscard]] static bool
    hasEditIn(const language::MigrationPlan& plan, const ByteSpan& span, language::MigrationEditKind kind) noexcept
    {
        for (const language::MigrationEdit& planned : plan.Edits)
        {
            if (planned.Kind == kind && planned.Edit.FileIndex == 0 && planned.Edit.ByteOffset >= span.First &&
                planned.Edit.ByteOffset <= span.Last)
            {
                return true;
            }
        }
        return false;
    }

    /// True when the migration left something at `span` of the analyzed document alone.
    [[nodiscard]] static bool hasNoteIn(const language::MigrationPlan& plan, const ByteSpan& span) noexcept
    {
        for (const language::MigrationNote& note : plan.Notes)
        {
            if (note.Issue != language::MigrationIssue::ProgramErrors && note.Location.FileIndex == 0 &&
                span.First <= note.Location.ByteOffset && note.Location.ByteOffset <= span.Last)
            {
                return true;
            }
        }
        return false;
    }

    /// Offer the argument migration of the call and the parameters `range` touches, and of the whole
    /// file on an explicit request. Edits are versioned and stay in the analyzed document; a place the
    /// migration leaves alone gets a disabled action with the reason and the manual fix.
    void writeMigrationActions(parsing::JsonWriter& inoutWriter,
                               const ByteSpan& range,
                               bool isAutomatic,
                               bool& inoutIsFirst) noexcept
    {
        const Document& document = mDocuments[mAnalysis.Document];
        // Without a version to compare, a client could apply these to text it has since changed.
        if (mAnalysis.HasModel == false || mCanVersionEdits == false || document.HasVersion == false)
        {
            return;
        }
        const ByteSpan whole{ .First = 0, .Last = document.Text.GetSize() };
        ByteSpan call;
        ByteSpan callee;
        const bool isAtCall = findLegacyCall(range, call, callee);
        const language::MigrationPlan* bindingsOrNull =
            isAtCall == true || isAutomatic == false ? getPlan(false) : nullptr;
        if (bindingsOrNull != nullptr && isAtCall == true)
        {
            if (hasNoteIn(*bindingsOrNull, callee) == true)
            {
                // Only calls nested in this one can be rewritten.
                writeBlockedMigration(inoutWriter, *bindingsOrNull, callee, MIGRATE_CALL_TITLE, inoutIsFirst);
            }
            else if (hasEditIn(*bindingsOrNull, call, language::MigrationEditKind::ArgumentBinding) == true)
            {
                writeMigrationAction(inoutWriter, MIGRATE_CALL_TITLE, *bindingsOrNull, call, {}, inoutIsFirst);
            }
            else
            {
                writeBlockedMigration(inoutWriter, *bindingsOrNull, call, MIGRATE_CALL_TITLE, inoutIsFirst);
            }
        }
        if (bindingsOrNull != nullptr && isAutomatic == false)
        {
            writeMigrationAction(inoutWriter,
                                 MIGRATE_FILE_TITLE,
                                 *bindingsOrNull,
                                 whole,
                                 "Names every argument of each call with an out or inout parameter and writes =, => or "
                                 "<=> from the declared direction. Expressions, their order and comments stay.",
                                 inoutIsFirst);
        }
        // The compatible rule's strict style still requires the prefixes.
        const bool isAtParameter =
            mOptions.Arguments == language::ArgumentRule::Directional && touchesPrefixedParameter(range) == true;
        if (isAtParameter == false)
        {
            return;
        }
        const language::MigrationPlan* renamesOrNull = getPlan(true);
        if (renamesOrNull == nullptr)
        {
            return;
        }
        if (hasEditIn(*renamesOrNull, whole, language::MigrationEditKind::ParameterName) == true)
        {
            writeMigrationAction(inoutWriter,
                                 RENAME_PARAMETERS_TITLE,
                                 *renamesOrNull,
                                 whole,
                                 "Renames each parameter with its uses in the function body and its callers' labels, "
                                 "and writes the callers' arguments with direction operators. Callers' variables keep "
                                 "their names.",
                                 inoutIsFirst);
        }
        else
        {
            const ByteSpan here{ .First = getLineStart(range.First), .Last = getLineEnd(range.Last) };
            writeBlockedMigration(inoutWriter, *renamesOrNull, here, RENAME_PARAMETERS_TITLE, inoutIsFirst);
        }
    }

    [[nodiscard]] usize getLineStart(usize offset) const noexcept
    {
        const std::string_view text = GetView(mDocuments[mAnalysis.Document].Text);
        const usize newline = offset == 0 ? std::string_view::npos : text.rfind('\n', offset - 1);
        return newline == std::string_view::npos ? 0 : newline + 1;
    }

    [[nodiscard]] usize getLineEnd(usize offset) const noexcept
    {
        const std::string_view text = GetView(mDocuments[mAnalysis.Document].Text);
        const usize newline = text.find('\n', offset);
        return newline == std::string_view::npos ? text.size() : newline;
    }

    // ----- Semantic tokens ------------------------------------------------------------------------

    [[nodiscard]] static uint64 getDirectionModifier(language::ParameterDirection direction) noexcept
    {
        return direction == language::ParameterDirection::Out     ? MODIFIER_OUT
               : direction == language::ParameterDirection::Inout ? MODIFIER_INOUT
                                                                  : MODIFIER_IN;
    }

    [[nodiscard]] static bool
    addToken(const language::SourceSpan& span, uint64 modifiers, Array<SemanticToken>& inoutTokens) noexcept
    {
        // Text a macro wrote has no place of its own in the document.
        if (span.Location.FileIndex != 0 || span.IsEditable == false || span.Bytes == 0)
        {
            return true;
        }
        return inoutTokens.TryAdd(SemanticToken
        {
            .Offset = span.Location.ByteOffset,
            .Bytes = span.Bytes,
            .Modifiers = modifiers,
        }) == true;
    }

    /// The parameters the analyzed document names, in text order: declarations and uses with the
    /// parameter's direction, and argument labels, which belong to the called function.
    [[nodiscard]] bool collectSemanticTokens(Array<SemanticToken>& outTokens) const noexcept
    {
        language::ParameterBindings bindings;
        if (mAnalysis.HasModel == false || language::CollectParameterBindings(mAnalysis.Request,
                                                                              mAnalysis.Preprocessed,
                                                                              mAnalysis.Tree,
                                                                              mAnalysis.Model,
                                                                              bindings) != language::Status::Ready)
        {
            return false;
        }
        for (const language::ParameterOccurrence& occurrence : bindings.Occurrences)
        {
            const uint64 modifiers =
                getDirectionModifier(mAnalysis.Model.Symbols[occurrence.Parameter].Direction) |
                (occurrence.Use == language::ParameterUse::Declaration ? MODIFIER_DECLARATION : uint64{0});
            // Labels come from the arguments, which include those of built-in functions.
            if (occurrence.Use != language::ParameterUse::Label &&
                addToken(occurrence.Name, modifiers, outTokens) == false)
            {
                return false;
            }
        }
        for (const language::ResolvedArgument& argument : bindings.Arguments)
        {
            if (addToken(argument.Label, getDirectionModifier(argument.Direction) | MODIFIER_LABEL, outTokens) == false)
            {
                return false;
            }
        }
        Array<SemanticToken> scratch;
        return outTokens.IsEmpty() == true ||
               (scratch.TryAddRange(outTokens.AsView()) == true &&
                StableSort(outTokens.GetData(),
                           scratch.GetData(),
                           outTokens.GetSize(),
                           [](const SemanticToken& left, const SemanticToken& right) noexcept {
                               return left.Offset < right.Offset;
                           }) == true);
    }

    /// Semantic tokens of the document's parameters, or none when it does not check far enough to
    /// resolve names; the client then shows its syntax colors.
    void respondSemanticTokens(const Message& message) noexcept
    {
        const usize document = getDocument(message.Parameters);
        Array<SemanticToken> tokens;
        const bool isResolved = document != MAX_DOCUMENTS && mDocuments[document].IsTextCurrent == true &&
                                ensureFreshAnalysis(document) == true && collectSemanticTokens(tokens) == true;
        parsing::JsonWriter writer = makeWriter();
        beginResponse(writer, message.Id);
        writer.Raw("{\"data\":[");
        const std::string_view text =
            document != MAX_DOCUMENTS ? GetView(mDocuments[document].Text) : std::string_view{};
        Position previous;
        Position position;
        usize offset = 0;
        bool isFirst = true;
        for (usize i = 0; isResolved == true && i < tokens.GetSize(); ++i)
        {
            const SemanticToken& token = tokens[i];
            // Tokens never overlap; a repeated place keeps its first token.
            if (token.Offset < offset || token.Offset + token.Bytes > text.size())
            {
                continue;
            }
            position = AdvancePosition(text.substr(offset, token.Offset - offset), position);
            writer.Raw(isFirst == true ? "" : ",");
            isFirst = false;
            writer.Integer(position.Line - previous.Line);
            writer.Raw(",");
            writer.Integer(position.Line == previous.Line ? position.Character - previous.Character
                                                          : position.Character);
            writer.Raw(",");
            writer.Integer(GetUtf16Length(text.substr(token.Offset, token.Bytes)));
            // The legend's only type.
            writer.Raw(",0,");
            writer.Integer(token.Modifiers);
            previous = position;
            position = AdvancePosition(text.substr(token.Offset, token.Bytes), position);
            offset = token.Offset + token.Bytes;
        }
        writer.Raw("]}}");
        writeMessage(writer);
    }

    const LanguageServiceOptions mOptions;
    MessageSink& mSink;
    filesystem::Directory mRoot;
    language::FormatStyle mFormatStyle;
    Array<char> mRootPath;
    bool mHasRoot = false;
    bool mHasShutDown = false;
    bool mHasExited = false;
    /// The client applies `documentChanges`, whose versions guard against stale edits.
    bool mCanVersionEdits = false;
    /// The client asks the user to confirm edits whose annotation needs it.
    bool mCanAnnotateEdits = false;
    /// The client shows an action it cannot run with the reason.
    bool mCanDisableActions = false;
    /// The client reads parameter labels as offsets into the signature label.
    bool mCanUseLabelOffsets = false;
    Array<uint8> mOutput;
    Array<Document> mDocuments;
    Analysis mAnalysis;
    /// Migrations of the last analysis, without and with parameter renames.
    CachedPlan mBindingPlan;
    CachedPlan mRenamePlan;
};
} // namespace

UniquePtr<LanguageService> CreateLanguageService(const LanguageServiceOptions& options, MessageSink& inoutSink) noexcept
{
    LuslLanguageService* service = new (std::nothrow) LuslLanguageService(options, inoutSink);
    if (service == nullptr)
    {
        return nullptr;
    }
    UniquePtr<LuslLanguageService> owner(service);
    if (owner->Initialize() == false)
    {
        return nullptr;
    }
    return owner;
}
} // namespace ludus::tools::luslc
