#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/geometry.hpp>

#include <ludus/content/render_graph_format/plan.h>

namespace ludus::graphics::renderer
{
/// One non-foliage receiver in the immutable input collection. SourceId is stable across camera edits.
struct CameraGeometry final
{
    foundation::uint64 SourceId = 0;       ///< World extraction identity.
    foundation::math::Aabb3 BoundsWorld{}; ///< Conservative posed bounds in world metres.
};
/// A pure host selection program for Compact. The preparation thread visits nonempty batches in source
/// order, up to CameraPreparationPlan::BATCH_CAPACITY receivers per call. The two views have equal sizes.
/// Write true at each index to retain, false to reject. Unwritten outputs are false. The engine refines
/// proposals and checks every rejection against the frustum. One unsafe rejection forces a full scan.
/// All arguments expire on return. Keep code loaded until all updates retire. Do not reenter the renderer.
using CameraSelector = void (*)(foundation::BorrowedView<const CameraGeometry> receivers,
                                const foundation::math::Frustum& frustum,
                                foundation::float32 marginMetres,
                                foundation::BorrowedView<bool> outRetained) noexcept;

/// Candidate work of a single prepared pass. Excludes independently processed foliage, overlays and light views.
struct CameraPreparationReport final
{
    content::render_graph_format::CameraTraversal Traversal{}; ///< Requested method before any fallback.
    foundation::uint32 InputCount = 0;                         ///< Live non-foliage receivers before camera rejection.
    foundation::uint32 Retained = 0;    ///< Entries reaching instance preparation, including a complete fallback.
    foundation::uint32 Capacity = 0;    ///< Effective compact capacity, zero for inline traversal.
    foundation::uint32 BoundsTests = 0; ///< Leaf tests including discarded work.
    foundation::uint64 SnapshotNanoseconds = 0;  ///< Graph snapshot build, zero on reuse or without measurement.
    foundation::uint64 TraversalNanoseconds = 0; ///< Receiver selection and instance construction, before sorting.
    bool HasOverflow = false;                    ///< The index list ran out of room and a full scan replaced it.
    CameraGeometry FirstFalseNegative{};         ///< First unsafe rejection, or zero identity if no error was detected.
};
} // namespace ludus::graphics::renderer
