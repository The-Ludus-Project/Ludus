#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <ludus/content/sprite_format/luspr.h>

#include <string_view>

/// @file
/// Validating reader of LUSPR cooked sprite atlases (Ludus::SpriteAtlas).
///
/// The reader borrows complete file bytes, checks every record before publishing a view and never allocates. Frame
/// selection is a pure function of elapsed presentation time, so a paused or replayed game chooses the same frame.
/// See docs/architecture/renderer-systems.md, "Atlas-backed sprites".
namespace ludus::content::sprite_atlas
{
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Longest text DescribeSpriteAtlasProblem writes, in bytes.
inline constexpr usize MAX_SPRITE_MESSAGE_BYTES = 255;
/// Bounded text naming a sprite atlas problem and its repair.
using SpriteMessage = foundation::StaticString<MAX_SPRITE_MESSAGE_BYTES>;

/// Outcome of a sprite atlas operation.
enum class SpriteAtlasStatus : uint8
{
    /// The operation succeeded.
    Ok,
    /// An invalid view or option.
    InvalidArgument,
    /// The bytes are not a canonical LUSPR atlas.
    Malformed,
    /// The atlas has a format version this build does not read.
    UnsupportedVersion,
    /// A count or extent exceeds the format's limits.
    LimitExceeded,
    /// A page side exceeds sprite_format::MAX_PAGE_EXTENT.
    OversizedPage,
    /// A frame rectangle and its gutter leave their page.
    FrameOutsidePage,
    /// A clip or a requested slot names a frame the atlas does not have.
    FrameUnavailable,
    /// The atlas has no clip of the requested name.
    ClipUnavailable,
    /// Memory is unavailable.
    OutOfMemory,
};

/// Where and why an atlas was rejected.
struct SpriteAtlasDiagnostic final
{
    /// The failure; Ok before one.
    SpriteAtlasStatus Status = SpriteAtlasStatus::Ok;
    /// Page, frame, clip or byte index the status concerns.
    uint32 Index = 0;
    /// The rejected value: a page side, slot or count.
    uint32 Value = 0;
    /// The limit or count that Value had to respect.
    uint32 Limit = 0;
};

/// One atlas page.
struct SpritePage final
{
    /// Width in texels.
    uint32 Width = 0;
    /// Height in texels.
    uint32 Height = 0;
    /// Width * Height * sprite_format::TEXEL_BYTES bytes, top row first; borrowed from the atlas bytes.
    foundation::BorrowedView<const uint8> Texels;
};

/// One frame: the page rectangle to draw and its place in the source cell.
struct SpriteFrame final
{
    /// Page index.
    uint32 Page = 0;
    /// Left texel in the page.
    uint32 X = 0;
    /// Top texel in the page.
    uint32 Y = 0;
    /// Width in texels; zero for an empty frame.
    uint32 Width = 0;
    /// Height in texels; zero for an empty frame.
    uint32 Height = 0;
    /// Column of the rectangle in the source cell.
    uint32 OffsetX = 0;
    /// Row of the rectangle in the source cell.
    uint32 OffsetY = 0;
};

/// A named frame sequence.
struct SpriteClip final
{
    /// Clip name, borrowed from the atlas bytes.
    std::string_view Name;
    /// First frame slot.
    uint32 FirstFrame = 0;
    /// Number of consecutive slots.
    uint32 FrameCount = 0;
    /// Nonzero duration of each frame.
    uint64 FrameNanoseconds = 0;
    /// Whether playback returns to FirstFrame after the last frame; otherwise it holds the last one.
    bool IsLooping = false;
};

/// Atlas-wide properties.
struct SpriteAtlasInfo final
{
    /// Source cell width in texels.
    uint32 CellWidth = 0;
    /// Source cell height in texels.
    uint32 CellHeight = 0;
    /// Pivot column in texels from the cell's left edge.
    uint32 PivotX = 0;
    /// Pivot row in texels from the cell's top edge.
    uint32 PivotY = 0;
    /// Source sheet columns.
    uint32 Columns = 0;
    /// Source sheet rows.
    uint32 Rows = 0;
    /// Texture page count.
    uint32 PageCount = 0;
    /// Frame count.
    uint32 FrameCount = 0;
    /// Clip count.
    uint32 ClipCount = 0;
    /// Extruded texels on every side of a frame rectangle.
    uint32 GutterTexels = 0;
    /// Whether pages are sampled bilinearly; otherwise nearest.
    bool IsLinear = false;
    /// Whether frame rectangles were trimmed to visible texels.
    bool IsTrimmed = false;
};

/// Validated view of one atlas. Copyable; every accessor borrows the bytes passed to ReadSpriteAtlas, which the
/// caller keeps alive and unchanged. Immutable, so any thread may read it.
class SpriteAtlasView final
{
public:
    /// Whether ReadSpriteAtlas filled this view.
    [[nodiscard]] bool IsValid() const noexcept;
    /// Atlas-wide properties; all zero for an invalid view.
    [[nodiscard]] const SpriteAtlasInfo& GetInfo() const noexcept;
    /// One page. @pre index < GetInfo().PageCount.
    [[nodiscard]] SpritePage GetPage(uint32 index) const noexcept;
    /// One clip. @pre index < GetInfo().ClipCount.
    [[nodiscard]] SpriteClip GetClip(uint32 index) const noexcept;
    /// @brief Read one frame by its authored slot.
    ///
    /// Slots never wrap: a slot at or past FrameCount fails even when a sampler or a looping clip would repeat.
    /// @param slot Zero-based row-major slot.
    /// @param outFrame Written only on Ok.
    /// @param outDiagnostic Written only on failure, with the slot and frame count.
    /// @return Ok, InvalidArgument for an invalid view, or FrameUnavailable.
    [[nodiscard]] SpriteAtlasStatus
    TryGetFrame(uint32 slot, SpriteFrame& outFrame, SpriteAtlasDiagnostic& outDiagnostic) const noexcept;
    /// @brief Find a clip by its exact name.
    /// @param name Clip name from the recipe.
    /// @param outClip Written only on Ok.
    /// @return Ok, InvalidArgument for an invalid view, or ClipUnavailable.
    [[nodiscard]] SpriteAtlasStatus TryFindClip(std::string_view name, SpriteClip& outClip) const noexcept;

private:
    foundation::BorrowedView<const uint8> mBytes;
    SpriteAtlasInfo mInfo;

    friend SpriteAtlasStatus ReadSpriteAtlas(foundation::BorrowedView<const uint8> bytes,
                                             SpriteAtlasView& outView,
                                             SpriteAtlasDiagnostic& outDiagnostic) noexcept;
};

/// @brief Validate complete atlas bytes and publish a view of them.
///
/// Checks the header, exact size, every page extent, every frame rectangle with its gutter against its page, that
/// no two padded rectangles overlap, and every clip range. Work is bounded by the format's limits; nothing allocates.
/// @param bytes Complete file bytes at any alignment.
/// @param outView Written only on Ok.
/// @param outDiagnostic Written only on failure.
/// @return Ok, InvalidArgument, Malformed, UnsupportedVersion, LimitExceeded, OversizedPage, FrameOutsidePage or
/// FrameUnavailable for a clip past the last frame.
[[nodiscard]] SpriteAtlasStatus ReadSpriteAtlas(foundation::BorrowedView<const uint8> bytes,
                                                SpriteAtlasView& outView,
                                                SpriteAtlasDiagnostic& outDiagnostic) noexcept;

/// @brief Slot a clip shows after some presentation time.
///
/// A looping clip continues from its last frame to its first; any other clip holds the last frame.
/// @param clip Clip from a validated view.
/// @param elapsedNanoseconds Presentation time since the clip started.
[[nodiscard]] uint32 GetClipFrame(const SpriteClip& clip, uint64 elapsedNanoseconds) noexcept;

/// @brief Describe a rejected atlas or slot for a person: what is wrong, the numbers involved and the repair.
/// @param diagnostic Failure from ReadSpriteAtlas, TryGetFrame or the writer.
/// @param outMessage Replaced with one or two sentences, cut at its capacity.
void DescribeSpriteAtlasProblem(const SpriteAtlasDiagnostic& diagnostic, SpriteMessage& outMessage) noexcept;
} // namespace ludus::content::sprite_atlas
