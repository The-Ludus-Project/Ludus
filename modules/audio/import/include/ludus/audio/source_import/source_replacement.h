#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/audio/audio_source.h>
#include <ludus/audio/source_import/message.h>
#include <ludus/content/content.h>

#include <span>
#include <string_view>

/// Host-side registration of audio sources in a Content catalog.
namespace ludus::audio::source_import
{
/// Directory reserved for revisions with a saved MIDI recipe, relative to the content root.
inline constexpr std::string_view MIDI_SOURCE_DIRECTORY = "sources/midi/";

/// Work phases shared by every importer, in the order they run.
enum class ImportStage : foundation::uint8
{
    Reading,    ///< Capture the chosen inputs.
    Resolving,  ///< Load the catalog, the saved recipe and instruments.
    Rendering,  ///< Produce the candidate audio.
    Validating, ///< Check every definition that uses the source.
    Checking,   ///< Confirm that no consulted input changed.
    Publishing, ///< Stage immutable files, then switch the catalog.
};
/// Lowercase English name for command output and logs, with static lifetime.
[[nodiscard]] std::string_view GetStageName(ImportStage stage) noexcept;

/// Steps finished within one stage.
struct ImportProgress final
{
    ImportStage Stage = ImportStage::Reading; ///< Current phase.
    foundation::uint32 CompletedSteps = 0;    ///< At most TotalSteps.
    foundation::uint32 TotalSteps = 0;        ///< Zero when the phase has nothing to visit.
};

/// Result of one import operation. Every failure before publication keeps the active catalog.
struct ImportOutcome final
{
    ludus::content::Status Result =
        ludus::content::Status::Ok;           ///< Conflict means that retrying with current inputs can succeed.
    ImportStage Stage = ImportStage::Reading; ///< Phase that stopped.
    ImportMessage Message;                    ///< Cause and next step. Empty on success.
    ImportMessage Guidance;                   ///< Extra advice when a different source file is the repair.
    ludus::content::ResourcePath Candidate;   ///< Staged source left unreferenced by a failed catalog switch.
};

/// Synchronous hooks borrowed for one call. A null hook is skipped.
struct ImportCallbacks final
{
    /// Caller-owned state passed to every hook.
    void* ContextOrNull = nullptr;
    /// Thread-safe cancellation poll.
    bool (*IsCancelledOrNull)(void* contextOrNull) noexcept = nullptr;
    /// Receive progress on the importing thread.
    void (*ReportProgressOrNull)(void* contextOrNull, const ImportProgress& progress) noexcept = nullptr;
    /// Compare captured inputs outside the catalog with their current revision, just before
    /// publication. Any result other than Ok stops the import and is returned to the caller.
    ImportOutcome (*RecheckInputsOrNull)(void* contextOrNull) noexcept = nullptr;
    /// Claim the publication boundary. Return false when cancellation won the race.
    bool (*TryBeginPublicationOrNull)(void* contextOrNull) noexcept = nullptr;
};

/// How a catalog row obtained its audio, which decides what may replace it.
enum class SourceOrigin : foundation::uint8
{
    File, ///< Imported audio file.
    Midi, ///< Rendered from a saved recipe below MIDI_SOURCE_DIRECTORY.
};

/// One immutable file of a candidate revision. The bytes are borrowed through Publish.
struct CandidateFile final
{
    ludus::content::ResourcePath Path;       ///< Content-root-relative destination named by its content.
    std::span<const foundation::uint8> Data; ///< At most the Content save limit.
};

/// One attempt to add or replace an audio source, shared by the editor and headless tools.
///
/// Call Begin, Validate and Publish in that order from one worker. Begin captures the catalog
/// revision. Publish rechecks every consulted revision, stages the files and switches the catalog
/// with a digest compare-and-swap. Sound and Music documents are never rewritten. Earlier revisions
/// stay on disk, so existing leases keep playing them.
/// See docs/architecture/midi.md, "Reproducible publication".
class SourceReplacement final
{
public:
    /// Create an attempt without a target.
    SourceReplacement() noexcept = default;
    /// The attempt owns captured catalog state and cannot be copied.
    SourceReplacement(const SourceReplacement&) = delete;
    /// The attempt owns captured catalog state and cannot be assigned.
    SourceReplacement& operator=(const SourceReplacement&) = delete;

    /// Capture the catalog and check that the ID can hold this kind of source.
    /// @param root Trusted existing content directory in UTF-8, copied.
    /// @param id Stable resource ID, copied.
    /// @param origin Provenance of the new revision. A row keeps its origin for life.
    /// @param expectedCatalogOrNull Digest the caller last displayed. A different or missing catalog is a Conflict.
    /// @return Ok also for a root without a catalog, which Publish then creates.
    [[nodiscard]] ImportOutcome Begin(std::string_view root,
                                      std::string_view id,
                                      SourceOrigin origin,
                                      const ludus::content::Digest* expectedCatalogOrNull = nullptr) noexcept;
    /// Borrow the row being replaced, or null for a new ID. Valid until the next Begin or destruction.
    [[nodiscard]] const ludus::content::Resource* FindActive() const noexcept;
    /// Check every saved Sound and Music definition against the inspected candidate.
    /// @param info Format and length of the candidate audio.
    /// @param callbacks Cancellation and progress, in the calling thread.
    /// @pre Begin succeeded.
    [[nodiscard]] ImportOutcome Validate(const SourceInfo& info, const ImportCallbacks& callbacks = {}) noexcept;
    /// Stage the candidate files in order, then point the ID at one of them.
    /// An existing file is reused only when its bytes are identical.
    /// @param files Complete immutable revision. Put a completion marker last.
    /// @param activeIndex File that the catalog row names.
    /// @param callbacks Cancellation, progress, final input check and publication claim, in the calling thread.
    /// @pre Validate succeeded for the same candidate.
    [[nodiscard]] ImportOutcome Publish(std::span<const CandidateFile> files,
                                        foundation::usize activeIndex,
                                        const ImportCallbacks& callbacks = {}) noexcept;

private:
    /// @cond INTERNAL
    struct Dependency final
    {
        foundation::usize EntryIndex = 0;
        ludus::content::Digest Revision;
    };
    [[nodiscard]] ImportOutcome validateSound(const ludus::content::Resource& dependent,
                                              std::string_view document,
                                              const SourceInfo& info,
                                              const ImportCallbacks& callbacks) noexcept;
    [[nodiscard]] ImportOutcome validateMusic(const ludus::content::Resource& dependent,
                                              std::string_view document,
                                              const SourceInfo& info) noexcept;
    [[nodiscard]] ImportOutcome validateScore(const ludus::content::Resource& dependent,
                                              std::string_view document,
                                              const SourceInfo& info) noexcept;
    [[nodiscard]] ImportOutcome describeShortLoop(const ludus::content::Resource& dependent,
                                                  const SourceInfo& info,
                                                  foundation::uint64 loopEnd) const noexcept;
    [[nodiscard]] ludus::content::Status
    inspectPeer(std::string_view id, SourceInfo& outInfo, ludus::content::Digest& outRevision) const noexcept;
    [[nodiscard]] ludus::content::Status addDependency(std::string_view id,
                                                       const ludus::content::Digest& revision) noexcept;
    [[nodiscard]] ImportOutcome checkRevisions(const ImportCallbacks& callbacks) const noexcept;
    [[nodiscard]] ImportOutcome makeCatalog(std::string_view path, ludus::content::Bytes& outBytes) const noexcept;
    [[nodiscard]] ImportOutcome stageFile(const CandidateFile& file) const noexcept;

    ludus::content::Text<ludus::content::MAX_ROOT_BYTES> mRoot;
    ludus::content::ResourceId mId;
    ludus::content::Catalog mCatalog;
    ludus::content::Digest mCatalogRevision;
    foundation::Array<Dependency> mDependencies;
    bool mHasCatalog = false;
    /// @endcond
};
} // namespace ludus::audio::source_import
