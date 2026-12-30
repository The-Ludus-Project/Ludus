#pragma once

#include "character_scene.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>

namespace ludus::character_demo
{
/// One warmed pair uses the same full-resolution mesh and camera for both paths.
inline constexpr usize PROFILE_WARMUP_PAIRS = 8;
inline constexpr usize PROFILE_PAIRS = 32;
inline constexpr uint64 PROFILE_TICK = 300;
inline constexpr uint64 PROFILE_SCOPE = 1;

struct SkinningSample final
{
    float64 Frame = 0;
    float64 Deformation = 0;
    float64 Shadow = 0;
    float64 Lit = 0;
    float64 Presentation = 0;
    uint64 ShadowVertices = 0;
    uint64 LitVertices = 0;
    bool HasShadowVertices = false;
    bool HasLitVertices = false;
};

struct SkinningPair final
{
    SkinningSample Raster;
    SkinningSample Control;
};

struct SkinningProfile final
{
    bool HasFormation = false;
    bool HasCompute = false;
    usize OutputBytes = 0;
    foundation::StaticArray<SkinningPair, PROFILE_PAIRS> Single{};
    foundation::StaticArray<SkinningPair, PROFILE_PAIRS> Multiple{};
};

/// Accept only complete queries for the expected dispatches, optional shadow, lit and presentation passes.
[[nodiscard]] bool TryReadSample(const rhi::GpuTiming& frame,
                                 const rhi::GpuPassTimings& passes,
                                 bool hasShadow,
                                 usize dispatches,
                                 SkinningSample& outSample) noexcept;
/// Publish all pairs together so a failed measurement never creates a partial report.
[[nodiscard]] bool TryPublishProfile(const foundation::filesystem::WriteDirectory& directory,
                                     const rhi::MeasurementAdapter& adapter,
                                     usize vertices,
                                     const SkinningProfile& profile) noexcept;
} // namespace ludus::character_demo
