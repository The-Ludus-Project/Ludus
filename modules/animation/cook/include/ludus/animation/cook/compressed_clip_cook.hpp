#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/format/compressed_clip.h>
#include <ludus/animation/skeleton.hpp>
#include <ludus/animation/status.hpp>
#include <ludus/foundation/containers/array.hpp>

/// @file
/// Offline ACL cooker for compressed pose tracks (Ludus::AnimationCook).
///
/// Compresses a prepared reference Clip into an LACL package that Ludus::Animation's
/// TryPrepareCompressedClip admits. This is tooling: run it in a cook process, never in
/// game evaluation. See docs/architecture/skeletal-animation.md, "A2 ACL cooker and
/// runtime decoder".
namespace ludus::animation::cook
{
/// @brief Default allowed reconstruction error at the virtual shell: 0.1 mm.
///
/// Measured on the A2 qualification clips; see the A2 section of the architecture page.
inline constexpr foundation::float32 DEFAULT_COOK_PRECISION_METERS = 1e-4F;
/// @brief Default virtual vertex distance from each joint: 3 cm, roughly skin depth.
///
/// ACL measures error at points this far from each joint rather than at joint origins.
inline constexpr foundation::float32 DEFAULT_COOK_SHELL_DISTANCE_METERS = 0.03F;

/// Error metric selection; the cooker records the metric it used in the package.
enum class CookErrorMetric : foundation::uint8
{
    /// Affine when any rest or sampled scale is nonuniform, otherwise rigid; the metric then
    /// matches Ludus's affine forward kinematics on that clip.
    Automatic,
    RigidQvv, ///< Always format::CompressedClipErrorMetric::RigidQvv; ignores shear.
    Affine,   ///< Always format::CompressedClipErrorMetric::Affine.
};

/// @brief Codec settings of one cook.
///
/// Distances are physical: the cooker converts them to skeleton units with
/// Skeleton::GetMetersPerUnit. Values are project measurements, not universal thresholds.
struct CompressedClipCookSettings final
{
    foundation::float32 PrecisionMeters = DEFAULT_COOK_PRECISION_METERS;          ///< Finite, positive.
    foundation::float32 ShellDistanceMeters = DEFAULT_COOK_SHELL_DISTANCE_METERS; ///< Finite, positive.
    format::CompressedClipLevel Level = format::CompressedClipLevel::Medium;      ///< ACL search effort.
    CookErrorMetric Metric = CookErrorMetric::Automatic;                          ///< Error metric policy.
};

/// What one successful cook produced.
struct CompressedClipCookResult final
{
    foundation::usize PackageBytes = 0;                                                     ///< Whole LACL package.
    foundation::usize PayloadBytes = 0;                                                     ///< ACL payload alone.
    format::CompressedClipErrorMetric Metric = format::CompressedClipErrorMetric::RigidQvv; ///< Metric used.
};

/// @brief Compress a reference clip's pose tracks into an LACL package.
///
/// Every skeleton joint enters ACL's hierarchy so the error metric sees each tracked joint's
/// ancestors; untracked joints hold their rest value and are stripped from the output. Each
/// output track keeps the clip's track order, and its ACL default is the joint's rest value,
/// which the package records. Loops are not optimized and keyframes are not stripped: the
/// package keeps every authored sample time. Before returning, the cooker admits its own
/// package through TryPrepareCompressedClip, so a package the runtime would reject is never
/// published.
///
/// Allocation: the output package is allocated fallibly. ACL 2.1.0's compressor cannot recover
/// from an allocation failure, so a failed codec allocation terminates the process through
/// LUDUS_FATAL. Run cooks in an isolated cook process; its caller discards the candidate.
/// Events and the root trajectory are not part of the package; they stay in the control Clip.
/// @param clip Prepared reference clip with at least one track.
/// @param skeleton Prepared skeleton with the clip's skeleton compatibility identity.
/// @param settings Codec settings.
/// @param outPackage Replaced only on Success.
/// @param outResult Replaced only on Success.
/// @return Success, InvalidArgument (unprepared input, no tracks, invalid settings or input ACL
///         rejects), IncompatibleSkeleton or OutOfMemory. Not for hot paths; no thread affinity.
[[nodiscard]] AnimationStatus TryCookCompressedClip(const Clip& clip,
                                                    const Skeleton& skeleton,
                                                    const CompressedClipCookSettings& settings,
                                                    foundation::Array<foundation::uint8>& outPackage,
                                                    CompressedClipCookResult& outResult) noexcept;
} // namespace ludus::animation::cook
