#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include "wave_edge_diffraction.h"

// The detector's scene words, and the pieces of its CPU reference that tests drive directly.
namespace ludus::graphics::renderer::internal
{
/// A frozen scene with its detector and source, and the analytic surfaces split by whether they diffract.
struct DetectorScene final
{
    const internal::ReferenceSceneData* MeshesOrNull = nullptr;
    BorrowedView<const AnalyticSurface> Surfaces;
    VirtualDetector Detector{};
    VirtualDetectorSource Source{};
};
struct DetectorSample final
{
    VirtualDetectorStatus Status = VirtualDetectorStatus::Measured;
    WaveField Field{};
    WaveField DiffractedField{};
    bool IsDirectVisible = false;
    bool HasBlockedPath = false;
};
/// Evaluate all paths of one coherent group at this receiver. Borrows the frozen mesh hierarchy for the call.
[[nodiscard]] DetectorSample MeasureDetectorPoint(const DetectorScene& scene, math::Vector3d receiverWorld) noexcept;
/// Words that scene_detector.slang TryGetSceneDetector reads (virtual_detector_layout.h).
using VirtualDetectorWords = StaticArray<math::Vector4, LUDUS_DETECTOR_SCENE_WORDS>;
/// Encode a valid detector and its resolved source for the shader.
[[nodiscard]] VirtualDetectorWords PackVirtualDetector(const VirtualDetector& detector,
                                                       const VirtualDetectorSource& source) noexcept;
/// The unbounded edge of a valid analytic half-plane, in binary64: its local Y axis, facing local +X.
[[nodiscard]] UtdEdge MakeHalfPlaneEdge(const AnalyticSurface& surface) noexcept;
} // namespace ludus::graphics::renderer::internal
