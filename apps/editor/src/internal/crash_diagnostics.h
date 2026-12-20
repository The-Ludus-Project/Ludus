#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

// Crash diagnostics shared by the crash handler's postprocessor and later user-submitted reports.
//
// The failing process only publishes where its evidence lives (a locator). A separate process reads the fatal
// packet and log breadcrumbs from a frozen snapshot, decodes them, applies the field allowlist, size limits and
// redaction below, and serializes the result. Nothing here runs on a failing thread. The contract (fields, states,
// limits and redaction rules) is documented in docs/development/diagnostics.md#crash-diagnostics-manifest.
//
// Thanks to Wei Xu, Ling Huang, Armando Fox, David Patterson and Michael I. Jordan, "Detecting Large-Scale System
// Problems by Mining Console Logs", SOSP 2009, section 2.1: https://www.linghuang.org/research/log_sosp.pdf .
// Breadcrumbs are associated with an assertion through observed identifiers (operation and attempt), not time
// proximity. Thanks to Helen Nissenbaum, "Privacy as Contextual Integrity", Washington Law Review 79(1), 2004:
// https://digitalcommons.law.uw.edu/wlr/vol79/iss1/10/ . The default payload carries only fields whose purpose is
// crash triage, and omits free text whose fragments could together reveal project context.
namespace ludus::editor::crash_diagnostics
{
using foundation::int64;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Manifest format name written in every manifest.
inline constexpr std::string_view MANIFEST_FORMAT = "ludus.crash-diagnostics";
/// Manifest version. Increment it whenever a field, state or limit changes meaning.
inline constexpr uint32 MANIFEST_VERSION = 1u;
/// Maximum serialized manifest bytes. Oldest breadcrumbs are dropped first to fit.
inline constexpr usize MAX_MANIFEST_BYTES = 16384u;
/// Maximum serialized Sentry event bytes. Oldest breadcrumbs are dropped first to fit.
inline constexpr usize MAX_EVENT_BYTES = 16384u;
/// Most recent breadcrumbs retained in a report.
inline constexpr usize MAX_BREADCRUMBS = 32u;
/// Maximum retained assertion message bytes after redaction.
inline constexpr usize MAX_MESSAGE_BYTES = 512u;
/// Maximum retained bytes of a source file, function or expression.
inline constexpr usize MAX_SITE_TEXT_BYTES = 256u;
/// Maximum bytes of one build identity field.
inline constexpr usize MAX_IDENTITY_BYTES = 64u;
/// Maximum bytes of an operation identifier.
inline constexpr usize MAX_OPERATION_BYTES = 32u;
/// Attempts of other operations listed for disambiguation.
inline constexpr usize MAX_OTHER_ATTEMPTS = 8u;
/// Maximum bytes of a formatted operation breadcrumb.
inline constexpr usize MAX_OPERATION_RECORD_BYTES = 96u;
/// Fixed Sentry grouping inputs for explicitly marked crash tests, shared by both event encodings.
inline constexpr const char* QUALIFICATION_ENVIRONMENT = "qualification";
inline constexpr const char* QUALIFICATION_FINGERPRINT = "ludus-qualification";
inline constexpr const char* DEFAULT_FINGERPRINT = "{{ default }}";
/// Maximum bytes of the reporting process's `sentry` annotation that are parsed.
inline constexpr usize MAX_EVENT_ANNOTATION_BYTES = 4096u;
/// Maximum annotation tags carried into the Sentry event.
inline constexpr usize MAX_EVENT_TAGS = 8u;
/// Maximum bytes of an event release or environment (Sentry's release length limit).
inline constexpr usize MAX_EVENT_IDENTITY_BYTES = 200u;
/// Maximum bytes of an event tag key (Sentry's tag key length limit).
inline constexpr usize MAX_EVENT_TAG_KEY_BYTES = 32u;
/// Maximum bytes of an event tag value (Sentry's tag value length limit).
inline constexpr usize MAX_EVENT_TAG_VALUE_BYTES = 200u;

/// Attachment written next to the minidump: the versioned JSON manifest.
inline constexpr std::string_view MANIFEST_FILE_NAME = "ludus-crash-diagnostics.json";
/// Attachment Sentry's ingestion merges into the minidump event (MessagePack).
inline constexpr std::string_view SENTRY_EVENT_FILE_NAME = "__sentry-event";
/// Directory below the report database that holds the handler's pending attachments.
inline constexpr std::string_view ATTACHMENT_DIRECTORY_NAME = "diagnostics";
/// Crashpad annotation name of the locator.
inline constexpr std::string_view LOCATOR_ANNOTATION_NAME = "ludus.crash-diagnostics";
/// Log category of operation breadcrumbs.
inline constexpr std::string_view OPERATION_CATEGORY_NAME = "Editor.Operation";

/// Identifies an encoded locator ("LUDL" read as a little-endian uint32).
inline constexpr uint32 LOCATOR_MAGIC = 0x4C44554Cu;
/// Locator encoding version.
inline constexpr uint32 LOCATOR_VERSION = 1u;
/// Encoded locator size in bytes.
inline constexpr usize LOCATOR_SIZE = 256u;

/// Build identity text, bounded to MAX_IDENTITY_BYTES.
using IdentityText = foundation::StaticString<MAX_IDENTITY_BYTES>;
/// Encoded locator bytes.
using LocatorBytes = foundation::StaticArray<uint8, LOCATOR_SIZE>;

/// Where a process's evidence lives, published once at healthy startup.
struct Locator
{
    uint64 FatalPacketAddress = 0;
    uint64 FatalPacketSize = 0;
    uint64 BreadcrumbAddress = 0;
    uint64 BreadcrumbSize = 0;
    /// FoundationTime monotonic nanoseconds sampled with StartUnixMicroseconds.
    uint64 StartTicks = 0;
    /// Wall-clock microseconds since the Unix epoch sampled with StartTicks; 0 when unavailable.
    uint64 StartUnixMicroseconds = 0;
    bool IsSourceModified = false;
    IdentityText Component;
    IdentityText Revision;
    IdentityText Flavor;
};

/// Encode a locator field by field in little-endian order. Identity text longer than its field is truncated.
void EncodeLocator(const Locator& locator, LocatorBytes& outBytes) noexcept;
/// Decode a locator. Returns false, leaving outLocator unchanged, for a wrong magic, version or size.
[[nodiscard]] bool DecodeLocator(foundation::BorrowedView<const uint8> bytes, Locator& outLocator) noexcept;

/// Completeness of one evidence section.
enum class EvidenceState : uint8
{
    Available,   ///< Complete and within limits.
    Partial,     ///< Present, but interrupted, truncated or reduced by a limit.
    Empty,       ///< Read successfully; contains no records.
    Unavailable, ///< Not captured, not committed, or not decodable.
};

/// Assertion fields decoded from a frozen fatal packet. Views refer to the packet bytes.
struct AssertionRecord
{
    EvidenceState State = EvidenceState::Unavailable;
    /// Why State is Unavailable or Partial; empty otherwise.
    std::string_view Reason;
    std::string_view Kind;
    uint64 Thread = 0;
    std::string_view File;
    uint32 Line = 0;
    std::string_view Expression;
    std::string_view Function;
    std::string_view Message;
    std::string_view Revision;
    std::string_view Flavor;
    /// The report writer marked the text as truncated.
    bool IsReportTruncated = false;
};

/// Decode a frozen fatal packet (ludus/foundation/base/fatal_packet.hpp). Never fails: a missing, uncommitted or
/// malformed packet yields State Unavailable with a reason, and an interrupted one yields Partial.
void DecodeFatalPacket(foundation::BorrowedView<const uint8> bytes, AssertionRecord& outRecord) noexcept;

/// One stable log breadcrumb. Message views refer to the ring bytes.
struct BreadcrumbRecord
{
    uint64 Sequence = 0;
    uint64 Ticks = 0;
    uint32 CategoryId = 0;
    uint8 Level = 0;
    std::string_view Message;
};

/// The newest stable breadcrumbs of a frozen ring, oldest first.
struct BreadcrumbWindow
{
    EvidenceState State = EvidenceState::Unavailable;
    std::string_view Reason;
    foundation::StaticArray<BreadcrumbRecord, MAX_BREADCRUMBS> Records{};
    usize Count = 0;
    /// Stable records older than the retained window.
    usize OmittedByLimit = 0;
    /// Slots whose write was interrupted; never read.
    usize Interrupted = 0;
};

/// Decode a frozen breadcrumb ring (ludus/foundation/logging/breadcrumb_storage.hpp), keeping the newest
/// MAX_BREADCRUMBS records. Never fails: a missing or malformed ring yields State Unavailable.
void DecodeBreadcrumbs(foundation::BorrowedView<const uint8> bytes, BreadcrumbWindow& outWindow) noexcept;

/// Phases of an operation record.
enum class OperationPhase : uint8
{
    Started,
    Progress,
    Finished,
    Failed,
    Cancelled,
};

/// Formatted operation breadcrumb.
using OperationRecordText = foundation::StaticString<MAX_OPERATION_RECORD_BYTES>;

/// @brief Format the structured prefix of an operation breadcrumb: `operation=<id> attempt=<n> phase=<phase>`.
///
/// Log it at Info or above in the OPERATION_CATEGORY_NAME category. Reports keep these fields only when the
/// operation is allowlisted; any text after the prefix is never included in a default report.
/// @return False, leaving outText cleared, when the operation is not an allowlisted identifier.
[[nodiscard]] bool FormatOperationRecord(std::string_view operation,
                                         uint64 attempt,
                                         OperationPhase phase,
                                         OperationRecordText& outText) noexcept;

/// True when `operation` is an allowlisted operation identifier.
[[nodiscard]] bool IsAllowlistedOperation(std::string_view operation) noexcept;

/// Event release or environment text.
using EventIdentityText = foundation::StaticString<MAX_EVENT_IDENTITY_BYTES>;

/// One event tag carried from the reporting process's annotation.
struct EventTag
{
    foundation::StaticString<MAX_EVENT_TAG_KEY_BYTES> Key;
    foundation::StaticString<MAX_EVENT_TAG_VALUE_BYTES> Value;
};

/// @brief Event identity the reporting process gives its handler as the `sentry` Crashpad annotation.
///
/// Sentry builds a minidump event from the `__sentry-event` attachment when one is present and then ignores the
/// annotation, so the handler carries these fields into the attachment.
struct EventIdentity
{
    EventIdentityText Release;
    EventIdentityText Environment;
    foundation::StaticArray<EventTag, MAX_EVENT_TAGS> Tags{};
    usize TagCount = 0;
};

/// @brief Parse a `sentry` annotation (a JSON object) into the event identity.
///
/// Keeps only a string `release`, a string `environment` and string-valued `tags`; other fields are ignored. A field
/// longer than its limit is dropped rather than truncated, as are tags past MAX_EVENT_TAGS and tags in the reserved
/// `ludus.` namespace that the handler writes itself.
/// @return False, leaving outIdentity empty, when the annotation is longer than MAX_EVENT_ANNOTATION_BYTES or is not
/// a JSON object.
[[nodiscard]] bool ParseEventIdentity(std::string_view annotation, EventIdentity& outIdentity) noexcept;

/// Everything known about one crash, before redaction and limits.
struct CrashEvidence
{
    /// False when the crashed process published no locator (for example a child process).
    bool HasLocator = false;
    Locator ProcessLocator;
    AssertionRecord Assertion;
    BreadcrumbWindow Breadcrumbs;
    /// Release, environment and tags for the Sentry event; empty when the handler received no annotation.
    EventIdentity Identity;
};

/// Serialize the JSON manifest within MAX_MANIFEST_BYTES. Returns false only if output is smaller than that.
[[nodiscard]] bool
WriteManifest(const CrashEvidence& evidence, foundation::BorrowedView<char> output, usize& outSize) noexcept;
/// Serialize the Sentry event (MessagePack) within MAX_EVENT_BYTES. Returns false only if output is smaller.
[[nodiscard]] bool
WriteSentryEvent(const CrashEvidence& evidence, foundation::BorrowedView<uint8> output, usize& outSize) noexcept;
} // namespace ludus::editor::crash_diagnostics
