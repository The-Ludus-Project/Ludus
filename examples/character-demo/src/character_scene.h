#pragma once

#include "character_meshes.h"
#include "character_motion.h"

#include <ludus/foundation/math/geometry.hpp>

#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/skinning.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

namespace ludus::character_demo
{
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
/// Image shown on the frame target.
enum class SceneOutput : foundation::uint8
{
    Lit,
    Motion, ///< DrawMotionView's offsets as colour; pixels without usable history are blue.
};
inline constexpr float32 DEFAULT_CAMERA_DISTANCE_METRES = 3.4F;
inline constexpr float32 DEFAULT_CAMERA_YAW_RADIANS = 0.7F;
inline constexpr float32 DEFAULT_CAMERA_PITCH_RADIANS = 0.2F;
/// How the camera follows and which mesh level it inspects.
struct SceneCamera final
{
    /// Metres from the character. The distant level takes over by itself where its error falls below one pixel.
    float32 Distance = DEFAULT_CAMERA_DISTANCE_METRES;
    float32 YawRadians = DEFAULT_CAMERA_YAW_RADIANS;     ///< Orbit about +Y relative to the world's +Z axis.
    float32 PitchRadians = DEFAULT_CAMERA_PITCH_RADIANS; ///< Above the horizon.
    bool ShouldForceDistantLevel = false;                ///< Draw the distant level at any distance, to inspect it.
};

/// Presents the character, its tool and the floor with the ordinary lit renderer.
///
/// Every presented pose passes through named stages: skin poses and shadow casters are prepared between frames, the
/// shadow atlas is drawn in the next frame, and the lit view is prepared after that frame. The last Ready view keeps
/// drawing until its replacement is Ready, so a pending or failed candidate never empties the image. A presented pose
/// is therefore one frame behind the simulation.
/// Owner thread only. Prepare calls belong between frames, Draw inside the open frame.
class CharacterScene final
{
public:
    /// Create programs, meshes, targets and materials, waiting for each.
    /// @param device Ready device with portable raster and three vertex storage buffers; it must outlive the scene.
    /// @param shouldCompute Force deformation on Vulkan compute. Unsupported hardware fails setup.
    /// @param hasFormation Use the synchronized full-level benchmark with a shared pose.
    /// @param frozenPoseOrNull Benchmark control only. Bake both mesh levels with the CPU oracle at this tick.
    /// @return False after logging the step that failed.
    [[nodiscard]] bool TryInitialize(rhi::DeviceHandle device,
                                     const content::procedural::HumanRig& rig,
                                     uint32 width,
                                     uint32 height,
                                     bool shouldCompute,
                                     bool hasFormation = false,
                                     const CharacterMotion* frozenPoseOrNull = nullptr) noexcept;
    /// Between benchmark frames, finish the previous view and optionally stage the same pose for shadow drawing.
    /// Requires the entire draw list, the full character level and a valid shadow on each published view.
    /// A compute comparison prepares fresh geometry for the single pass on both paths.
    [[nodiscard]] bool
    TryPrepareReplay(const CharacterMotion& motion, bool shouldDrawShadow, bool shouldCompareCompute = false) noexcept;
    /// Recreate the targets for a drawable extent. Unchanged and zero extents are accepted without work.
    /// @pre No open frame.
    [[nodiscard]] bool TryResize(uint32 width, uint32 height) noexcept;
    /// Start a candidate from the current pose when none is in flight, and advance it as far as it is Ready.
    /// @return False after a failure; the last Ready view stays drawable.
    /// @pre No open frame.
    [[nodiscard]] bool TryPrepare(const CharacterMotion& motion, const SceneCamera& camera) noexcept;
    /// Record the candidate's shadow atlas and the last Ready view into the open frame.
    /// @param target Null handle for the acquired surface, or an Rgba8Unorm attachment.
    [[nodiscard]] bool TryDraw(rhi::SurfaceHandle surface, rhi::TextureHandle target, SceneOutput output) noexcept;
    /// Continue the candidate after EndFrame accepted the frame TryDraw recorded into.
    [[nodiscard]] bool TryFinishFrame() noexcept;
    /// Forget the presented pose, as after a teleport or an asset swap: the next view has no usable motion history.
    void ResetHistory() noexcept;

    /// Tick of the pose in the drawable view; zero before the first one.
    [[nodiscard]] uint64 GetPresentedTick() const noexcept;
    /// Mesh level the drawable view uses for the character.
    [[nodiscard]] usize GetPresentedLevel() const noexcept;
    /// Objects of the drawable view that fell back to unshadowed lighting.
    [[nodiscard]] uint32 GetShadowFallbacks() const noexcept;
    /// Release every renderer resource, with no frame open.
    void Reset() noexcept;

private:
    static constexpr usize LEVEL_COUNT = 2;
    enum class Stage : foundation::uint8
    {
        Idle,
        Casters,  ///< Skin poses, caster snapshot and atlas are being prepared.
        Drawable, ///< The atlas can be drawn in the next frame.
        Drawn,    ///< The atlas was recorded into the open frame.
        View,     ///< Lit materials and the view are being prepared.
    };
    enum class Item : foundation::uint8
    {
        Character,
        Tool,
        Floor,
        Count,
    };
    static constexpr usize ITEM_COUNT = static_cast<usize>(Item::Count);
    static constexpr usize FORMATION_COLUMNS = 16;
    static constexpr usize FORMATION_ROWS = 8;
    static constexpr usize FORMATION_COUNT = FORMATION_COLUMNS * FORMATION_ROWS;
    static constexpr uint32 FORMATION_DRAWS = FORMATION_COUNT * 2 + 1;
    using Items = foundation::StaticArray<rr::SceneItem, ITEM_COUNT>;
    struct Candidate final
    {
        Items Drawn{};
        rr::Snapshot Casters;
        rr::Snapshot Lit;
        rr::ShadowAtlas Atlas;
        rr::PreparedView View;
        rr::ViewDescription Camera;
        rr::ViewReport Report;
        foundation::StaticArray<foundation::Array<foundation::math::Affine3>, LEVEL_COUNT> Palettes;
        foundation::math::Affine3 MeshToWorld{};
        foundation::math::Affine3 ToolToWorld{};
        /// Drawn items whose Surface this candidate owns, instead of the shared caster material.
        foundation::StaticArray<bool, ITEM_COUNT> HasShadowedMaterials{};
        bool HasAtlas = false;
        uint64 Tick = 0;
    };

    template <typename Poll>
    [[nodiscard]] bool waitFor(rhi::RasterStatus status, std::string_view step, const Poll& poll) noexcept;
    [[nodiscard]] bool createPrograms() noexcept;
    [[nodiscard]] bool createMeshes(const content::procedural::HumanRig& rig,
                                    const CharacterMotion* frozenPoseOrNull) noexcept;
    [[nodiscard]] bool createProp(const PropMesh& prop, rr::Mesh& outMesh) noexcept;
    [[nodiscard]] bool createFloorTexture() noexcept;
    [[nodiscard]] rhi::RasterStatus
    createMaterial(Item item, rr::ShadowAtlas atlas, rr::MaterialVersion& outMaterial) noexcept;
    [[nodiscard]] bool createMotionPipelines() noexcept;
    void releaseTargets() noexcept;
    void releaseCandidate(Candidate& inoutCandidate) noexcept;
    [[nodiscard]] bool beginCandidate(const CharacterMotion& motion, const SceneCamera& camera) noexcept;
    [[nodiscard]] bool createSnapshot(rr::ShadowAtlas atlas, rr::Snapshot& outSnapshot) noexcept;
    [[nodiscard]] bool encodePose(rhi::SurfaceHandle surface, const Candidate& candidate) noexcept;
    [[nodiscard]] bool prepareAtlas() noexcept;
    [[nodiscard]] bool beginView() noexcept;
    [[nodiscard]] bool advance() noexcept;
    [[nodiscard]] bool publish() noexcept;
    [[nodiscard]] bool describeCamera(const SceneCamera& camera, rr::ViewDescription& outView) const noexcept;
    [[nodiscard]] bool drawMotion(rhi::TextureHandle target, bool isDrawable) noexcept;

    rhi::DeviceHandle mDevice;
    rr::Renderer mRenderer;
    rr::MaterialProgram mRigidProgram;
    rr::MaterialProgram mSkinnedProgram;
    foundation::StaticArray<rr::Mesh, LEVEL_COUNT> mLevels{};
    /// Projected bounding diameter in pixels below which the distant level is drawn.
    float32 mDistantLevelPixels = 0;
    /// Unshadowed materials for caster snapshots.
    foundation::StaticArray<rr::MaterialVersion, ITEM_COUNT> mCasterMaterials{};
    rr::Mesh mTool;
    rr::Mesh mFloor;
    rhi::TextureHandle mFloorTexture;
    rhi::TextureHandle mColor;
    rhi::TextureHandle mMotion;
    rr::Presentation mPresentation;
    rhi::BindingLayoutHandle mMotionLayout;
    rhi::BindingSetHandle mMotionBindings;
    rhi::BufferHandle mMotionUniforms;
    rhi::BufferHandle mMotionIndices;
    rhi::RasterPipelineHandle mMotionSurface;
    rhi::RasterPipelineHandle mMotionOffscreen;
    uint32 mWidth = 0;
    uint32 mHeight = 0;
    uint64 mFrozenTick = 0;
    bool mHasCompute = false;
    bool mHasFormation = false;
    bool mIsSinglePass = false;
    Stage mStage = Stage::Idle;
    Candidate mCandidate;
    Candidate mPresented;
    rr::SkinMotionHistory mHistory;
    foundation::math::Affine3 mPreviousTool{};
    foundation::math::Matrix4 mPreviousCamera{};
};
} // namespace ludus::character_demo
