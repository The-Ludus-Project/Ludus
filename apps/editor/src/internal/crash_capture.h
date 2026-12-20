#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>

namespace ludus::editor
{
/// Scope the classification to the process capturing the dump, independently of upload consent.
enum class CrashPurpose : foundation::uint8
{
    Normal,
    Qualification,
};

/// Private native adapter. All strings are borrowed for the call; initialization copies them.
/// Call once on the main thread before QApplication. It captures locally even without an endpoint.
/// Failure leaves the editor usable. It installs OS crash capture, not C++ exception handling.
/// `locator` is an encoded crash_diagnostics::Locator, copied into process-lifetime storage and published to the
/// handler as an annotation; an empty view publishes none. The handler's postprocessor writes the report's
/// diagnostic attachments under `<databasePath>/diagnostics`; a missing locator or directory only removes them.
bool StartCrashCapture(const char* handlerPath,
                       const char* databasePath,
                       const char* uploadUrl,
                       const char* eventJson,
                       foundation::BorrowedView<const foundation::uint8> locator,
                       bool canUpload,
                       CrashPurpose purpose) noexcept;
/// Change the database's upload permission from healthy main-thread code. An in-flight request may finish.
bool SetCrashUploadsEnabled(const char* databasePath, bool canUpload) noexcept;
/// Read counts without exposing upstream containers. Outputs are preserved on failure.
bool ReadCrashReportCounts(const char* databasePath,
                           foundation::usize& outPending,
                           foundation::usize& outUploaded) noexcept;
/// Resolve the real executable before Qt initialization. Output is a null-terminated UTF-8 path.
/// Returns false without modifying output if it does not fit.
bool ReadCrashExecutablePath(char* outPath, foundation::usize capacity) noexcept;
} // namespace ludus::editor
