#include "internal/crash_diagnostics.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/fatal_packet.hpp>
#include <ludus/foundation/logging/breadcrumb_storage.hpp>
#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/level.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <bit>
#include <string_view>

namespace ludus::editor::crash_diagnostics
{
namespace
{
using foundation::BorrowedView;
using SiteText = foundation::StaticString<MAX_SITE_TEXT_BYTES>;
using MessageText = foundation::StaticString<MAX_MESSAGE_BYTES>;

constexpr uint64 MICROSECONDS_PER_MILLISECOND = 1000u;
constexpr uint64 NANOSECONDS_PER_MILLISECOND = 1000000u;
constexpr uint64 DECIMAL_BASE = 10u;
constexpr usize MAX_DECIMAL_DIGITS = 19u;
constexpr usize MAX_JSON_DEPTH = 8u;
constexpr uint8 ASCII_DELETE = 0x7Fu;
constexpr uint8 ASCII_SPACE = 0x20u;
constexpr uint8 UTF8_CONTINUATION_MASK = 0xC0u;
constexpr uint8 UTF8_CONTINUATION_TAG = 0x80u;
constexpr uint8 UTF8_TWO_BYTE_MINIMUM = 0xC2u;
constexpr uint8 UTF8_THREE_BYTE_LEAD = 0xE0u;
constexpr uint8 UTF8_FOUR_BYTE_LEAD = 0xF0u;
constexpr uint8 UTF8_LEAD_LIMIT = 0xF5u;
constexpr uint8 UTF8_E0_SECOND_MINIMUM = 0xA0u;
constexpr uint8 UTF8_ED_SECOND_LIMIT = 0xA0u;
constexpr uint8 UTF8_F0_SECOND_MINIMUM = 0x90u;
constexpr uint8 UTF8_F4_SECOND_LIMIT = 0x90u;
constexpr uint8 UTF8_SURROGATE_LEAD = 0xEDu;
constexpr uint8 UTF8_LAST_LEAD = 0xF4u;
constexpr usize UTF8_TWO_BYTES = 2u;
constexpr usize UTF8_THREE_BYTES = 3u;
constexpr usize UTF8_FOUR_BYTES = 4u;
constexpr uint64 MAX_LINE_NUMBER = 0xFFFFFFFFu;
constexpr std::string_view REPLACEMENT_CHARACTER = "\xEF\xBF\xBD";
constexpr std::string_view REPORT_TRUNCATION_MARKER = " [truncated]";

// Locator field offsets. Text fields are a uint8 length followed by MAX_IDENTITY_BYTES bytes.
constexpr usize LOCATOR_MAGIC_OFFSET = 0u;
constexpr usize LOCATOR_VERSION_OFFSET = 4u;
constexpr usize LOCATOR_FATAL_ADDRESS_OFFSET = 8u;
constexpr usize LOCATOR_FATAL_SIZE_OFFSET = 16u;
constexpr usize LOCATOR_BREADCRUMB_ADDRESS_OFFSET = 24u;
constexpr usize LOCATOR_BREADCRUMB_SIZE_OFFSET = 32u;
constexpr usize LOCATOR_START_TICKS_OFFSET = 40u;
constexpr usize LOCATOR_START_UNIX_OFFSET = 48u;
constexpr usize LOCATOR_FLAGS_OFFSET = 56u;
constexpr usize LOCATOR_COMPONENT_OFFSET = 60u;
constexpr usize LOCATOR_TEXT_FIELD_SIZE = 1u + MAX_IDENTITY_BYTES;
constexpr usize LOCATOR_REVISION_OFFSET = LOCATOR_COMPONENT_OFFSET + LOCATOR_TEXT_FIELD_SIZE;
constexpr usize LOCATOR_FLAVOR_OFFSET = LOCATOR_REVISION_OFFSET + LOCATOR_TEXT_FIELD_SIZE;
constexpr uint32 LOCATOR_SOURCE_MODIFIED_FLAG = 1u;
static_assert(LOCATOR_FLAVOR_OFFSET + LOCATOR_TEXT_FIELD_SIZE <= LOCATOR_SIZE);
constexpr usize ONE_BYTE_LENGTH_LIMIT = 256u;
static_assert(MAX_IDENTITY_BYTES < ONE_BYTE_LENGTH_LIMIT, "identity lengths are encoded in one byte");

// Allowlisted operation identifiers: the Editor tool protocol's ToolOperationName values.
constexpr usize OPERATION_COUNT = 17u;
constexpr foundation::StaticArray<std::string_view, OPERATION_COUNT> OPERATIONS{
    "configure",
    "build",
    "build_debug",
    "play_world",
    "build_run",
    "project_migrate",
    "project_check",
    "project_setup",
    "project_create",
    "release_init",
    "package",
    "build_generation",
    "build_render_callbacks",
    "cook_scripts",
    "inspect_setup",
    "project_platforms",
    "project_ci_pin",
};

constexpr usize PHASE_COUNT = 5u;
constexpr foundation::StaticArray<std::string_view, PHASE_COUNT> PHASES{
    "started",
    "progress",
    "finished",
    "failed",
    "cancelled",
};

// Log categories whose names may appear in a report. Unknown categories are reported as "other".
constexpr usize CATEGORY_COUNT = 17u;
constexpr foundation::StaticArray<std::string_view, CATEGORY_COUNT> CATEGORIES{
    "Audio",
    "Configuration",
    "Core",
    "Editor",
    "Editor.Layout",
    "Editor.Operation",
    "Editor.RenderGraphTemplates",
    "Editor.StartupSound",
    "FirstPersonPlayer",
    "GameHost",
    "Input",
    "Platform",
    "RHI",
    "RHI-Web",
    "RHI-WebGL2",
    "RHI-WebGPU",
    "ViewportInput",
};

constexpr usize ASSERTION_KIND_COUNT = 4u;
constexpr foundation::StaticArray<std::string_view, ASSERTION_KIND_COUNT> ASSERTION_KINDS{"ASSERT",
                                                                                          "REQUIRE",
                                                                                          "CHECK",
                                                                                          "FATAL"};

std::string_view ViewBytes(BorrowedView<const uint8> bytes, usize offset, usize size) noexcept
{
    return {reinterpret_cast<const char*>(bytes.GetDataOrNull()) + offset, size};
}

template <typename ValueType>
bool ReadField(BorrowedView<const uint8> bytes, usize offset, ValueType& outValue) noexcept
{
    if (bytes.IsValid() == false || offset > bytes.GetSize() || bytes.GetSize() - offset < sizeof(ValueType))
    {
        return false;
    }
    return foundation::TryReadLittleEndian(BorrowedView<const uint8>(bytes.GetDataOrNull() + offset, sizeof(ValueType)),
                                           outValue);
}

template <typename ValueType>
void WriteField(LocatorBytes& outBytes, usize offset, ValueType value) noexcept
{
    (void)foundation::TryWriteLittleEndian(value, BorrowedView<uint8>(outBytes.GetData() + offset, sizeof(ValueType)));
}

void WriteText(LocatorBytes& outBytes, usize offset, std::string_view text) noexcept
{
    const usize size = text.size() < MAX_IDENTITY_BYTES ? text.size() : MAX_IDENTITY_BYTES;
    outBytes[offset] = static_cast<uint8>(size);
    for (usize i = 0; i < size; ++i)
    {
        outBytes[offset + 1 + i] = static_cast<uint8>(text[i]);
    }
}

bool ReadText(BorrowedView<const uint8> bytes, usize offset, IdentityText& outText) noexcept
{
    const usize size = bytes[offset];
    if (size > MAX_IDENTITY_BYTES)
    {
        return false;
    }
    return outText.TryAssign(ViewBytes(bytes, offset + 1, size)) == foundation::StringStatus::Ok;
}

bool IsSpace(char character) noexcept
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r';
}

bool IsDigit(char character) noexcept
{
    return character >= '0' && character <= '9';
}

bool IsIdentifierCharacter(char character) noexcept
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || IsDigit(character) ||
           character == '_' || character == '.' || character == '-' || character == '+';
}

bool ParseDecimal(std::string_view text, uint64& outValue) noexcept
{
    if (text.empty() == true || text.size() > MAX_DECIMAL_DIGITS)
    {
        return false;
    }
    uint64 value = 0;
    for (const char character : text)
    {
        if (IsDigit(character) == false)
        {
            return false;
        }
        value = value * DECIMAL_BASE + static_cast<uint64>(character - '0');
    }
    outValue = value;
    return true;
}

// Read the run after `key` up to the next space (or the end of `line`).
std::string_view ReadToken(std::string_view line, std::string_view key) noexcept
{
    const usize start = line.find(key);
    if (start == std::string_view::npos)
    {
        return {};
    }
    const std::string_view rest = line.substr(start + key.size());
    const usize end = rest.find(' ');
    return end == std::string_view::npos ? rest : rest.substr(0, end);
}

std::string_view FindAllowlisted(std::string_view value, BorrowedView<const std::string_view> allowlist) noexcept
{
    for (const std::string_view& candidate : allowlist)
    {
        if (candidate == value)
        {
            return candidate;
        }
    }
    return {};
}

// Parse the minimal site line: [LUDUS:KIND] thread=N site=FILE:LINE expression=EXPR
bool ParseSiteLine(std::string_view line, AssertionRecord& inoutRecord) noexcept
{
    constexpr std::string_view KIND_PREFIX = "[LUDUS:";
    constexpr std::string_view SITE_KEY = " site=";
    constexpr std::string_view EXPRESSION_KEY = " expression=";
    if (line.starts_with(KIND_PREFIX) == false)
    {
        return false;
    }
    const usize kindEnd = line.find(']');
    const usize site = line.find(SITE_KEY);
    const usize expression = line.find(EXPRESSION_KEY);
    if (kindEnd == std::string_view::npos || site == std::string_view::npos || expression == std::string_view::npos ||
        expression < site)
    {
        return false;
    }
    const std::string_view location = line.substr(site + SITE_KEY.size(), expression - site - SITE_KEY.size());
    const usize colon = location.rfind(':');
    uint64 lineNumber = 0;
    uint64 thread = 0;
    if (colon == std::string_view::npos || ParseDecimal(location.substr(colon + 1), lineNumber) == false ||
        lineNumber > MAX_LINE_NUMBER || ParseDecimal(ReadToken(line, " thread="), thread) == false)
    {
        return false;
    }
    inoutRecord.Kind = line.substr(KIND_PREFIX.size(), kindEnd - KIND_PREFIX.size());
    inoutRecord.Thread = thread;
    inoutRecord.File = location.substr(0, colon);
    inoutRecord.Line = static_cast<uint32>(lineNumber);
    inoutRecord.Expression = line.substr(expression + EXPRESSION_KEY.size());
    return true;
}

// Remove the writer's trailing newline and truncation marker.
std::string_view TrimReport(std::string_view text, bool& outIsTruncated) noexcept
{
    while (text.empty() == false && (text.back() == '\n' || text.back() == '\0'))
    {
        text.remove_suffix(1);
    }
    outIsTruncated = text.ends_with(REPORT_TRUNCATION_MARKER);
    if (outIsTruncated == true)
    {
        text.remove_suffix(REPORT_TRUNCATION_MARKER.size());
    }
    return text;
}

bool ParseCompleteReport(std::string_view text, AssertionRecord& inoutRecord) noexcept
{
    constexpr std::string_view HEADER = "[LUDUS assertion report v1] ";
    constexpr std::string_view FUNCTION_KEY = "function=";
    constexpr std::string_view MESSAGE_KEY = "\nmessage=";
    bool isTruncated = false;
    text = TrimReport(text, isTruncated);
    const usize headerEnd = text.find('\n');
    if (text.starts_with(HEADER) == false || headerEnd == std::string_view::npos)
    {
        return false;
    }
    const std::string_view header = text.substr(0, headerEnd);
    const std::string_view rest = text.substr(headerEnd + 1);
    const usize siteEnd = rest.find('\n');
    AssertionRecord parsed = inoutRecord;
    if (siteEnd == std::string_view::npos || ParseSiteLine(rest.substr(0, siteEnd), parsed) == false)
    {
        return false;
    }
    const std::string_view details = rest.substr(siteEnd + 1);
    if (details.starts_with(FUNCTION_KEY) == true)
    {
        const usize functionEnd = details.find('\n');
        parsed.Function = details.substr(FUNCTION_KEY.size(),
                                         functionEnd == std::string_view::npos ? std::string_view::npos
                                                                               : functionEnd - FUNCTION_KEY.size());
    }
    const usize message = rest.find(MESSAGE_KEY);
    if (message != std::string_view::npos)
    {
        parsed.Message = rest.substr(message + MESSAGE_KEY.size());
    }
    parsed.Revision = ReadToken(header, "revision=");
    parsed.Flavor = ReadToken(header, " flavor=");
    parsed.IsReportTruncated = isTruncated;
    inoutRecord = parsed;
    return true;
}

std::string_view LevelName(uint8 level) noexcept
{
    switch (static_cast<foundation::logging::LogLevel>(level))
    {
        case foundation::logging::LogLevel::Trace:
            return "debug";
        case foundation::logging::LogLevel::Debug:
            return "debug";
        case foundation::logging::LogLevel::Info:
            return "info";
        case foundation::logging::LogLevel::Warning:
            return "warning";
        case foundation::logging::LogLevel::Error:
            return "error";
        case foundation::logging::LogLevel::Fatal:
            return "fatal";
    }
    return "unknown";
}

std::string_view CategoryName(uint32 categoryId) noexcept
{
    for (const std::string_view& name : CATEGORIES)
    {
        if (foundation::logging::HashLogCategory(name) == categoryId)
        {
            return name;
        }
    }
    return "other";
}

// The structured fields of an operation record, or HasOperation false.
struct OperationFields
{
    bool HasOperation = false;
    std::string_view Operation; // Points at the allowlist entry, never at captured text.
    uint64 Attempt = 0;
    usize Phase = 0;
    bool HasExtraText = false;
};

OperationFields ParseOperationRecord(std::string_view message) noexcept
{
    constexpr std::string_view OPERATION_KEY = "operation=";
    constexpr std::string_view ATTEMPT_KEY = " attempt=";
    constexpr std::string_view PHASE_KEY = " phase=";
    OperationFields fields;
    if (message.starts_with(OPERATION_KEY) == false)
    {
        return fields;
    }
    const usize attempt = message.find(ATTEMPT_KEY);
    const usize phase = message.find(PHASE_KEY);
    if (attempt == std::string_view::npos || phase == std::string_view::npos || phase < attempt)
    {
        return fields;
    }
    const std::string_view operation =
        FindAllowlisted(message.substr(OPERATION_KEY.size(), attempt - OPERATION_KEY.size()), OPERATIONS);
    uint64 attemptValue = 0;
    if (operation.empty() == true ||
        ParseDecimal(message.substr(attempt + ATTEMPT_KEY.size(), phase - attempt - ATTEMPT_KEY.size()),
                     attemptValue) == false)
    {
        return fields;
    }
    std::string_view phaseText = message.substr(phase + PHASE_KEY.size());
    usize phaseEnd = 0;
    while (phaseEnd < phaseText.size() && phaseText[phaseEnd] >= 'a' && phaseText[phaseEnd] <= 'z')
    {
        ++phaseEnd;
    }
    for (usize i = 0; i < PHASE_COUNT; ++i)
    {
        if (PHASES[i] == phaseText.substr(0, phaseEnd))
        {
            fields.HasOperation = true;
            fields.Operation = operation;
            fields.Attempt = attemptValue;
            fields.Phase = i;
            fields.HasExtraText = phaseEnd < phaseText.size();
            return fields;
        }
    }
    return fields;
}

// Allowlisted `operation=` and `attempt=` tokens anywhere in an assertion message.
OperationFields FindAssertionOperation(std::string_view message) noexcept
{
    OperationFields fields;
    const usize operation = message.find("operation=");
    const usize attempt = message.find("attempt=");
    if (operation == std::string_view::npos || attempt == std::string_view::npos)
    {
        return fields;
    }
    constexpr usize OPERATION_KEY_SIZE = sizeof("operation=") - 1;
    constexpr usize ATTEMPT_KEY_SIZE = sizeof("attempt=") - 1;
    const std::string_view operationRest = message.substr(operation + OPERATION_KEY_SIZE);
    usize operationEnd = 0;
    while (operationEnd < operationRest.size() &&
           ((operationRest[operationEnd] >= 'a' && operationRest[operationEnd] <= 'z') ||
            operationRest[operationEnd] == '_'))
    {
        ++operationEnd;
    }
    const std::string_view attemptRest = message.substr(attempt + ATTEMPT_KEY_SIZE);
    usize attemptEnd = 0;
    while (attemptEnd < attemptRest.size() && IsDigit(attemptRest[attemptEnd]) == true)
    {
        ++attemptEnd;
    }
    fields.Operation = FindAllowlisted(operationRest.substr(0, operationEnd), OPERATIONS);
    fields.HasOperation =
        fields.Operation.empty() == false && ParseDecimal(attemptRest.substr(0, attemptEnd), fields.Attempt) == true;
    return fields;
}

// Length of the valid UTF-8 sequence starting at `text[index]`, or 0 when it is invalid.
usize MeasureUtf8(std::string_view text, usize index) noexcept
{
    const uint8 lead = static_cast<uint8>(text[index]);
    if (lead < UTF8_CONTINUATION_TAG)
    {
        return 1;
    }
    usize size = 0;
    uint8 secondMinimum = UTF8_CONTINUATION_TAG;
    uint8 secondLimit = UTF8_CONTINUATION_MASK;
    if (lead >= UTF8_TWO_BYTE_MINIMUM && lead < UTF8_THREE_BYTE_LEAD)
    {
        size = UTF8_TWO_BYTES;
    }
    else if (lead >= UTF8_THREE_BYTE_LEAD && lead < UTF8_FOUR_BYTE_LEAD)
    {
        size = UTF8_THREE_BYTES;
        secondMinimum = lead == UTF8_THREE_BYTE_LEAD ? UTF8_E0_SECOND_MINIMUM : UTF8_CONTINUATION_TAG;
        secondLimit = lead == UTF8_SURROGATE_LEAD ? UTF8_ED_SECOND_LIMIT : UTF8_CONTINUATION_MASK;
    }
    else if (lead >= UTF8_FOUR_BYTE_LEAD && lead < UTF8_LEAD_LIMIT)
    {
        size = UTF8_FOUR_BYTES;
        secondMinimum = lead == UTF8_FOUR_BYTE_LEAD ? UTF8_F0_SECOND_MINIMUM : UTF8_CONTINUATION_TAG;
        secondLimit = lead == UTF8_LAST_LEAD ? UTF8_F4_SECOND_LIMIT : UTF8_CONTINUATION_MASK;
    }
    else
    {
        return 0;
    }
    if (text.size() - index < size)
    {
        return 0;
    }
    const uint8 second = static_cast<uint8>(text[index + 1]);
    if (second < secondMinimum || second >= secondLimit)
    {
        return 0;
    }
    for (usize i = UTF8_TWO_BYTES; i < size; ++i)
    {
        if ((static_cast<uint8>(text[index + i]) & UTF8_CONTINUATION_MASK) != UTF8_CONTINUATION_TAG)
        {
            return 0;
        }
    }
    return size;
}

// Append whole UTF-8 sequences of `piece` while they fit; invalid bytes become U+FFFD.
template <usize Capacity>
void AppendBounded(foundation::StaticString<Capacity>& inoutText,
                   std::string_view piece,
                   bool& inoutIsTruncated) noexcept
{
    for (usize i = 0; i < piece.size();)
    {
        const usize size = MeasureUtf8(piece, i);
        const std::string_view unit = size == 0 ? REPLACEMENT_CHARACTER : piece.substr(i, size);
        if (inoutText.TryAppend(unit) != foundation::StringStatus::Ok)
        {
            inoutIsTruncated = true;
            return;
        }
        i += size == 0 ? 1 : size;
    }
}

enum class SensitiveKind : uint8
{
    None,
    Path,
    Url,
    Email,
};

SensitiveKind ClassifyToken(std::string_view token) noexcept
{
    if (token.find("://") != std::string_view::npos)
    {
        return SensitiveKind::Url;
    }
    const usize at = token.find('@');
    if (at != std::string_view::npos && token.find('.', at) != std::string_view::npos)
    {
        return SensitiveKind::Email;
    }
    if (token.find('/') != std::string_view::npos || token.find('\\') != std::string_view::npos ||
        token.starts_with('~') == true)
    {
        return SensitiveKind::Path;
    }
    return SensitiveKind::None;
}

bool IsQuote(char character) noexcept
{
    return character == '\'' || character == '"' || character == '`';
}

// Redaction rules for runtime-rendered text: quoted spans, paths, URLs and e-mail addresses are replaced, keeping a
// leading `key=` so the field remains recognizable.
void RedactMessage(std::string_view input, MessageText& outText, uint32& inoutRedactions, bool& outIsTruncated) noexcept
{
    outText.Clear();
    outIsTruncated = false;
    for (usize i = 0; i < input.size() && outIsTruncated == false;)
    {
        const char character = input[i];
        if (IsSpace(character) == true)
        {
            AppendBounded(outText, input.substr(i, 1), outIsTruncated);
            ++i;
            continue;
        }
        if (IsQuote(character) == true)
        {
            const usize close = input.find(character, i + 1);
            const std::string_view quote = input.substr(i, 1);
            AppendBounded(outText, quote, outIsTruncated);
            AppendBounded(outText, "<redacted>", outIsTruncated);
            AppendBounded(outText, quote, outIsTruncated);
            ++inoutRedactions;
            i = close == std::string_view::npos ? input.size() : close + 1;
            continue;
        }
        usize end = i;
        while (end < input.size() && IsSpace(input[end]) == false && IsQuote(input[end]) == false)
        {
            ++end;
        }
        const std::string_view token = input.substr(i, end - i);
        const SensitiveKind kind = ClassifyToken(token);
        if (kind == SensitiveKind::None)
        {
            AppendBounded(outText, token, outIsTruncated);
        }
        else
        {
            usize keySize = 0;
            while (keySize < token.size() && IsIdentifierCharacter(token[keySize]) == true)
            {
                ++keySize;
            }
            if (keySize > 0 && keySize < token.size() && token[keySize] == '=')
            {
                AppendBounded(outText, token.substr(0, keySize + 1), outIsTruncated);
            }
            AppendBounded(outText,
                          kind == SensitiveKind::Url     ? "<url>"
                          : kind == SensitiveKind::Email ? "<email>"
                                                         : "<path>",
                          outIsTruncated);
            ++inoutRedactions;
        }
        i = end;
    }
}

// Source sites are compile-time text. An absolute path (a build without prefix mapping) keeps only its file name.
void ReduceSourcePath(std::string_view file, SiteText& outText, bool& outIsRedacted, bool& outIsTruncated) noexcept
{
    constexpr usize DRIVE_SEPARATOR_INDEX = 1;
    const bool isAbsolute = file.starts_with('/') == true || file.starts_with('\\') == true ||
                            (file.size() > DRIVE_SEPARATOR_INDEX + 1 && file[DRIVE_SEPARATOR_INDEX] == ':');
    outIsRedacted = isAbsolute;
    if (isAbsolute == true)
    {
        const usize separator = file.find_last_of("/\\");
        file = file.substr(separator + 1);
    }
    outText.Clear();
    outIsTruncated = false;
    AppendBounded(outText, file, outIsTruncated);
}

// Build identity fields keep only identifier characters; anything else is reported as invalid.
std::string_view SanitizeIdentity(std::string_view value) noexcept
{
    for (const char character : value)
    {
        if (IsIdentifierCharacter(character) == false)
        {
            return "<invalid>";
        }
    }
    return value;
}

std::string_view StateName(EvidenceState state) noexcept
{
    switch (state)
    {
        case EvidenceState::Available:
            return "available";
        case EvidenceState::Partial:
            return "partial";
        case EvidenceState::Empty:
            return "empty";
        case EvidenceState::Unavailable:
            return "unavailable";
    }
    return "unavailable";
}

// ---------------------------------------------------------------------------------------------------------------
// Prepared report: the allowlisted, redacted and bounded fields that both serializers emit.

struct PreparedBreadcrumb
{
    uint64 Sequence = 0;
    bool HasTime = false;
    int64 UnixMilliseconds = 0;
    std::string_view Level;
    std::string_view Category;
    OperationFields Operation;
    bool IsTextOmitted = false;
};

enum class MissingEvidence : uint8
{
    Assertion = 1u << 0u,
    AssertionAttempt = 1u << 1u,
    AttemptBreadcrumbs = 1u << 2u,
    AttemptStart = 1u << 3u,
};

struct PreparedReport
{
    // Build
    EvidenceState BuildState = EvidenceState::Unavailable;
    std::string_view Component;
    std::string_view Revision;
    std::string_view Flavor;
    bool IsSourceModified = false;
    // Assertion
    EvidenceState AssertionState = EvidenceState::Unavailable;
    std::string_view AssertionReason;
    std::string_view Kind;
    uint64 Thread = 0;
    SiteText File;
    uint32 Line = 0;
    SiteText Function;
    SiteText Expression;
    MessageText Message;
    bool HasFunction = false;
    bool HasMessage = false;
    bool IsFileTruncated = false;
    bool IsFunctionTruncated = false;
    bool IsExpressionTruncated = false;
    bool IsMessageTruncated = false;
    uint32 Redactions = 0;
    // Breadcrumbs
    EvidenceState BreadcrumbState = EvidenceState::Unavailable;
    std::string_view BreadcrumbReason;
    foundation::StaticArray<PreparedBreadcrumb, MAX_BREADCRUMBS> Breadcrumbs{};
    usize BreadcrumbCount = 0;
    usize OmittedByLimit = 0;
    usize OmittedBySize = 0;
    usize Interrupted = 0;
    usize OmittedText = 0;
    // Attribution
    EvidenceState AttributionState = EvidenceState::Unavailable;
    OperationFields AssertionOperation;
    uint32 Phases = 0;
    uint32 Missing = 0;
    foundation::StaticArray<uint64, MAX_OTHER_ATTEMPTS> OtherAttempts{};
    usize OtherAttemptCount = 0;
};

bool HasMissing(const PreparedReport& report, MissingEvidence evidence) noexcept
{
    return (report.Missing & static_cast<uint32>(evidence)) != 0u;
}

void PrepareAssertion(const CrashEvidence& evidence, PreparedReport& inoutReport) noexcept
{
    const AssertionRecord& record = evidence.Assertion;
    inoutReport.AssertionState = record.State;
    inoutReport.AssertionReason = record.Reason;
    if (record.State == EvidenceState::Unavailable)
    {
        return;
    }
    inoutReport.Kind = FindAllowlisted(record.Kind, ASSERTION_KINDS);
    if (inoutReport.Kind.empty() == true)
    {
        inoutReport.Kind = "unknown";
    }
    inoutReport.Thread = record.Thread;
    inoutReport.Line = record.Line;
    bool isFileRedacted = false;
    ReduceSourcePath(record.File, inoutReport.File, isFileRedacted, inoutReport.IsFileTruncated);
    inoutReport.Redactions += isFileRedacted == true ? 1u : 0u;
    AppendBounded(inoutReport.Expression, record.Expression, inoutReport.IsExpressionTruncated);
    inoutReport.HasFunction = record.Function.empty() == false;
    AppendBounded(inoutReport.Function, record.Function, inoutReport.IsFunctionTruncated);
    inoutReport.HasMessage = record.State == EvidenceState::Available;
    if (inoutReport.HasMessage == true)
    {
        RedactMessage(record.Message, inoutReport.Message, inoutReport.Redactions, inoutReport.IsMessageTruncated);
        inoutReport.IsMessageTruncated = inoutReport.IsMessageTruncated == true || record.IsReportTruncated == true;
        inoutReport.AssertionOperation = FindAssertionOperation(record.Message);
    }
}

void PrepareBreadcrumbs(const CrashEvidence& evidence, usize firstRecord, PreparedReport& inoutReport) noexcept
{
    const BreadcrumbWindow& window = evidence.Breadcrumbs;
    inoutReport.BreadcrumbState = window.State;
    inoutReport.BreadcrumbReason = window.Reason;
    inoutReport.OmittedByLimit = window.OmittedByLimit;
    inoutReport.OmittedBySize = firstRecord;
    inoutReport.Interrupted = window.Interrupted;
    const Locator& locator = evidence.ProcessLocator;
    for (usize i = firstRecord; i < window.Count; ++i)
    {
        const BreadcrumbRecord& record = window.Records[i];
        PreparedBreadcrumb& prepared = inoutReport.Breadcrumbs[inoutReport.BreadcrumbCount++];
        prepared.Sequence = record.Sequence;
        prepared.Level = LevelName(record.Level);
        prepared.Category = CategoryName(record.CategoryId);
        prepared.HasTime = evidence.HasLocator == true && locator.StartUnixMicroseconds != 0;
        if (prepared.HasTime == true)
        {
            const int64 offsetMilliseconds =
                record.Ticks >= locator.StartTicks
                    ? static_cast<int64>((record.Ticks - locator.StartTicks) / NANOSECONDS_PER_MILLISECOND)
                    : -static_cast<int64>((locator.StartTicks - record.Ticks) / NANOSECONDS_PER_MILLISECOND);
            prepared.UnixMilliseconds =
                static_cast<int64>(locator.StartUnixMicroseconds / MICROSECONDS_PER_MILLISECOND) + offsetMilliseconds;
        }
        if (prepared.Category == OPERATION_CATEGORY_NAME)
        {
            prepared.Operation = ParseOperationRecord(record.Message);
        }
        prepared.IsTextOmitted = record.Message.empty() == false &&
                                 (prepared.Operation.HasOperation == false || prepared.Operation.HasExtraText == true);
        inoutReport.OmittedText += prepared.IsTextOmitted == true ? 1u : 0u;
    }
    if (window.State == EvidenceState::Available && firstRecord != 0)
    {
        inoutReport.BreadcrumbState = EvidenceState::Partial;
        inoutReport.BreadcrumbReason = "size-limit";
    }
}

void PrepareAttribution(PreparedReport& inoutReport) noexcept
{
    const OperationFields& asserted = inoutReport.AssertionOperation;
    if (inoutReport.AssertionState != EvidenceState::Available)
    {
        inoutReport.Missing |= static_cast<uint32>(MissingEvidence::Assertion);
        return;
    }
    if (asserted.HasOperation == false)
    {
        inoutReport.Missing |= static_cast<uint32>(MissingEvidence::AssertionAttempt);
        return;
    }
    usize matched = 0;
    for (usize i = 0; i < inoutReport.BreadcrumbCount; ++i)
    {
        const OperationFields& fields = inoutReport.Breadcrumbs[i].Operation;
        if (fields.HasOperation == false || fields.Operation != asserted.Operation)
        {
            continue;
        }
        if (fields.Attempt == asserted.Attempt)
        {
            ++matched;
            inoutReport.Phases |= 1u << fields.Phase;
            continue;
        }
        bool isListed = false;
        for (usize k = 0; k < inoutReport.OtherAttemptCount; ++k)
        {
            isListed = isListed == true || inoutReport.OtherAttempts[k] == fields.Attempt;
        }
        if (isListed == false && inoutReport.OtherAttemptCount < MAX_OTHER_ATTEMPTS)
        {
            inoutReport.OtherAttempts[inoutReport.OtherAttemptCount++] = fields.Attempt;
        }
    }
    if (matched == 0)
    {
        inoutReport.Missing |= static_cast<uint32>(MissingEvidence::AttemptBreadcrumbs);
        return;
    }
    inoutReport.AttributionState = EvidenceState::Available;
    if ((inoutReport.Phases & 1u) == 0u)
    {
        inoutReport.Missing |= static_cast<uint32>(MissingEvidence::AttemptStart);
        inoutReport.AttributionState = EvidenceState::Partial;
    }
}

void PrepareReport(const CrashEvidence& evidence, usize firstBreadcrumb, PreparedReport& outReport) noexcept
{
    outReport = PreparedReport{};
    if (evidence.HasLocator == true)
    {
        outReport.BuildState = EvidenceState::Available;
        outReport.Component = SanitizeIdentity(evidence.ProcessLocator.Component.GetView());
        outReport.Revision = SanitizeIdentity(evidence.ProcessLocator.Revision.GetView());
        outReport.Flavor = SanitizeIdentity(evidence.ProcessLocator.Flavor.GetView());
        outReport.IsSourceModified = evidence.ProcessLocator.IsSourceModified;
    }
    else if (evidence.Assertion.State == EvidenceState::Available)
    {
        outReport.BuildState = EvidenceState::Partial;
        outReport.Revision = SanitizeIdentity(evidence.Assertion.Revision);
        outReport.Flavor = SanitizeIdentity(evidence.Assertion.Flavor);
    }
    PrepareAssertion(evidence, outReport);
    PrepareBreadcrumbs(evidence, firstBreadcrumb, outReport);
    PrepareAttribution(outReport);
}

// ---------------------------------------------------------------------------------------------------------------
// JSON serialization.

class JsonWriter
{
public:
    explicit JsonWriter(BorrowedView<char> output) noexcept : mOutput(output) {}

    void BeginObject() noexcept
    {
        beginValue();
        put('{');
        push();
    }
    void EndObject() noexcept
    {
        pop();
        put('}');
    }
    void BeginArray() noexcept
    {
        beginValue();
        put('[');
        push();
    }
    void EndArray() noexcept
    {
        pop();
        put(']');
    }
    void Key(std::string_view key) noexcept
    {
        beginValue();
        putString(key);
        put(':');
        mIsAfterKey = true;
    }
    void String(std::string_view value) noexcept
    {
        beginValue();
        putString(value);
    }
    void Unsigned(uint64 value) noexcept
    {
        beginValue();
        putUnsigned(value);
    }
    void Signed(int64 value) noexcept
    {
        beginValue();
        if (value < 0)
        {
            put('-');
            putUnsigned(static_cast<uint64>(-(value + 1)) + 1u);
            return;
        }
        putUnsigned(static_cast<uint64>(value));
    }
    void Boolean(bool isTrue) noexcept
    {
        beginValue();
        putRaw(isTrue == true ? "true" : "false");
    }
    [[nodiscard]] bool HasOverflowed() const noexcept
    {
        return mHasOverflowed;
    }
    [[nodiscard]] usize GetSize() const noexcept
    {
        return mSize;
    }

private:
    void beginValue() noexcept
    {
        if (mIsAfterKey == true)
        {
            mIsAfterKey = false;
            return;
        }
        if (mDepth > 0 && mHasMember[mDepth - 1] == true)
        {
            put(',');
        }
        if (mDepth > 0)
        {
            mHasMember[mDepth - 1] = true;
        }
    }
    void push() noexcept
    {
        if (mDepth == MAX_JSON_DEPTH)
        {
            mHasOverflowed = true;
            return;
        }
        mHasMember[mDepth++] = false;
    }
    void pop() noexcept
    {
        if (mDepth > 0)
        {
            --mDepth;
        }
    }
    void put(char character) noexcept
    {
        if (mSize >= mOutput.GetSize())
        {
            mHasOverflowed = true;
            return;
        }
        mOutput[mSize++] = character;
    }
    void putRaw(std::string_view text) noexcept
    {
        for (const char character : text)
        {
            put(character);
        }
    }
    void putUnsigned(uint64 value) noexcept
    {
        foundation::StaticArray<char, MAX_DECIMAL_DIGITS + 1> digits{};
        usize count = 0;
        do
        {
            digits[count++] = static_cast<char>('0' + value % DECIMAL_BASE);
            value /= DECIMAL_BASE;
        } while (value != 0);
        while (count != 0)
        {
            put(digits[--count]);
        }
    }
    void putString(std::string_view value) noexcept
    {
        constexpr std::string_view HEX = "0123456789abcdef";
        constexpr usize HIGH_NIBBLE_SHIFT = 4;
        constexpr uint8 NIBBLE_MASK = 0x0Fu;
        put('"');
        for (usize i = 0; i < value.size();)
        {
            const usize size = MeasureUtf8(value, i);
            if (size == 0)
            {
                putRaw("\\ufffd");
                ++i;
                continue;
            }
            const uint8 byte = static_cast<uint8>(value[i]);
            if (byte == '"' || byte == '\\')
            {
                put('\\');
                put(static_cast<char>(byte));
            }
            else if (byte < ASCII_SPACE || byte == ASCII_DELETE)
            {
                putRaw("\\u00");
                put(HEX[byte >> HIGH_NIBBLE_SHIFT]);
                put(HEX[byte & NIBBLE_MASK]);
            }
            else
            {
                putRaw(value.substr(i, size));
            }
            i += size;
        }
        put('"');
    }

    BorrowedView<char> mOutput;
    usize mSize = 0;
    foundation::StaticArray<bool, MAX_JSON_DEPTH> mHasMember{};
    usize mDepth = 0;
    bool mIsAfterKey = false;
    bool mHasOverflowed = false;
};

void WriteTruncatedFields(JsonWriter& inoutWriter, const PreparedReport& report) noexcept
{
    inoutWriter.Key("truncated");
    inoutWriter.BeginArray();
    if (report.IsFileTruncated == true)
    {
        inoutWriter.String("file");
    }
    if (report.IsFunctionTruncated == true)
    {
        inoutWriter.String("function");
    }
    if (report.IsExpressionTruncated == true)
    {
        inoutWriter.String("expression");
    }
    if (report.IsMessageTruncated == true)
    {
        inoutWriter.String("message");
    }
    inoutWriter.EndArray();
}

void WriteMissing(JsonWriter& inoutWriter, const PreparedReport& report) noexcept
{
    inoutWriter.Key("missing");
    inoutWriter.BeginArray();
    if (HasMissing(report, MissingEvidence::Assertion) == true)
    {
        inoutWriter.String("assertion");
    }
    if (HasMissing(report, MissingEvidence::AssertionAttempt) == true)
    {
        inoutWriter.String("assertion-attempt");
    }
    if (HasMissing(report, MissingEvidence::AttemptBreadcrumbs) == true)
    {
        inoutWriter.String("attempt-breadcrumbs");
    }
    if (HasMissing(report, MissingEvidence::AttemptStart) == true)
    {
        inoutWriter.String("attempt-start");
    }
    inoutWriter.EndArray();
}

void WriteManifestJson(const PreparedReport& report, JsonWriter& inoutWriter) noexcept
{
    JsonWriter& json = inoutWriter;
    json.BeginObject();
    json.Key("format");
    json.String(MANIFEST_FORMAT);
    json.Key("version");
    json.Unsigned(MANIFEST_VERSION);
    json.Key("limits");
    json.BeginObject();
    json.Key("manifest_bytes");
    json.Unsigned(MAX_MANIFEST_BYTES);
    json.Key("breadcrumbs");
    json.Unsigned(MAX_BREADCRUMBS);
    json.Key("message_bytes");
    json.Unsigned(MAX_MESSAGE_BYTES);
    json.Key("site_text_bytes");
    json.Unsigned(MAX_SITE_TEXT_BYTES);
    json.EndObject();

    json.Key("build");
    json.BeginObject();
    json.Key("state");
    json.String(StateName(report.BuildState));
    if (report.BuildState != EvidenceState::Unavailable)
    {
        if (report.Component.empty() == false)
        {
            json.Key("component");
            json.String(report.Component);
        }
        json.Key("revision");
        json.String(report.Revision);
        json.Key("flavor");
        json.String(report.Flavor);
        if (report.BuildState == EvidenceState::Available)
        {
            json.Key("source_modified");
            json.Boolean(report.IsSourceModified);
        }
    }
    json.EndObject();

    json.Key("assertion");
    json.BeginObject();
    json.Key("state");
    json.String(StateName(report.AssertionState));
    if (report.AssertionReason.empty() == false)
    {
        json.Key("reason");
        json.String(report.AssertionReason);
    }
    if (report.AssertionState != EvidenceState::Unavailable)
    {
        json.Key("kind");
        json.String(report.Kind);
        json.Key("thread");
        json.Unsigned(report.Thread);
        json.Key("file");
        json.String(report.File.GetView());
        json.Key("line");
        json.Unsigned(report.Line);
        json.Key("expression");
        json.String(report.Expression.GetView());
        if (report.HasFunction == true)
        {
            json.Key("function");
            json.String(report.Function.GetView());
        }
        if (report.HasMessage == true)
        {
            json.Key("message");
            json.String(report.Message.GetView());
        }
        WriteTruncatedFields(json, report);
        json.Key("redactions");
        json.Unsigned(report.Redactions);
    }
    json.EndObject();

    json.Key("breadcrumbs");
    json.BeginObject();
    json.Key("state");
    json.String(StateName(report.BreadcrumbState));
    if (report.BreadcrumbReason.empty() == false)
    {
        json.Key("reason");
        json.String(report.BreadcrumbReason);
    }
    json.Key("retained");
    json.Unsigned(report.BreadcrumbCount);
    json.Key("omitted_by_limit");
    json.Unsigned(report.OmittedByLimit);
    json.Key("omitted_by_size");
    json.Unsigned(report.OmittedBySize);
    json.Key("interrupted");
    json.Unsigned(report.Interrupted);
    json.Key("omitted_text");
    json.Unsigned(report.OmittedText);
    json.Key("items");
    json.BeginArray();
    for (usize i = 0; i < report.BreadcrumbCount; ++i)
    {
        const PreparedBreadcrumb& item = report.Breadcrumbs[i];
        json.BeginObject();
        json.Key("sequence");
        json.Unsigned(item.Sequence);
        if (item.HasTime == true)
        {
            json.Key("unix_ms");
            json.Signed(item.UnixMilliseconds);
        }
        json.Key("level");
        json.String(item.Level);
        json.Key("category");
        json.String(item.Category);
        if (item.Operation.HasOperation == true)
        {
            json.Key("operation");
            json.String(item.Operation.Operation);
            json.Key("attempt");
            json.Unsigned(item.Operation.Attempt);
            json.Key("phase");
            json.String(PHASES[item.Operation.Phase]);
        }
        json.Key("text");
        json.String(item.IsTextOmitted == true ? "omitted" : "none");
        json.EndObject();
    }
    json.EndArray();
    json.EndObject();

    json.Key("attribution");
    json.BeginObject();
    json.Key("state");
    json.String(StateName(report.AttributionState));
    if (report.AssertionOperation.HasOperation == true)
    {
        json.Key("operation");
        json.String(report.AssertionOperation.Operation);
        json.Key("attempt");
        json.Unsigned(report.AssertionOperation.Attempt);
    }
    json.Key("phases");
    json.BeginArray();
    for (usize i = 0; i < PHASE_COUNT; ++i)
    {
        if ((report.Phases & (1u << i)) != 0u)
        {
            json.String(PHASES[i]);
        }
    }
    json.EndArray();
    json.Key("other_attempts");
    json.BeginArray();
    for (usize i = 0; i < report.OtherAttemptCount; ++i)
    {
        json.Unsigned(report.OtherAttempts[i]);
    }
    json.EndArray();
    WriteMissing(json, report);
    json.EndObject();
    json.EndObject();
}

// ---------------------------------------------------------------------------------------------------------------
// MessagePack serialization of the Sentry event. Thanks to Sadayuki Furuhashi et al., "MessagePack specification":
// https://github.com/msgpack/msgpack/blob/master/spec.md . Only the map, array, str, uint, int and float64 formats
// are written. Sentry Relay deserializes the `__sentry-event` attachment with this encoding
// (relay-server/src/processing/errors/utils/attachment.rs).

class MessagePackWriter
{
public:
    explicit MessagePackWriter(BorrowedView<uint8> output) noexcept : mOutput(output) {}

    void Map(usize count) noexcept
    {
        header(count, FIX_MAP, MAP16);
    }
    void Array(usize count) noexcept
    {
        header(count, FIX_ARRAY, ARRAY16);
    }
    void String(std::string_view value) noexcept
    {
        usize size = 0;
        for (usize i = 0; i < value.size();)
        {
            const usize unit = MeasureUtf8(value, i);
            size += unit == 0 ? REPLACEMENT_CHARACTER.size() : unit;
            i += unit == 0 ? 1 : unit;
        }
        if (size < FIX_STRING_LIMIT)
        {
            put(static_cast<uint8>(FIX_STRING | size));
        }
        else
        {
            put(STRING16);
            putBigEndian16(static_cast<uint16>(size));
        }
        for (usize i = 0; i < value.size();)
        {
            const usize unit = MeasureUtf8(value, i);
            const std::string_view bytes = unit == 0 ? REPLACEMENT_CHARACTER : value.substr(i, unit);
            for (const char character : bytes)
            {
                put(static_cast<uint8>(character));
            }
            i += unit == 0 ? 1 : unit;
        }
    }
    void Unsigned(uint64 value) noexcept
    {
        constexpr usize BYTES = sizeof(uint64);
        put(UINT64);
        for (usize i = BYTES; i > 0; --i)
        {
            put(static_cast<uint8>(value >> ((i - 1) * BITS_PER_BYTE)));
        }
    }
    void Float(foundation::float64 value) noexcept
    {
        constexpr usize BYTES = sizeof(uint64);
        const uint64 bits = std::bit_cast<uint64>(value);
        put(FLOAT64);
        for (usize i = BYTES; i > 0; --i)
        {
            put(static_cast<uint8>(bits >> ((i - 1) * BITS_PER_BYTE)));
        }
    }
    [[nodiscard]] bool HasOverflowed() const noexcept
    {
        return mHasOverflowed;
    }
    [[nodiscard]] usize GetSize() const noexcept
    {
        return mSize;
    }

private:
    static constexpr uint8 FIX_MAP = 0x80u;
    static constexpr uint8 FIX_ARRAY = 0x90u;
    static constexpr uint8 FIX_STRING = 0xA0u;
    static constexpr usize FIX_COLLECTION_LIMIT = 16u;
    static constexpr usize FIX_STRING_LIMIT = 32u;
    static constexpr uint8 FLOAT64 = 0xCBu;
    static constexpr uint8 UINT64 = 0xCFu;
    static constexpr uint8 STRING16 = 0xDAu;
    static constexpr uint8 ARRAY16 = 0xDCu;
    static constexpr uint8 MAP16 = 0xDEu;
    static constexpr usize BITS_PER_BYTE = 8u;

    void header(usize count, uint8 fixTag, uint8 tag16) noexcept
    {
        if (count < FIX_COLLECTION_LIMIT)
        {
            put(static_cast<uint8>(fixTag | count));
            return;
        }
        put(tag16);
        putBigEndian16(static_cast<uint16>(count));
    }
    void putBigEndian16(uint16 value) noexcept
    {
        put(static_cast<uint8>(value >> BITS_PER_BYTE));
        put(static_cast<uint8>(value));
    }
    void put(uint8 byte) noexcept
    {
        if (mSize >= mOutput.GetSize())
        {
            mHasOverflowed = true;
            return;
        }
        mOutput[mSize++] = byte;
    }

    BorrowedView<uint8> mOutput;
    usize mSize = 0;
    bool mHasOverflowed = false;
};

void WriteSentryEventPack(const PreparedReport& report,
                          const EventIdentity& identity,
                          MessagePackWriter& inoutWriter) noexcept
{
    constexpr foundation::float64 MILLISECONDS_PER_SECOND = 1000.0;
    MessagePackWriter& pack = inoutWriter;
    constexpr usize EVENT_FIELDS = 3;
    constexpr usize BASE_TAGS = 2;
    constexpr usize BASE_BREADCRUMB_FIELDS = 3;
    constexpr usize BASE_BREADCRUMB_DATA = 2;
    constexpr usize OPERATION_DATA = 3;
    const bool hasAssertion = report.AssertionState != EvidenceState::Unavailable;
    const bool hasRelease = identity.Release.GetView().empty() == false;
    const bool hasEnvironment = identity.Environment.GetView().empty() == false;
    const bool isQualification = identity.Environment.GetView() == QUALIFICATION_ENVIRONMENT;
    pack.Map(EVENT_FIELDS + (hasRelease == true ? 1 : 0) + (hasEnvironment == true ? 1 : 0) +
             (isQualification == true ? 1 : 0));
    // The reporting process's identity first: Sentry ignores its annotation once this attachment exists.
    if (hasRelease == true)
    {
        pack.String("release");
        pack.String(identity.Release.GetView());
    }
    if (hasEnvironment == true)
    {
        pack.String("environment");
        pack.String(identity.Environment.GetView());
    }
    if (isQualification == true)
    {
        // Thanks to Sentry, “Fingerprint Rules”, {{ default }}:
        // https://docs.sentry.io/concepts/data-management/event-grouping/fingerprint-rules/
        // Preserve stack differences within qualification runs. Never forward arbitrary fingerprints.
        pack.String("fingerprint");
        pack.Array(2);
        pack.String(DEFAULT_FINGERPRINT);
        pack.String(QUALIFICATION_FINGERPRINT);
    }
    pack.String("tags");
    pack.Map(BASE_TAGS + (hasAssertion == true ? 1 : 0) + identity.TagCount);
    for (usize i = 0; i < identity.TagCount; ++i)
    {
        pack.String(identity.Tags[i].Key.GetView());
        pack.String(identity.Tags[i].Value.GetView());
    }
    pack.String("ludus.diagnostics");
    pack.String("1");
    pack.String("ludus.assertion");
    pack.String(StateName(report.AssertionState));
    if (hasAssertion == true)
    {
        pack.String("ludus.assertion.kind");
        pack.String(report.Kind);
    }

    pack.String("contexts");
    pack.Map(2);
    pack.String("ludus_assertion");
    if (hasAssertion == false)
    {
        pack.Map(2);
        pack.String("state");
        pack.String(StateName(report.AssertionState));
        pack.String("reason");
        pack.String(report.AssertionReason);
    }
    else
    {
        constexpr usize ASSERTION_FIELDS = 6;
        pack.Map(ASSERTION_FIELDS + (report.HasFunction == true ? 1 : 0) + (report.HasMessage == true ? 1 : 0));
        pack.String("state");
        pack.String(StateName(report.AssertionState));
        pack.String("kind");
        pack.String(report.Kind);
        pack.String("thread");
        pack.Unsigned(report.Thread);
        pack.String("file");
        pack.String(report.File.GetView());
        pack.String("line");
        pack.Unsigned(report.Line);
        pack.String("expression");
        pack.String(report.Expression.GetView());
        if (report.HasFunction == true)
        {
            pack.String("function");
            pack.String(report.Function.GetView());
        }
        if (report.HasMessage == true)
        {
            pack.String("message");
            pack.String(report.Message.GetView());
        }
    }
    pack.String("ludus_diagnostics");
    const bool hasAttempt = report.AssertionOperation.HasOperation == true;
    constexpr usize DIAGNOSTIC_FIELDS = 4;
    pack.Map(DIAGNOSTIC_FIELDS + (hasAttempt == true ? 2 : 0));
    pack.String("manifest_version");
    pack.Unsigned(MANIFEST_VERSION);
    pack.String("breadcrumbs");
    pack.String(StateName(report.BreadcrumbState));
    pack.String("attribution");
    pack.String(StateName(report.AttributionState));
    pack.String("omitted_breadcrumbs");
    pack.Unsigned(report.OmittedByLimit + report.OmittedBySize + report.Interrupted);
    if (hasAttempt == true)
    {
        pack.String("operation");
        pack.String(report.AssertionOperation.Operation);
        pack.String("attempt");
        pack.Unsigned(report.AssertionOperation.Attempt);
    }

    pack.String("breadcrumbs");
    pack.Map(1);
    pack.String("values");
    pack.Array(report.BreadcrumbCount);
    for (usize i = 0; i < report.BreadcrumbCount; ++i)
    {
        const PreparedBreadcrumb& item = report.Breadcrumbs[i];
        const bool hasOperation = item.Operation.HasOperation == true;
        pack.Map(BASE_BREADCRUMB_FIELDS + (item.HasTime == true ? 1 : 0));
        if (item.HasTime == true)
        {
            pack.String("timestamp");
            pack.Float(static_cast<foundation::float64>(item.UnixMilliseconds) / MILLISECONDS_PER_SECOND);
        }
        pack.String("level");
        pack.String(item.Level);
        pack.String("category");
        pack.String(item.Category);
        pack.String("data");
        pack.Map(BASE_BREADCRUMB_DATA + (hasOperation == true ? OPERATION_DATA : 0));
        pack.String("sequence");
        pack.Unsigned(item.Sequence);
        pack.String("text");
        pack.String(item.IsTextOmitted == true ? "omitted" : "none");
        if (hasOperation == true)
        {
            pack.String("operation");
            pack.String(item.Operation.Operation);
            pack.String("attempt");
            pack.Unsigned(item.Operation.Attempt);
            pack.String("phase");
            pack.String(PHASES[item.Operation.Phase]);
        }
    }
}
} // namespace

void EncodeLocator(const Locator& locator, LocatorBytes& outBytes) noexcept
{
    for (usize i = 0; i < LOCATOR_SIZE; ++i)
    {
        outBytes[i] = 0;
    }
    WriteField(outBytes, LOCATOR_MAGIC_OFFSET, LOCATOR_MAGIC);
    WriteField(outBytes, LOCATOR_VERSION_OFFSET, LOCATOR_VERSION);
    WriteField(outBytes, LOCATOR_FATAL_ADDRESS_OFFSET, locator.FatalPacketAddress);
    WriteField(outBytes, LOCATOR_FATAL_SIZE_OFFSET, locator.FatalPacketSize);
    WriteField(outBytes, LOCATOR_BREADCRUMB_ADDRESS_OFFSET, locator.BreadcrumbAddress);
    WriteField(outBytes, LOCATOR_BREADCRUMB_SIZE_OFFSET, locator.BreadcrumbSize);
    WriteField(outBytes, LOCATOR_START_TICKS_OFFSET, locator.StartTicks);
    WriteField(outBytes, LOCATOR_START_UNIX_OFFSET, locator.StartUnixMicroseconds);
    WriteField(outBytes, LOCATOR_FLAGS_OFFSET, locator.IsSourceModified == true ? LOCATOR_SOURCE_MODIFIED_FLAG : 0u);
    WriteText(outBytes, LOCATOR_COMPONENT_OFFSET, locator.Component.GetView());
    WriteText(outBytes, LOCATOR_REVISION_OFFSET, locator.Revision.GetView());
    WriteText(outBytes, LOCATOR_FLAVOR_OFFSET, locator.Flavor.GetView());
}

bool DecodeLocator(BorrowedView<const uint8> bytes, Locator& outLocator) noexcept
{
    uint32 magic = 0;
    uint32 version = 0;
    uint32 flags = 0;
    Locator decoded;
    if (bytes.IsValid() == false || bytes.GetSize() != LOCATOR_SIZE ||
        ReadField(bytes, LOCATOR_MAGIC_OFFSET, magic) == false || magic != LOCATOR_MAGIC ||
        ReadField(bytes, LOCATOR_VERSION_OFFSET, version) == false || version != LOCATOR_VERSION ||
        ReadField(bytes, LOCATOR_FATAL_ADDRESS_OFFSET, decoded.FatalPacketAddress) == false ||
        ReadField(bytes, LOCATOR_FATAL_SIZE_OFFSET, decoded.FatalPacketSize) == false ||
        ReadField(bytes, LOCATOR_BREADCRUMB_ADDRESS_OFFSET, decoded.BreadcrumbAddress) == false ||
        ReadField(bytes, LOCATOR_BREADCRUMB_SIZE_OFFSET, decoded.BreadcrumbSize) == false ||
        ReadField(bytes, LOCATOR_START_TICKS_OFFSET, decoded.StartTicks) == false ||
        ReadField(bytes, LOCATOR_START_UNIX_OFFSET, decoded.StartUnixMicroseconds) == false ||
        ReadField(bytes, LOCATOR_FLAGS_OFFSET, flags) == false ||
        ReadText(bytes, LOCATOR_COMPONENT_OFFSET, decoded.Component) == false ||
        ReadText(bytes, LOCATOR_REVISION_OFFSET, decoded.Revision) == false ||
        ReadText(bytes, LOCATOR_FLAVOR_OFFSET, decoded.Flavor) == false)
    {
        return false;
    }
    decoded.IsSourceModified = (flags & LOCATOR_SOURCE_MODIFIED_FLAG) != 0u;
    outLocator = decoded;
    return true;
}

void DecodeFatalPacket(BorrowedView<const uint8> bytes, AssertionRecord& outRecord) noexcept
{
    namespace diagnostics = foundation::diagnostics;
    outRecord = AssertionRecord{};
    uint32 magic = 0;
    uint32 version = 0;
    if (bytes.IsValid() == false || bytes.IsEmpty() == true)
    {
        outRecord.Reason = "uncaptured";
        return;
    }
    if (bytes.GetSize() != diagnostics::FATAL_PACKET_SIZE ||
        ReadField(bytes, diagnostics::FATAL_PACKET_MAGIC_OFFSET, magic) == false ||
        magic != diagnostics::FATAL_PACKET_MAGIC ||
        ReadField(bytes, diagnostics::FATAL_PACKET_VERSION_OFFSET, version) == false ||
        version != diagnostics::FATAL_PACKET_VERSION)
    {
        outRecord.Reason = "layout-mismatch";
        return;
    }
    uint32 minimalSize = 0;
    uint32 completeSize = 0;
    const bool isMinimalReady = bytes[diagnostics::FATAL_PACKET_MINIMAL_READY_OFFSET] != 0;
    const bool isCompleteReady = bytes[diagnostics::FATAL_PACKET_COMPLETE_READY_OFFSET] != 0;
    if (isMinimalReady == false)
    {
        outRecord.Reason = "no-assertion";
        return;
    }
    if (ReadField(bytes, diagnostics::FATAL_PACKET_MINIMAL_SIZE_OFFSET, minimalSize) == false ||
        minimalSize >= diagnostics::FATAL_PACKET_MINIMAL_CAPACITY ||
        ReadField(bytes, diagnostics::FATAL_PACKET_COMPLETE_SIZE_OFFSET, completeSize) == false ||
        completeSize >= diagnostics::FATAL_PACKET_COMPLETE_CAPACITY)
    {
        outRecord.Reason = "layout-mismatch";
        return;
    }
    bool isMinimalTruncated = false;
    const std::string_view minimal =
        TrimReport(ViewBytes(bytes, diagnostics::FATAL_PACKET_MINIMAL_TEXT_OFFSET, minimalSize), isMinimalTruncated);
    AssertionRecord record;
    if (ParseSiteLine(minimal, record) == false)
    {
        outRecord.Reason = "unreadable";
        return;
    }
    record.IsReportTruncated = isMinimalTruncated;
    if (isCompleteReady == true &&
        ParseCompleteReport(ViewBytes(bytes, diagnostics::FATAL_PACKET_COMPLETE_TEXT_OFFSET, completeSize), record) ==
            true)
    {
        record.State = EvidenceState::Available;
        outRecord = record;
        return;
    }
    record.State = EvidenceState::Partial;
    record.Reason = isCompleteReady == true ? "unreadable-report" : "interrupted";
    outRecord = record;
}

void DecodeBreadcrumbs(BorrowedView<const uint8> bytes, BreadcrumbWindow& outWindow) noexcept
{
    namespace logging = foundation::logging;
    outWindow.State = EvidenceState::Unavailable;
    outWindow.Reason = {};
    outWindow.Count = 0;
    outWindow.OmittedByLimit = 0;
    outWindow.Interrupted = 0;
    if (bytes.IsValid() == false || bytes.IsEmpty() == true)
    {
        outWindow.Reason = "uncaptured";
        return;
    }
    if (bytes.GetSize() != logging::BREADCRUMB_SLOT_COUNT * logging::BREADCRUMB_SLOT_SIZE)
    {
        outWindow.Reason = "layout-mismatch";
        return;
    }
    usize stable = 0;
    for (usize slot = 0; slot < logging::BREADCRUMB_SLOT_COUNT; ++slot)
    {
        const usize base = slot * logging::BREADCRUMB_SLOT_SIZE;
        uint64 generation = 0;
        BreadcrumbRecord record;
        uint16 messageSize = 0;
        if (ReadField(bytes, base + logging::BREADCRUMB_GENERATION_OFFSET, generation) == false || generation == 0)
        {
            continue;
        }
        if ((generation & 1u) != 0u)
        {
            ++outWindow.Interrupted;
            continue;
        }
        if (ReadField(bytes, base + logging::BREADCRUMB_SEQUENCE_OFFSET, record.Sequence) == false ||
            ReadField(bytes, base + logging::BREADCRUMB_TICKS_OFFSET, record.Ticks) == false ||
            ReadField(bytes, base + logging::BREADCRUMB_CATEGORY_OFFSET, record.CategoryId) == false ||
            ReadField(bytes, base + logging::BREADCRUMB_MESSAGE_SIZE_OFFSET, messageSize) == false ||
            messageSize > logging::BREADCRUMB_MESSAGE_CAPACITY)
        {
            ++outWindow.Interrupted;
            continue;
        }
        record.Level = bytes[base + logging::BREADCRUMB_LEVEL_OFFSET];
        record.Message = ViewBytes(bytes, base + logging::BREADCRUMB_MESSAGE_OFFSET, messageSize);
        ++stable;
        // Keep the newest MAX_BREADCRUMBS by sequence, sorted oldest first.
        if (outWindow.Count == MAX_BREADCRUMBS)
        {
            if (record.Sequence < outWindow.Records[0].Sequence)
            {
                continue;
            }
            for (usize i = 1; i < MAX_BREADCRUMBS; ++i)
            {
                outWindow.Records[i - 1] = outWindow.Records[i];
            }
            --outWindow.Count;
        }
        usize position = outWindow.Count;
        while (position > 0 && outWindow.Records[position - 1].Sequence > record.Sequence)
        {
            outWindow.Records[position] = outWindow.Records[position - 1];
            --position;
        }
        outWindow.Records[position] = record;
        ++outWindow.Count;
    }
    outWindow.OmittedByLimit = stable - outWindow.Count;
    if (outWindow.Count == 0)
    {
        outWindow.State = outWindow.Interrupted == 0 ? EvidenceState::Empty : EvidenceState::Partial;
        outWindow.Reason = outWindow.Interrupted == 0 ? std::string_view{} : std::string_view{"interrupted"};
        return;
    }
    const bool isReduced = outWindow.OmittedByLimit != 0 || outWindow.Interrupted != 0;
    outWindow.State = isReduced == true ? EvidenceState::Partial : EvidenceState::Available;
    outWindow.Reason = outWindow.Interrupted != 0 ? std::string_view{"interrupted"}
                       : isReduced == true        ? std::string_view{"count-limit"}
                                                  : std::string_view{};
}

bool IsAllowlistedOperation(std::string_view operation) noexcept
{
    return FindAllowlisted(operation, OPERATIONS).empty() == false;
}

bool FormatOperationRecord(std::string_view operation,
                           uint64 attempt,
                           OperationPhase phase,
                           OperationRecordText& outText) noexcept
{
    outText.Clear();
    if (IsAllowlistedOperation(operation) == false)
    {
        return false;
    }
    foundation::StaticArray<char, MAX_DECIMAL_DIGITS + 1> digits{};
    usize count = 0;
    do
    {
        digits[count++] = static_cast<char>('0' + attempt % DECIMAL_BASE);
        attempt /= DECIMAL_BASE;
    } while (attempt != 0);
    foundation::StaticArray<char, MAX_DECIMAL_DIGITS + 1> ordered{};
    for (usize i = 0; i < count; ++i)
    {
        ordered[i] = digits[count - 1 - i];
    }
    const bool isFormatted =
        outText.TryAppend("operation=") == foundation::StringStatus::Ok &&
        outText.TryAppend(operation) == foundation::StringStatus::Ok &&
        outText.TryAppend(" attempt=") == foundation::StringStatus::Ok &&
        outText.TryAppend(std::string_view(ordered.GetData(), count)) == foundation::StringStatus::Ok &&
        outText.TryAppend(" phase=") == foundation::StringStatus::Ok &&
        outText.TryAppend(PHASES[static_cast<usize>(phase)]) == foundation::StringStatus::Ok;
    if (isFormatted == false)
    {
        outText.Clear();
    }
    return isFormatted;
}

bool WriteManifest(const CrashEvidence& evidence, BorrowedView<char> output, usize& outSize) noexcept
{
    if (output.IsValid() == false || output.GetSize() < MAX_MANIFEST_BYTES)
    {
        return false;
    }
    const BorrowedView<char> bounded(output.GetDataOrNull(), MAX_MANIFEST_BYTES);
    PreparedReport report;
    for (usize first = 0; first <= evidence.Breadcrumbs.Count; ++first)
    {
        PrepareReport(evidence, first, report);
        JsonWriter writer(bounded);
        WriteManifestJson(report, writer);
        if (writer.HasOverflowed() == false)
        {
            outSize = writer.GetSize();
            return true;
        }
    }
    return false;
}

bool ParseEventIdentity(std::string_view annotation, EventIdentity& outIdentity) noexcept
{
    constexpr std::string_view RESERVED_TAG_PREFIX = "ludus.";
    outIdentity = EventIdentity{};
    if (annotation.size() > MAX_EVENT_ANNOTATION_BYTES)
    {
        return false;
    }
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError error;
    if (document.Read(annotation, error) != foundation::parsing::ParseStatus::Ok || document.Root().Object() == false)
    {
        return false;
    }
    const foundation::parsing::JsonValue root = document.Root();
    std::string_view text;
    // A value that does not fit is dropped whole: a truncated release would name a different release.
    if (root.Get("release").String(text) == true)
    {
        (void)outIdentity.Release.TryAssign(text);
    }
    if (root.Get("environment").String(text) == true)
    {
        (void)outIdentity.Environment.TryAssign(text);
    }
    const foundation::parsing::JsonValue tags = root.Get("tags");
    if (tags.Object() == true)
    {
        for (usize i = 0; i < tags.MemberCount() && outIdentity.TagCount < MAX_EVENT_TAGS; ++i)
        {
            std::string_view key;
            foundation::parsing::JsonValue value;
            if (tags.MemberAt(i, key, value) == false || value.String(text) == false ||
                key.starts_with(RESERVED_TAG_PREFIX) == true)
            {
                continue;
            }
            EventTag& tag = outIdentity.Tags[outIdentity.TagCount];
            if (tag.Key.TryAssign(key) == foundation::StringStatus::Ok &&
                tag.Value.TryAssign(text) == foundation::StringStatus::Ok)
            {
                ++outIdentity.TagCount;
            }
            else
            {
                tag = EventTag{};
            }
        }
    }
    return true;
}

bool WriteSentryEvent(const CrashEvidence& evidence, BorrowedView<uint8> output, usize& outSize) noexcept
{
    if (output.IsValid() == false || output.GetSize() < MAX_EVENT_BYTES)
    {
        return false;
    }
    const BorrowedView<uint8> bounded(output.GetDataOrNull(), MAX_EVENT_BYTES);
    PreparedReport report;
    for (usize first = 0; first <= evidence.Breadcrumbs.Count; ++first)
    {
        PrepareReport(evidence, first, report);
        MessagePackWriter writer(bounded);
        WriteSentryEventPack(report, evidence.Identity, writer);
        if (writer.HasOverflowed() == false)
        {
            outSize = writer.GetSize();
            return true;
        }
    }
    return false;
}
} // namespace ludus::editor::crash_diagnostics
