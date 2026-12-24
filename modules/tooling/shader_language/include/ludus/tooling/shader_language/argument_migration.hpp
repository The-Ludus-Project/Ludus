#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/tooling/shader_language/diagnostic.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>
#include <ludus/tooling/shader_language/status.hpp>

#include <string_view>

/// @file
/// Rewrites positional and marked call arguments as directional bindings; see "Argument migration"
/// in docs/modules/tooling/shader-language.md.
namespace ludus::tooling::shader_language
{
/// Who may change a source file.
enum class SourceOwner : foundation::uint8
{
    /// The migration may edit the file.
    Author,
    /// A generator writes the file; an edit would be lost.
    Generator,
    /// Another package, such as the SDK, provides the file.
    External,
};

/// Why PlanArgumentMigration left something unchanged.
enum class MigrationIssue : foundation::uint8
{
    /// A program does not check, so its calls cannot be resolved.
    ProgramErrors,
    /// The name without its prefix is already a parameter of the function.
    NameCollision,
    /// The name without its prefix already means something else in the function.
    NameCapture,
    /// The name without its prefix is a keyword, a macro or reserved by the generated Slang.
    ReservedName,
    /// A macro writes the text, so an edit would change its other uses.
    MacroText,
    /// The text is compiled in no given program: an inactive `#if` group or an unused template.
    InactiveCode,
    /// Code outside the given programs calls the function by the parameter's name, or may do so.
    UnavailableCaller,
    /// The given programs resolve the same text differently.
    AmbiguousText,
    /// A generator owns the file.
    GeneratedFile,
    /// Another package owns the file.
    ExternalFile,
    /// The edited programs did not check the same way, so the edits were withdrawn.
    VerificationFailed,
};

/// @brief Something the migration left unchanged, and what the author can do about it.
struct MigrationNote final
{
    /// Why.
    MigrationIssue Issue = MigrationIssue::ProgramErrors;
    /// The place; its line and column are one-based.
    SourceLocation Location;
    /// Explanation with the owner or the manual fix.
    DiagnosticMessage Message;
};

/// What an edit of the migration changes.
enum class MigrationEditKind : foundation::uint8
{
    /// A parameter's declaration, a use in its function's body, or a caller's label.
    ParameterName,
    /// The label, operator or mark of a call argument.
    ArgumentBinding,
};

/// @brief One text replacement of the migration.
struct MigrationEdit final
{
    /// What it changes.
    MigrationEditKind Kind = MigrationEditKind::ArgumentBinding;
    /// The replacement.
    TextEdit Edit;
};

/// Options of PlanArgumentMigration.
struct MigrationOptions final
{
    /// @brief Drop the `out` and `inout` prefixes of parameter names, with their uses and labels.
    ///
    /// ArgumentRule::Directional reports a prefix as a style finding. Leave this unset to rewrite
    /// calls alone.
    bool ShouldRenameParameters = false;
    /// @brief The programs include every caller of the functions declared in `.luslh` headers.
    ///
    /// When false, parameters of those functions keep their names. A `.lusl` module cannot be
    /// included, so its own functions are always complete.
    bool AreHeaderCallersKnown = false;
    /// Owner of each request file; files past the end belong to the author.
    foundation::BorrowedView<const SourceOwner> Owners;
};

/// @brief Output of PlanArgumentMigration.
struct MigrationPlan final
{
    /// Final outcome.
    Status Outcome = Status::InvalidRequest;
    /// Edits ordered by file and offset. They do not overlap; an insertion comes before a replacement
    /// at the same offset.
    foundation::Array<MigrationEdit> Edits;
    /// What stays unchanged and why, ordered by file and offset.
    foundation::Array<MigrationNote> Notes;
    /// Calls whose arguments the edits rewrite.
    foundation::usize RewrittenCallCount = 0;
    /// Parameter declarations the edits rename.
    foundation::usize RenamedParameterCount = 0;
};

/// @brief Plan the rewrite of every call with an `out` or `inout` parameter as directional bindings.
///
/// Each argument the call supplies becomes `name = input`, `name => output` or `name <=> state`, with
/// the name and direction of the parameter the checker resolved. A label with the prefix that its
/// parameter's name lost, as in a project copied before the SDK renamed it, gets the current name.
/// Expressions, their order, comments and omitted defaults stay as written, and calls with inputs
/// only are not changed. The plan is
/// checked before it is returned: the edited programs must resolve every argument to the same
/// parameter. Planning again after applying the edits gives none.
///
/// Deterministic, reentrant, and performs no filesystem access.
/// @param programs The programs to migrate together. All must have the same `Files` view; a file read
/// by several programs is edited once.
/// @param options What to rename and which files may change.
/// @param outPlan Receives the edits and notes; any previous contents are replaced.
/// @return Ready, OutOfMemory (with an empty plan), or InvalidRequest for no programs or different
/// `Files` views. A program with errors is Ready with a note.
[[nodiscard]] Status PlanArgumentMigration(foundation::BorrowedView<const PreprocessRequest> programs,
                                           const MigrationOptions& options,
                                           MigrationPlan& outPlan) noexcept;

/// @brief Apply the edits of `plan` that target file `fileIndex` to its text.
/// @param plan A Ready plan.
/// @param fileIndex Index of the file in the request the plan was made from.
/// @param text The text of that file, unchanged since the plan was made.
/// @param outText Receives the edited text; cleared when the result is not Ready.
/// @return Ready, OutOfMemory, or InvalidRequest when an edit lies outside `text`.
[[nodiscard]] Status ApplyMigration(const MigrationPlan& plan,
                                    foundation::usize fileIndex,
                                    std::string_view text,
                                    foundation::Array<char>& outText) noexcept;

/// @brief True when the leading comment of `text` says that a generator wrote it.
///
/// Recognizes `// Generated` on the first line, which every LUSL generator of the engine writes.
[[nodiscard]] bool IsGeneratedSource(std::string_view text) noexcept;

/// The stable name of `issue`, such as `name-collision`.
[[nodiscard]] std::string_view GetMigrationIssueName(MigrationIssue issue) noexcept;
} // namespace ludus::tooling::shader_language
