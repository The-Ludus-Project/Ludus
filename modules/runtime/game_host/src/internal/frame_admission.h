#pragma once

// Renderer frame admission of a sealed RenderFrame snapshot (ADR 0028, "Snapshot interface and
// ownership"). Admission validates the whole snapshot, resolves every logical key against one
// prepared content generation and builds the Engine Raster inputs of the slot. Ready leases that
// generation until the pool reclaims the slot; a rejection holds no lease and changes no drawable.

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/runtime/game_api/render_frame.h>

#include "internal/prepared_world.h"
#include "internal/render_frame_pool.h"

namespace ludus::runtime::game_host
{
/// Outcome of one admission.
enum class FrameAdmissionStatus : foundation::uint8
{
    Ready = 0,   // The slot's drawable is built and its content generation is leased.
    Rejected = 1 // The snapshot cannot be drawn; Reason names why.
};

/// Why admission rejected a snapshot.
enum class FrameRejectionReason : foundation::uint8
{
    None = 0,
    InvalidCamera = 1,       // Not finite, a degenerate forward direction or an unknown depth convention.
    InvalidDraw = 2,         // Not finite, zero object identity, reserved bits or a reference of the wrong kind.
    InvalidLight = 3,        // Unknown kind or flags, or values outside the light profile.
    InvalidResource = 4,     // Zero key, unknown kind value or reserved bits.
    MissingResource = 5,     // The prepared content has no resource with the key.
    StaleResource = 6,       // The snapshot names a content generation that is no longer prepared.
    UnsupportedResource = 7, // The resource kind is valid but this catalog cannot provide it.
    OutOfMemory = 8
};

/// Result of FrameAdmission::Admit. RecordIndex names the first offending record of the reason's table.
struct FrameAdmissionResult final
{
    FrameAdmissionStatus Status = FrameAdmissionStatus::Rejected;
    FrameRejectionReason Reason = FrameRejectionReason::None;
    foundation::uint32 RecordIndex = 0;
    foundation::uint64 ResourceKey = 0;
    foundation::uint32 ResourceKind = 0;
};

/// Engine Raster inputs of one admitted snapshot. Borrowed views reference the leased generation.
struct WorldDrawable final
{
    foundation::uint64 ContentGeneration = 0;
    RenderFrameIdentity Identity;
    foundation::Array<graphics::renderer::RenderGraphItem> Items;
    foundation::Array<foundation::uint32> MaterialIndices; // One override per item.
    foundation::Array<graphics::renderer::SceneShaderMaterial> Materials;
    foundation::Array<graphics::renderer::DirectLight> Lights;
    graphics::renderer::SceneShaderInputs Inputs;
    graphics::renderer::ViewDescription View;
    foundation::uint64 InstanceDigest = 0; // Equal digests promise equal items and materials.
    foundation::uint64 LightDigest = 0;    // Equal digests promise equal lights.
};

/// Admits sealed snapshots into per-slot drawables. Loop-thread only.
class FrameAdmission final
{
public:
    FrameAdmission() noexcept = default;
    FrameAdmission(const FrameAdmission&) = delete;
    FrameAdmission& operator=(const FrameAdmission&) = delete;

    /// Validate frame, resolve its references in catalog and build its slot's drawable.
    /// Ready takes one lease on the content generation; the caller returns it with ReleaseLease.
    [[nodiscard]] FrameAdmissionResult Admit(const RenderFrameView& frame, PreparedWorldCatalog& inoutCatalog) noexcept;
    /// The drawable of an admitted slot.
    [[nodiscard]] const WorldDrawable& GetDrawable(foundation::uint32 slot) const noexcept;

private:
    foundation::StaticArray<WorldDrawable, RENDER_FRAME_SLOT_COUNT> mDrawables{};
};

/// Short English name of a rejection reason for diagnostics.
[[nodiscard]] const char* GetFrameRejectionName(FrameRejectionReason reason) noexcept;
} // namespace ludus::runtime::game_host
