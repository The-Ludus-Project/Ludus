#pragma once

#include "reference_data.h"

namespace ludus::graphics::renderer::internal
{
inline constexpr usize GPU_PREVIEW_OPACITY_PARTITION_COUNT = 2;
// Stable opaque-then-masked primitive mapping in X, independent of the CPU oracle's BVH.
// The first word's Y component stores the second partition's primitive base.
// False preserves the CPU BVH order in X. Z always holds the CPU BVH order for compute traversal.
void PackGpuPreviewRayOrder(const ReferenceSceneData& scene, bool shouldPartition, math::Vector4* outOrder) noexcept;
// Use the same layout as PackGpuPreviewRayOrder. The default is one nonopaque
// range in BVH order. The experiment splits the BLAS into opaque and masked ranges.
[[nodiscard]] rhi::RasterStatus CreateGpuPreviewRayGeometry(rhi::DeviceHandle device,
                                                            const ReferenceSceneData& scene,
                                                            bool shouldPartition,
                                                            usize cpuByteBudget,
                                                            usize gpuByteBudget,
                                                            rhi::RayGeometryHandle& outGeometry,
                                                            rhi::RayAllocation& outAllocation) noexcept;
} // namespace ludus::graphics::renderer::internal
