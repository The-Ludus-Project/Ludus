#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/localization/locale_publication.hpp>

#include <ludus/content/content.h>

#include <string_view>

namespace ludus::localization
{
namespace detail
{
struct LocalizedContentIndex;
}

/// Required resource type when resolving a cooked localized asset.
enum class LocalizedAssetKind : uint8
{
    AudioSource, ///< Encoded audio bytes.
    Image,       ///< Encoded image bytes.
    Movie,       ///< Encoded movie bytes.
    Font,        ///< Encoded font bytes.
};

/// @brief An exact cooked asset lookup. String views are borrowed for the call to ReadAsset.
struct LocalizedAssetSelection final
{
    std::string_view Identity; ///< Stable authored asset ID.
    std::string_view Locale;   ///< Requested locale before explicit fallback.
    LocalizedAssetKind Kind{}; ///< Required resource kind.
};

/// A selected localized asset. The provider locale borrows its index's lifetime.
struct LocalizedAssetRevision final
{
    std::string_view ProviderLocale; ///< Actual asset locale after explicit fallback.
    uint64 Revision{};               ///< Nonzero authored asset revision.
};

/// @brief Immutable index of a verified cooked localization release.
/// Copies share the decoded index. Borrowed views require an index copy that
/// retains their generation. This owner performs synchronous Content reads.
class LocalizedContent final
{
public:
    /// Creates an empty index.
    LocalizedContent() noexcept = default;
    /// Retains the same verified revision.
    LocalizedContent(const LocalizedContent&) noexcept = default;
    /// Retains the new verified revision.
    LocalizedContent& operator=(const LocalizedContent&) noexcept = default;
    /// Releases the retained index.
    ~LocalizedContent() noexcept = default;

    /// @brief Loads localized-content.json from a trusted package root and validates its exact digest.
    /// @param root Trusted cooked release directory.
    /// @param expected Digest from the verified release completion manifest.
    /// @param releaseRevision Nonzero application identity also used when publishing its text catalogs.
    /// Replaces the index only on success. Already active dialogue retains its old index.
    [[nodiscard]] content::Status
    Open(std::string_view root, const content::Digest& expected, uint64 releaseRevision) noexcept;

    /// @brief Loads verified bytes for one exact asset ID, requested locale and expected kind.
    /// Uses the cooked fallback choice. Failure preserves both outputs. outRevision's locale
    /// borrows the current index. Do I/O off render and audio callback threads.
    [[nodiscard]] content::Status ReadAsset(std::string_view root,
                                            const LocalizedAssetSelection& selection,
                                            content::Bytes& outBytes,
                                            LocalizedAssetRevision& outRevision) const& noexcept;
    /// Deleted because a temporary can own the asset revision's locale storage.
    [[nodiscard]] content::Status ReadAsset(std::string_view root,
                                            const LocalizedAssetSelection& selection,
                                            content::Bytes& outBytes,
                                            LocalizedAssetRevision& outRevision) const&& = delete;

private:
    foundation::SharedPtr<const detail::LocalizedContentIndex> mIndex;
    friend class DialoguePlayback;
};

/// Metadata pinned for the active line. Views expire when that line ends.
struct DialogueLineInfo final
{
    std::string_view Line;           ///< Stable semantic line ID chosen by the narrative owner.
    std::string_view Speaker;        ///< Stable speaker ID from the cooked line.
    std::string_view SubtitleLocale; ///< Actual subtitle provider locale.
    uint64 SubtitleSourceRevision{}; ///< Source wording/context revision of the approved subtitle.
    uint64 SubtitleRevision{};       ///< Selected translation revision (source revision for source text).
    LocalizedAssetRevision Voice;    ///< Selected recording, or empty if voice is disabled.
    uint64 VoiceFrames{};            ///< Frame count in the selected recording, or zero if voice is disabled.
    uint32 VoiceRate{};              ///< Recording frames per second, or zero if voice is disabled.
    bool HasTimedCues{};             ///< True if the recording/subtitle pair has a validated cue profile.
};

/// @brief Inputs borrowed for the call that begins a dialogue line.
struct DialogueLineSelection final
{
    std::string_view Line;        ///< Stable semantic line ID chosen by the narrative owner.
    std::string_view VoiceLocale; ///< Independently requested voice locale, ignored when voice is disabled.
    bool IsVoiceEnabled{};        ///< Whether to acquire the line's voice recording.
    uint64 ViewRevision{};        ///< Nonzero application revision of the inputs to subtitle preparation.
};

/// @brief Coordinates one active dialogue line on the presentation owner thread.
/// Holds the selected recording and prepared subtitle together until EndLine.
/// The application owns audio playback, gameplay timing and publication of
/// subsequent subtitle preferences. No method is intended for an audio callback.
class DialoguePlayback final
{
public:
    /// Creates an idle playback coordinator.
    DialoguePlayback() noexcept = default;
    /// Releases any active recording and subtitle leases.
    ~DialoguePlayback() noexcept = default;

    /// @brief Pins a line using the currently published subtitle catalogs and independent voice locale.
    /// The descriptor and arguments in subtitle must describe the line's cooked
    /// whole-line message. A voice-disabled line still prepares its complete subtitle.
    /// An active line returns Conflict. Any other failure leaves playback idle.
    [[nodiscard]] content::Status BeginLine(const LocalizedContent& cooked,
                                            std::string_view root,
                                            const DialogueLineSelection& selection,
                                            LocalizationContext& inoutSubtitles,
                                            const VisibleMessage& subtitle) noexcept;

    /// Returns pinned metadata, or an empty record when idle. Views last until EndLine.
    [[nodiscard]] DialogueLineInfo GetLine() const& noexcept;
    /// Deleted because a temporary owns the metadata's storage.
    [[nodiscard]] DialogueLineInfo GetLine() const&& = delete;
    /// Returns pinned encoded WAV bytes, empty when idle or voice-disabled. Valid until EndLine.
    [[nodiscard]] foundation::BorrowedView<const uint8> GetVoiceBytes() const& noexcept;
    /// Deleted because a temporary owns the voice bytes.
    [[nodiscard]] foundation::BorrowedView<const uint8> GetVoiceBytes() const&& = delete;
    /// @brief Returns the cue at a recording-relative playback frame, or the whole-line subtitle.
    /// With no validated alignment, disabled voice, or a gap in cue timing, the
    /// complete subtitle is available at every frame. Idle preserves outText.
    [[nodiscard]] Status GetSubtitle(uint64 voiceFrame, ResolvedText& outText) const& noexcept;
    /// Deleted because a temporary owns the text's lease.
    [[nodiscard]] Status GetSubtitle(uint64 voiceFrame, ResolvedText& outText) const&& = delete;
    /// Releases the selection, allowing the next line to use the latest published locale.
    void EndLine() noexcept;

private:
    /// @cond INTERNAL
    struct Cue final
    {
        uint64 Start;
        uint64 End;
    };
    /// @endcond
    LocalizedContent mContent;
    LocalizationSnapshot mSubtitles;
    content::Bytes mVoice;
    foundation::Array<Cue> mCues;
    DialogueLineInfo mLine;
};
} // namespace ludus::localization
