#pragma once

// Prepared content catalog of a hosted World (ADR 0028, "Snapshot interface and ownership").
// GameHost decodes the Editor-prepared .luplay once per content generation and keeps the
// renderer tables that RenderFrame snapshots name by logical key. A newer generation replaces
// the current one; the older stays alive while any admitted snapshot holds its lease.

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/runtime/game_api/render_frame.h>

namespace ludus::runtime::game_host
{
/// Live content generations: the current one and one retiring while snapshots still lease it.
inline constexpr foundation::uint32 PREPARED_WORLD_GENERATIONS = 2;

/// Outcome of loading one prepared World.
enum class PreparedWorldLoad : foundation::uint8
{
    Ok = 0,
    Unreadable = 1,          // Not a valid .luplay file; prepare the World again.
    UnsupportedRenderer = 2, // A valid snapshot prepared for a renderer other than Raster.
    RetirementPending = 3,   // The retiring generation is still leased; retry after it drains.
    OutOfMemory = 4
};

/// Outcome of resolving one logical resource reference against a content generation.
enum class PreparedResourceStatus : foundation::uint8
{
    Ready = 0,
    Missing = 1,    // The generation is live but has no resource with this key.
    Stale = 2,      // The generation is no longer, or was never, prepared.
    Unsupported = 3 // The reference names a kind this catalog cannot provide.
};

/// One immutable prepared World generation. Renderer tables borrow the decoded snapshot.
struct PreparedWorldContent final
{
    foundation::uint64 Generation = 0;
    foundation::uint64 Leases = 0;
    bool IsLoaded = false;
    first_person::PlayableSnapshot Snapshot;
    foundation::Array<graphics::renderer::RenderGraphMesh> Meshes;
    /// The scene's material table, indexed like Snapshot.Scene.Materials. Emission power is resolved per draw.
    foundation::Array<graphics::renderer::SceneShaderMaterial> Materials;
    /// Environment and cooked lighting. Materials and Lights are filled per admitted snapshot.
    graphics::renderer::SceneShaderInputs Inputs;
};

/// Owns the prepared World generations of one hosted session. Loop-thread only.
class PreparedWorldCatalog final
{
public:
    PreparedWorldCatalog() noexcept = default;
    PreparedWorldCatalog(const PreparedWorldCatalog&) = delete;
    PreparedWorldCatalog& operator=(const PreparedWorldCatalog&) = delete;

    /// Decode a complete .luplay file into a new current generation. The previous current generation
    /// retires once its leases drain. Failure keeps every live generation unchanged.
    [[nodiscard]] PreparedWorldLoad Load(foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// The generation new extractions name, or zero before the first successful load.
    [[nodiscard]] foundation::uint64 GetCurrentGeneration() const noexcept;
    /// Resolve one reference against a live generation. outIndex receives the table index on Ready.
    [[nodiscard]] PreparedResourceStatus Resolve(foundation::uint64 generation,
                                                 const game_api::RenderFrameResource& resource,
                                                 foundation::usize& outIndex) const noexcept;
    /// The live content of a generation, or null once it retired.
    [[nodiscard]] const PreparedWorldContent* FindOrNull(foundation::uint64 generation) const noexcept;
    /// Take one lease on a live generation; false when it is not live.
    [[nodiscard]] bool AcquireLease(foundation::uint64 generation) noexcept;
    /// Return one lease. A retiring generation is destroyed with its last lease.
    void ReleaseLease(foundation::uint64 generation) noexcept;
    /// Destroy every generation. Requires that no lease is outstanding.
    void Clear() noexcept;

private:
    [[nodiscard]] PreparedWorldContent* findOrNull(foundation::uint64 generation) noexcept;
    static void reset(PreparedWorldContent& inoutContent) noexcept;

    foundation::StaticArray<PreparedWorldContent, PREPARED_WORLD_GENERATIONS> mContents{};
    foundation::uint32 mCurrent = PREPARED_WORLD_GENERATIONS;
    foundation::uint64 mNextGeneration = 1;
};
} // namespace ludus::runtime::game_host
