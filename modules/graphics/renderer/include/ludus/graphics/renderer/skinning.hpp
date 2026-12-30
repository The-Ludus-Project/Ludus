#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer
{
namespace internal
{
struct Access;
}
/// Palette entries that may influence one vertex.
inline constexpr foundation::usize MAX_SKIN_INFLUENCES = 4;
/// Largest palette one mesh may declare.
inline constexpr foundation::uint32 MAX_SKIN_PALETTE_ENTRIES = 1024;
/// Largest accepted difference of a vertex's weight sum from one. Mesh creation then renormalizes the weights.
inline constexpr foundation::float32 SKIN_WEIGHT_SUM_TOLERANCE = 1e-3F;
/// Levels of detail one SkinMotionHistory tracks, including the finest.
inline constexpr foundation::usize MAX_SKIN_HISTORY_LEVELS = 8;

/// Palette entries and blend weights of one bind-pose vertex. The palette belongs to the mesh level that holds the
/// vertex: two levels of one character generally number their entries differently.
struct SkinInfluence final
{
    /// Entries of the mesh's palette; unused influences name any valid entry with weight zero.
    foundation::StaticArray<foundation::uint16, MAX_SKIN_INFLUENCES> Palette{};
    /// Finite nonnegative weights whose sum is one within SKIN_WEIGHT_SUM_TOLERANCE.
    foundation::StaticArray<foundation::float32, MAX_SKIN_INFLUENCES> Weights{};
};
/// One vertex frame, in bind-mesh space before skinning and posed-mesh space after it.
struct SkinnedVertex final
{
    foundation::math::Vector3 Position{};      ///< Mesh-local position in metres.
    foundation::math::Vector3 Normal{0, 0, 1}; ///< Unit normal.
    foundation::math::Vector4 Tangent{};       ///< Tangent XYZ and handedness W, zero without a tangent.
};
/// Skin one vertex on the CPU by linear blending, the reference for the skinned vertex shaders.
///
/// The position is the blended transform applied to the bind position. The normal uses the blend's inverse transpose,
/// so it stays correct under nonuniform and mirroring joint scale, but leaves out the gradient of the weights as the
/// shader does. The tangent uses the blend itself and is not normalized; a mirroring blend flips its handedness.
/// @param influence Entries below palette.GetSize() with weights as SkinInfluence describes; used without
/// renormalization.
/// @param palette Bind-mesh to posed-mesh transforms, component-from-joint times inverse bind.
/// @param bind Finite bind-pose frame.
/// @param outPosed Receives the frame in posed-mesh space; preserved on failure.
/// @return False for an entry outside the palette or a nonfinite input or result.
/// @note No allocation. Safe on any thread.
[[nodiscard]] bool TrySkinVertex(const SkinInfluence& influence,
                                 foundation::BorrowedView<const foundation::math::Affine3> palette,
                                 const SkinnedVertex& bind,
                                 SkinnedVertex& outPosed) noexcept;

/// Immutable uploaded palette of one skinned mesh in one pose. Copies do not transfer ownership; Renderer::Release
/// detaches it, and snapshots keep the exact version until their views and submitted GPU work retire.
struct SkinPose final
{
private:
    ludus::foundation::uint64 mOwner = 0;
    ludus::foundation::uint64 mGeneration = 0;
    ludus::foundation::uint32 mSlot = 0;
    /// Grants the private renderer access to assign and validate this incarnation.
    friend struct internal::Access;
};
/// Palettes copied by Renderer::CreateSkinPose.
struct SkinPoseDescription final
{
    /// Exactly the mesh's SkinPaletteSize finite bind-mesh to posed-mesh transforms, such as the output of
    /// animation::TryComputeSkinningPalette. Excludes the character's own world transform.
    foundation::BorrowedView<const foundation::math::Affine3> Palette;
    /// The palette this mesh level had in the previously presented frame, the same size as Palette, or empty when
    /// there is none. Without one, motion views report the object's rigid and camera motion with no usable history.
    // Explicit default preserves partial aggregate callers under -Wmissing-field-initializers.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const foundation::math::Affine3> PreviousPalette{};
    /// Compute mode only. Owned, encoded pose of this level from the last presented frame.
    /// Leave PreviousPalette empty. Omit this handle after a seek or teleport. A different mesh
    /// incarnation resets history automatically. Creation retains the buffer independently.
    SkinPose PreviousPose{};
};

/// The palettes and object transform one character had in the previously presented frame, for motion views.
///
/// Capture after presenting a frame, with every level's palette even though one level was drawn: a switch of level
/// then finds the previous pose in its own palette numbering and keeps continuous motion. The caller calls Reset on
/// a seek, a teleport or any other discontinuity; a changed asset identity or palette size invalidates the history
/// by itself.
/// @note One owner thread. Storage grows on the first capture of a larger character and is reused afterwards.
class SkinMotionHistory final
{
public:
    /// Forget the previous frame, so the next one reports no usable history.
    void Reset() noexcept;
    /// Copy the pose of a frame that was presented.
    /// @param assetGeneration Nonzero identity of the skeleton, bindings and meshes the palettes belong to.
    /// @param palettes One palette per level, finest first, at most MAX_SKIN_HISTORY_LEVELS.
    /// @param meshToWorld Object transform of the same frame.
    /// @return False for an invalid argument or when storage cannot grow; the history is then empty.
    [[nodiscard]] bool
    TryCapture(foundation::uint64 assetGeneration,
               foundation::BorrowedView<const foundation::BorrowedView<const foundation::math::Affine3>> palettes,
               const foundation::math::Affine3& meshToWorld) noexcept;
    /// The captured palette of a level, for SkinPoseDescription::PreviousPalette.
    /// @return An empty view without a capture of the same asset, level and entry count. Valid until the next
    /// TryCapture, Reset, move or destruction.
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Affine3>
    GetPalette(foundation::uint64 assetGeneration,
               foundation::usize level,
               foundation::usize entryCount) const noexcept;
    /// The captured object transform, or null without a capture of the same asset. Same lifetime as GetPalette.
    [[nodiscard]] const foundation::math::Affine3*
    GetTransformOrNull(foundation::uint64 assetGeneration) const noexcept;

private:
    foundation::Array<foundation::math::Affine3> mPalettes;
    /// End of each level's entries in mPalettes.
    foundation::StaticArray<foundation::usize, MAX_SKIN_HISTORY_LEVELS> mLevelEnds{};
    foundation::usize mLevelCount = 0;
    foundation::uint64 mAssetGeneration = 0;
    foundation::math::Affine3 mMeshToWorld{};
};
} // namespace ludus::graphics::renderer
