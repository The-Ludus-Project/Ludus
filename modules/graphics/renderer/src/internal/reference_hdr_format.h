#pragma once

#include "reference_data.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/reference.hpp>

// Owner of the LUHDR01 flags word at header byte 44. scripts/python/capture_hdr.py mirrors these bits and
// REFERENCE_HDR_FLAG_RULES for scripts/reference-hdr and scripts/compare-render; test_ray_reference.py parses
// this file and fails when either side changes alone.
namespace ludus::graphics::renderer::internal
{
/// ReferenceTraversal::CpuOracle. ReferenceTraversal::NativeQueries sets neither traversal bit.
inline constexpr foundation::uint32 HDR_CPU_ORACLE_FLAG = 1;
/// ReferenceCaptureDescription::CenterRays.
inline constexpr foundation::uint32 HDR_CENTER_RAYS_FLAG = 2;
/// ReferenceCaptureDescription::OrthographicCamera.
inline constexpr foundation::uint32 HDR_ORTHOGRAPHIC_FLAG = 4;
/// ReferenceCaptureDescription::ReverseZ.
inline constexpr foundation::uint32 HDR_REVERSE_DEPTH_FLAG = 8;
/// ReferenceCaptureDescription::InfiniteFar.
inline constexpr foundation::uint32 HDR_INFINITE_FAR_FLAG = 16;
/// The capture stopped before every pixel reached its target sample count.
inline constexpr foundation::uint32 HDR_PARTIAL_FLAG = 32;
/// ReferenceTraversal::GpuCompute.
inline constexpr foundation::uint32 HDR_GPU_COMPUTE_FLAG = 64;
/// ResampledProjectedSolidAngle (sampler version 2) or ResampledFormFactor (sampler version 3), which the sampler
/// field distinguishes.
inline constexpr foundation::uint32 HDR_RESAMPLED_LIGHT_FLAG = 128;
/// Optical connections: a positive ReferenceCaptureDescription::OpticalWavelengthWorld.
inline constexpr foundation::uint32 HDR_OPTICAL_FLAG = 256;
/// A bounded absorbing and single-scattering medium.
inline constexpr foundation::uint32 HDR_MEDIUM_FLAG = 512;
/// ReferenceMaterialProfile::MultipleScatteringGgx.
inline constexpr foundation::uint32 HDR_MULTIPLE_SCATTERING_FLAG = 1024;
/// ReferenceOpticalConnection::UtdEdgeDiffraction.
inline constexpr foundation::uint32 HDR_UTD_CONNECTION_FLAG = 2048;
/// ReferenceOpticalConnection::FraunhoferEdgeDiffraction.
inline constexpr foundation::uint32 HDR_FRAUNHOFER_CONNECTION_FLAG = 4096;
/// ReferenceOpticalSpectrum::Visible.
inline constexpr foundation::uint32 HDR_VISIBLE_SPECTRUM_FLAG = 8192;
/// ReferenceOpticalPathSampling::Bidirectional.
inline constexpr foundation::uint32 HDR_BIDIRECTIONAL_FLAG = 16384;
/// ReferenceOpticalConnection::UtdMultipleEdgeDiffraction.
inline constexpr foundation::uint32 HDR_UTD_MULTIPLE_EDGE_CONNECTION_FLAG = 32768;
/// ReferenceOpticalLightSampling::WaveTerms.
inline constexpr foundation::uint32 HDR_WAVE_LIGHT_SAMPLING_FLAG = 65536;
/// ReferenceOpticalPolarization::Polarimetric.
inline constexpr foundation::uint32 HDR_POLARIMETRIC_FLAG = 131072;
/// ReferenceOpticalPathSampling::BidirectionalLightSubpaths.
inline constexpr foundation::uint32 HDR_LIGHT_SUBPATHS_FLAG = 262144;
/// ReferenceOpticalEdgeBoundary::Conducting.
inline constexpr foundation::uint32 HDR_CONDUCTING_EDGE_FLAG = 524288;
/// A positive ReferenceThinLens::ApertureDiameterWorld.
inline constexpr foundation::uint32 HDR_THIN_LENS_FLAG = 1048576;
/// ReferenceVisibleNormalProposal::SphericalCap.
inline constexpr foundation::uint32 HDR_SPHERICAL_CAP_VNDF_FLAG = 2097152;

/// Combinations one flag admits. BeginReferenceCapture rejects the same ones, so no written file breaks a rule.
struct ReferenceHdrFlagRule final
{
    /// The flag this rule describes.
    foundation::uint32 Flag = 0;
    /// At least one of these must accompany Flag; zero when Flag stands alone.
    foundation::uint32 RequiresAny = 0;
    /// None of these may accompany Flag. Each excluded pair is listed once, under either flag.
    foundation::uint32 Excludes = 0;
};

inline constexpr foundation::usize REFERENCE_HDR_FLAG_COUNT = 22;

/// Every known flag, in bit order.
inline constexpr foundation::StaticArray<ReferenceHdrFlagRule, REFERENCE_HDR_FLAG_COUNT> REFERENCE_HDR_FLAG_RULES{
    ReferenceHdrFlagRule{HDR_CPU_ORACLE_FLAG, 0, HDR_GPU_COMPUTE_FLAG},
    ReferenceHdrFlagRule{HDR_CENTER_RAYS_FLAG, 0, 0},
    ReferenceHdrFlagRule{HDR_ORTHOGRAPHIC_FLAG, 0, 0},
    ReferenceHdrFlagRule{HDR_REVERSE_DEPTH_FLAG, 0, 0},
    ReferenceHdrFlagRule{HDR_INFINITE_FAR_FLAG, HDR_REVERSE_DEPTH_FLAG, HDR_ORTHOGRAPHIC_FLAG},
    ReferenceHdrFlagRule{HDR_PARTIAL_FLAG, 0, 0},
    ReferenceHdrFlagRule{HDR_GPU_COMPUTE_FLAG, 0, 0},
    ReferenceHdrFlagRule{HDR_RESAMPLED_LIGHT_FLAG, 0, HDR_OPTICAL_FLAG},
    ReferenceHdrFlagRule{HDR_OPTICAL_FLAG, HDR_CPU_ORACLE_FLAG | HDR_GPU_COMPUTE_FLAG, 0},
    // An optical medium admits only the angular-spectrum operator, one wavelength, camera subpaths and classical
    // light sampling. Conducting edges need a UTD operator, so they are excluded with it.
    ReferenceHdrFlagRule{HDR_MEDIUM_FLAG,
                         HDR_CPU_ORACLE_FLAG | HDR_GPU_COMPUTE_FLAG,
                         HDR_UTD_CONNECTION_FLAG | HDR_FRAUNHOFER_CONNECTION_FLAG | HDR_VISIBLE_SPECTRUM_FLAG |
                             HDR_BIDIRECTIONAL_FLAG | HDR_UTD_MULTIPLE_EDGE_CONNECTION_FLAG |
                             HDR_WAVE_LIGHT_SAMPLING_FLAG | HDR_LIGHT_SUBPATHS_FLAG},
    ReferenceHdrFlagRule{HDR_MULTIPLE_SCATTERING_FLAG, 0, 0},
    ReferenceHdrFlagRule{HDR_UTD_CONNECTION_FLAG,
                         HDR_OPTICAL_FLAG,
                         HDR_FRAUNHOFER_CONNECTION_FLAG | HDR_UTD_MULTIPLE_EDGE_CONNECTION_FLAG},
    ReferenceHdrFlagRule{HDR_FRAUNHOFER_CONNECTION_FLAG, HDR_OPTICAL_FLAG, HDR_UTD_MULTIPLE_EDGE_CONNECTION_FLAG},
    ReferenceHdrFlagRule{HDR_VISIBLE_SPECTRUM_FLAG, HDR_OPTICAL_FLAG, 0},
    ReferenceHdrFlagRule{HDR_BIDIRECTIONAL_FLAG, HDR_OPTICAL_FLAG, HDR_LIGHT_SUBPATHS_FLAG},
    ReferenceHdrFlagRule{HDR_UTD_MULTIPLE_EDGE_CONNECTION_FLAG, HDR_OPTICAL_FLAG, 0},
    ReferenceHdrFlagRule{HDR_WAVE_LIGHT_SAMPLING_FLAG, HDR_OPTICAL_FLAG, 0},
    ReferenceHdrFlagRule{HDR_POLARIMETRIC_FLAG, HDR_OPTICAL_FLAG, HDR_LIGHT_SUBPATHS_FLAG},
    ReferenceHdrFlagRule{HDR_LIGHT_SUBPATHS_FLAG, HDR_OPTICAL_FLAG, HDR_CONDUCTING_EDGE_FLAG},
    ReferenceHdrFlagRule{HDR_CONDUCTING_EDGE_FLAG, HDR_UTD_CONNECTION_FLAG | HDR_UTD_MULTIPLE_EDGE_CONNECTION_FLAG, 0},
    ReferenceHdrFlagRule{HDR_THIN_LENS_FLAG, 0, HDR_ORTHOGRAPHIC_FLAG},
    ReferenceHdrFlagRule{HDR_SPHERICAL_CAP_VNDF_FLAG, 0, 0},
};

/// Whether every set bit is known and satisfies its rule. The sampler version, wavelength, medium and lens fields that
/// must agree with the flags are checked by the reader, which has the whole header.
[[nodiscard]] constexpr bool AreReferenceHdrFlagsValid(foundation::uint32 flags) noexcept
{
    foundation::uint32 known = 0;
    for (const ReferenceHdrFlagRule& rule : REFERENCE_HDR_FLAG_RULES)
    {
        known |= rule.Flag;
        const bool isMissingRequirement = rule.RequiresAny != 0 && (flags & rule.RequiresAny) == 0;
        if ((flags & rule.Flag) != 0 && (isMissingRequirement == true || (flags & rule.Excludes) != 0))
        {
            return false;
        }
    }
    return (flags & ~known) == 0;
}

/// Flags word of a capture. The description alone does not say which traversal ran, whether every pixel is complete,
/// or whether a medium was retained.
[[nodiscard]] constexpr foundation::uint32 ComputeReferenceHdrFlags(const ReferenceCaptureDescription& description,
                                                                    ReferenceTraversal traversal,
                                                                    bool isComplete,
                                                                    bool hasMedium) noexcept
{
    const auto select = [](bool isSet, foundation::uint32 flag) noexcept { return isSet == true ? flag : 0U; };
    const ReferenceOpticalConnection connection = description.OpticalConnection;
    const ReferenceOpticalPathSampling pathSampling = description.OpticalPathSampling;
    return select(traversal == ReferenceTraversal::CpuOracle, HDR_CPU_ORACLE_FLAG) |
           select(description.CenterRays, HDR_CENTER_RAYS_FLAG) |
           select(description.OrthographicCamera, HDR_ORTHOGRAPHIC_FLAG) |
           select(description.ReverseZ, HDR_REVERSE_DEPTH_FLAG) |
           select(description.InfiniteFar, HDR_INFINITE_FAR_FLAG) | select(isComplete == false, HDR_PARTIAL_FLAG) |
           select(traversal == ReferenceTraversal::GpuCompute, HDR_GPU_COMPUTE_FLAG) |
           select(IsReferenceResampled(description.LightSampling), HDR_RESAMPLED_LIGHT_FLAG) |
           select(description.OpticalWavelengthWorld > 0, HDR_OPTICAL_FLAG) | select(hasMedium, HDR_MEDIUM_FLAG) |
           select(description.MaterialProfile == ReferenceMaterialProfile::MultipleScatteringGgx,
                  HDR_MULTIPLE_SCATTERING_FLAG) |
           select(connection == ReferenceOpticalConnection::UtdEdgeDiffraction, HDR_UTD_CONNECTION_FLAG) |
           select(connection == ReferenceOpticalConnection::FraunhoferEdgeDiffraction, HDR_FRAUNHOFER_CONNECTION_FLAG) |
           select(description.OpticalSpectrum == ReferenceOpticalSpectrum::Visible, HDR_VISIBLE_SPECTRUM_FLAG) |
           select(pathSampling == ReferenceOpticalPathSampling::Bidirectional, HDR_BIDIRECTIONAL_FLAG) |
           select(connection == ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
                  HDR_UTD_MULTIPLE_EDGE_CONNECTION_FLAG) |
           select(description.OpticalLightSampling == ReferenceOpticalLightSampling::WaveTerms,
                  HDR_WAVE_LIGHT_SAMPLING_FLAG) |
           select(description.OpticalPolarization == ReferenceOpticalPolarization::Polarimetric,
                  HDR_POLARIMETRIC_FLAG) |
           select(pathSampling == ReferenceOpticalPathSampling::BidirectionalLightSubpaths, HDR_LIGHT_SUBPATHS_FLAG) |
           select(description.OpticalEdgeBoundary == ReferenceOpticalEdgeBoundary::Conducting,
                  HDR_CONDUCTING_EDGE_FLAG) |
           select(description.Lens.ApertureDiameterWorld > 0, HDR_THIN_LENS_FLAG) |
           select(description.VisibleNormalProposal == ReferenceVisibleNormalProposal::SphericalCap,
                  HDR_SPHERICAL_CAP_VNDF_FLAG);
}
} // namespace ludus::graphics::renderer::internal
